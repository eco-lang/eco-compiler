//===- EcoRunProfile.cpp - Which units were hot in earlier runs -----------===//
//
// A change to these functions must not make them keep state between calls, because the header lets several threads call
// them at once.
//
//===----------------------------------------------------------------------===//

#include "EcoRunProfile.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/BLAKE3.h"

#include <algorithm>
#include <cstdio>
#include <map>
#include <set>

namespace eco::run::cache {

namespace {

/// The first line of a file, without its newline. It names the format and its version.
constexpr llvm::StringLiteral kVersionLine = "eco-run-profile=1";

/// Returns the `n` bytes at `p` as lower-case hex digits. `p` may be null only if `n` is 0.
std::string hexOf(const uint8_t *p, size_t n) {
    static const char hx[] = "0123456789abcdef";
    std::string s;
    s.reserve(2 * n);
    for (size_t i = 0; i < n; ++i) {
        s += hx[p[i] >> 4];
        s += hx[p[i] & 15];
    }
    return s;
}

/// Returns whether `s` is one or more lower-case hex digits.
bool isLowerHex(llvm::StringRef s) {
    return !s.empty() && s.find_first_not_of("0123456789abcdef") == llvm::StringRef::npos;
}

/// Sets `out` to the key written as the 64 lower-case hex digits `hex`. For any other text, returns false and leaves
/// `out` unchanged.
bool keyFromHex(llvm::StringRef hex, ProfileKey &out) {
    if (hex.size() != 64 || !isLowerHex(hex))
        return false;
    for (size_t k = 0; k < 32; ++k) {
        unsigned v;
        if (hex.substr(2 * k, 2).getAsInteger(16, v))
            return false;
        out[k] = (uint8_t)v;
    }
    return true;
}

/// Returns the BLAKE3 hash of `bytes` as lower-case hex digits.
std::string digestHex(llvm::StringRef bytes) {
    const auto d = llvm::BLAKE3::hash(
        llvm::ArrayRef<uint8_t>(reinterpret_cast<const uint8_t *>(bytes.data()), bytes.size()));
    return hexOf(d.data(), d.size());
}

/// Returns whether `s` is 1 to 20 decimal digits and nothing else, and the number they give is below `limit`.
/// `out` holds the number if so, and must not be used otherwise.
bool number(llvm::StringRef s, uint64_t limit, uint64_t &out) {
    if (s.empty() || s.size() > 20 || s.find_first_not_of("0123456789") != llvm::StringRef::npos)
        return false;
    if (s.getAsInteger(10, out))
        return false;
    return out < limit;
}

/// Returns the `section` line of `s`, with its newline.
std::string sectionLine(const ProfileSection &s) {
    return "section engine=" + s.engine + " runs=" + std::to_string(s.runs) + " run_ms=" +
           std::to_string(s.runMs) + " written=" + std::to_string(s.written) + "\n";
}

/// Returns the `u` line of `r`, with its newline. A head longer than `kProfileHeadMax` is written as empty.
std::string recordLine(const ProfileRecord &r) {
    char masks[32];
    std::snprintf(masks, sizeof masks, " seen=%02x hot=%02x", r.seen, r.hot);
    std::string l = "u " + hexOf(r.key.data(), r.key.size()) + masks + " ord=" + std::to_string(r.ord) +
                    " first_ms=" + std::to_string(r.firstMs) + " hot_ms=" +
                    (r.hotMs ? std::to_string(*r.hotMs) : std::string("-")) + " head=" +
                    (r.head.size() > kProfileHeadMax ? std::string() : escapeProfileHead(r.head)) + "\n";
    return l;
}

/// Returns how many runs before the latest one the unit was last hot, by its mask `hot`, or 8 if the mask is 0.
int newestHot(uint8_t hot) { return hot ? std::countr_zero((unsigned)hot) : 8; }

} // namespace

std::string escapeProfileHead(llvm::StringRef value) {
    std::string out;
    out.reserve(value.size());
    for (unsigned char c : value) {
        if (c == '\\') {
            out += "\\\\";
        } else if (c == '\n') {
            out += "\\n";
        } else if (c < 0x20 || c >= 0x7f) {
            char buf[8];
            std::snprintf(buf, sizeof buf, "\\x%02x", c);
            out += buf;
        } else {
            out += (char)c;
        }
    }
    return out;
}

std::string unescapeProfileHead(llvm::StringRef t) {
    std::string head;
    for (size_t i = 0; i < t.size(); ++i) {
        if (t[i] != '\\' || i + 1 >= t.size()) {
            head += t[i];
        } else if (t[i + 1] == '\\') {
            head += '\\';
            ++i;
        } else if (t[i + 1] == 'n') {
            head += '\n';
            ++i;
        } else if (t[i + 1] == 'x' && i + 3 < t.size()) {
            unsigned v = 0;
            (void)t.substr(i + 2, 2).getAsInteger(16, v);
            head += (char)v;
            i += 3;
        } else {
            head += t[i];
        }
    }
    return head;
}

bool profileKeepsBefore(const ProfileRecord &a, const ProfileRecord &b) {
    const int na = newestHot(a.hot), nb = newestHot(b.hot);
    if (na != nb)
        return na < nb;
    const int pa = std::popcount((unsigned)a.hot), pb = std::popcount((unsigned)b.hot);
    if (pa != pb)
        return pa > pb;
    return a.key < b.key;
}

RunProfile mergeRunProfile(const RunProfile &old, llvm::StringRef engine, const ProfileSnapshot &s,
                           int64_t now) {
    RunProfile out = old;
    ProfileSection *sec = nullptr;
    for (ProfileSection &x : out.sections)
        if (x.engine == engine)
            sec = &x;
    if (!sec) {
        out.sections.push_back(ProfileSection{});
        sec = &out.sections.back();
        sec->engine = engine.str();
    }
    for (ProfileRecord &r : sec->records) {
        r.seen = (uint8_t)(r.seen << 1);
        r.hot = (uint8_t)(r.hot << 1);
    }
    sec->runs += 1;
    sec->runMs = s.runMs;
    sec->written = now;
    std::map<ProfileKey, size_t> at;
    for (size_t i = 0; i < sec->records.size(); ++i)
        at[sec->records[i].key] = i;
    for (const ProfileObservation &o : s.observations) {
        auto it = at.find(o.key);
        if (it == at.end()) {
            if (o.verdict != ProfileVerdict::Hot)
                continue;
            ProfileRecord r;
            r.key = o.key;
            r.seen = 1;
            r.hot = 1;
            r.ord = o.ord;
            r.firstMs = o.firstMs;
            r.hotMs = o.hotMs;
            r.head = o.head;
            at[o.key] = sec->records.size();
            sec->records.push_back(std::move(r));
            continue;
        }
        ProfileRecord &r = sec->records[it->second];
        if ((r.seen & 1) != 0)
            continue;   // The snapshot lists the unit twice.
        r.seen |= 1;
        r.ord = (r.ord + o.ord) / 2;
        r.firstMs = (r.firstMs + o.firstMs) / 2;
        if (o.verdict == ProfileVerdict::Hot) {
            r.hot |= 1;
            r.hotMs = r.hotMs ? (*r.hotMs + o.hotMs) / 2 : o.hotMs;
            if (!o.head.empty())
                r.head = o.head;
        }
    }
    sec->records.erase(std::remove_if(sec->records.begin(), sec->records.end(),
                                      [](const ProfileRecord &r) { return r.seen == 0; }),
                       sec->records.end());
    if (sec->records.size() > kProfileRecordsMax) {
        std::sort(sec->records.begin(), sec->records.end(), profileKeepsBefore);
        sec->records.resize(kProfileRecordsMax);
    }
    return out;
}

std::string encodeRunProfile(const RunProfile &p, llvm::StringRef own) {
    // A section to be written, and how many bytes it will take. Records are dropped from the end of `recs`.
    struct Sec {
        const ProfileSection *s;
        std::vector<const ProfileRecord *> recs;   // Sorted by profileKeepsBefore.
        std::vector<size_t> lineBytes;             // The length of each line of `recs`.
        size_t bytes = 0;                          // The length of `line` and of the lines of `recs`.
        std::string line;
    };
    std::vector<Sec> secs;
    for (const ProfileSection &s : p.sections) {
        Sec x;
        x.s = &s;
        for (const ProfileRecord &r : s.records)
            x.recs.push_back(&r);
        std::sort(x.recs.begin(), x.recs.end(),
                  [](const ProfileRecord *a, const ProfileRecord *b) { return profileKeepsBefore(*a, *b); });
        if (x.recs.size() > kProfileRecordsMax)
            x.recs.resize(kProfileRecordsMax);
        x.line = sectionLine(s);
        x.bytes = x.line.size();
        for (const ProfileRecord *r : x.recs) {
            x.lineBytes.push_back(recordLine(*r).size());
            x.bytes += x.lineBytes.back();
        }
        secs.push_back(std::move(x));
    }
    // Returns the index of the least recently written section other than `own`, or -1 if there is none.
    auto oldestOther = [&]() -> int {
        int at = -1;
        for (size_t i = 0; i < secs.size(); ++i)
            if (secs[i].s->engine != own && (at < 0 || secs[i].s->written < secs[(size_t)at].s->written))
                at = (int)i;
        return at;
    };
    while (secs.size() > kProfileSectionsMax) {
        int i = oldestOther();
        if (i < 0)
            i = 0;   // Every section left has the key `own`, which breaks the convention of RunProfile.
        secs.erase(secs.begin() + i);
    }
    const size_t fixed = kVersionLine.size() + 1 + 4 + 64 + 1;   // The version line and the end line.
    auto total = [&] {
        size_t t = fixed;
        for (const Sec &x : secs)
            t += x.bytes;
        return t;
    };
    size_t size = total();
    while (size > kProfileMaxBytes) {
        const int i = oldestOther();
        if (i >= 0) {
            size -= secs[(size_t)i].bytes;
            secs.erase(secs.begin() + i);
            continue;
        }
        // No section but `own` is left, so its records go, from the last.
        Sec *o = nullptr;
        for (Sec &x : secs)
            if (x.s->engine == own)
                o = &x;
        if (!o || o->recs.empty())
            break;   // Nothing more to drop. With a key of 64 digits, a section line is far below the limit.
        size -= o->lineBytes.back();
        o->bytes -= o->lineBytes.back();
        o->lineBytes.pop_back();
        o->recs.pop_back();
    }
    std::string text;
    text.reserve(size);
    text += kVersionLine;
    text += '\n';
    for (const Sec &x : secs) {
        text += x.line;
        for (const ProfileRecord *r : x.recs)
            text += recordLine(*r);
    }
    text += "end " + digestHex(text) + "\n";
    return text;
}

llvm::Expected<RunProfile> decodeRunProfile(llvm::StringRef bytes) {
    auto bad = [](const std::string &why) -> llvm::Expected<RunProfile> {
        return llvm::createStringError(std::errc::invalid_argument, "%s", why.c_str());
    };
    if (bytes.size() > kProfileMaxBytes)
        return bad("larger than " + std::to_string(kProfileMaxBytes) + " bytes");
    if (bytes.empty() || bytes.back() != '\n')
        return bad("truncated");
    // The digest in the end line is checked before any other line is parsed.
    llvm::StringRef body = bytes.drop_back();
    const size_t nl = body.rfind('\n');
    if (nl == llvm::StringRef::npos)
        return bad("no end line");
    llvm::StringRef endLine = body.substr(nl + 1);
    llvm::StringRef before = bytes.substr(0, nl + 1);
    if (!endLine.consume_front("end ") || endLine.size() != 64 || !isLowerHex(endLine))
        return bad("no end line");
    if (digestHex(before) != endLine)
        return bad("digest");
    llvm::SmallVector<llvm::StringRef, 0> lines;
    before.drop_back().split(lines, '\n', -1, /*KeepEmpty=*/true);
    if (lines.empty() || lines[0] != kVersionLine)
        return bad("version");
    RunProfile out;
    ProfileSection *sec = nullptr;
    std::set<ProfileKey> keys;
    std::set<std::string> engines;
    for (size_t li = 1; li < lines.size(); ++li) {
        llvm::StringRef line = lines[li];
        auto [kind, rest] = line.split(' ');
        if (kind == "section") {
            if (out.sections.size() >= kProfileSectionsMax)
                return bad("more than " + std::to_string(kProfileSectionsMax) + " sections");
            ProfileSection s;
            bool haveEngine = false;
            llvm::SmallVector<llvm::StringRef, 8> fields;
            rest.split(fields, ' ', -1, /*KeepEmpty=*/false);
            for (llvm::StringRef f : fields) {
                auto [k, v] = f.split('=');
                uint64_t n = 0;
                if (k == "engine") {
                    if (v.size() != 64 || !isLowerHex(v))
                        return bad("bad engine");
                    s.engine = v.str();
                    haveEngine = true;
                } else if (k == "runs") {
                    if (!number(v, 1ull << 32, n))
                        return bad("bad runs");
                    s.runs = (uint32_t)n;
                } else if (k == "run_ms") {
                    if (!number(v, kProfileMsLimit, n))
                        return bad("bad run_ms");
                    s.runMs = n;
                } else if (k == "written") {
                    if (!number(v, 1ull << 40, n))
                        return bad("bad written");
                    s.written = (int64_t)n;
                }   // Other fields are ignored.
            }
            if (!haveEngine || !engines.insert(s.engine).second)
                return bad(haveEngine ? "duplicate section" : "section without engine");
            out.sections.push_back(std::move(s));
            sec = &out.sections.back();
            keys.clear();
            continue;
        }
        if (kind == "u") {
            if (!sec)
                return bad("record before any section");
            if (sec->records.size() >= kProfileRecordsMax)
                return bad("more than " + std::to_string(kProfileRecordsMax) + " records in a section");
            ProfileRecord r;
            auto [hex, fields] = rest.split(' ');
            if (!keyFromHex(hex, r.key))
                return bad("bad unit key");
            if (!keys.insert(r.key).second)
                return bad("duplicate unit key");
            bool haveSeen = false, haveHot = false;
            while (!fields.empty()) {
                if (fields.starts_with("head=")) {
                    llvm::StringRef h = fields.drop_front(5);
                    r.head = unescapeProfileHead(h);
                    if (r.head.size() > kProfileHeadMax)
                        return bad("head longer than " + std::to_string(kProfileHeadMax) + " bytes");
                    break;
                }
                auto [f, more] = fields.split(' ');
                fields = more;
                auto [k, v] = f.split('=');
                uint64_t n = 0;
                if (k == "seen" || k == "hot") {
                    unsigned m = 0;
                    if (v.size() != 2 || !isLowerHex(v) || v.getAsInteger(16, m))
                        return bad("bad " + k.str());
                    (k == "seen" ? r.seen : r.hot) = (uint8_t)m;
                    (k == "seen" ? haveSeen : haveHot) = true;
                } else if (k == "ord") {
                    if (!number(v, kProfileOrdLimit, n))
                        return bad("bad ord");
                    r.ord = n;
                } else if (k == "first_ms") {
                    if (!number(v, kProfileMsLimit, n))
                        return bad("bad first_ms");
                    r.firstMs = n;
                } else if (k == "hot_ms") {
                    if (v == "-") {
                        r.hotMs.reset();
                    } else {
                        if (!number(v, kProfileMsLimit, n))
                            return bad("bad hot_ms");
                        r.hotMs = n;
                    }
                }   // Other fields are ignored.
            }
            if (!haveSeen || !haveHot)
                return bad("record without seen or hot");
            if ((r.hot & ~r.seen) != 0)
                return bad("hot bit without seen");
            if (r.seen == 0)
                return bad("record never seen");
            sec->records.push_back(std::move(r));
            continue;
        }
        if (kind == "end")
            return bad("end line before the end");
        // Lines of any other kind are ignored, empty ones included.
    }
    return out;
}

} // namespace eco::run::cache
