//===- EcoRunProfileTest.cpp - The run profile's file library -------------===//
//
// Unit tests of EcoRunProfile.{h,cpp} (plans/jit-runtime-opt-02-cached-profiles.md, "Tests",
// JITC_007): the format round trip, every refusal, the encoder's bounds, the merge and the votes.
// Linked into eco-run-cache-test (target run-eco-run-cache-test), whose main calls
// `runProfileLibraryCases`.
//
//===----------------------------------------------------------------------===//

#include "EcoRunProfile.h"

#include "llvm/Support/BLAKE3.h"

#include <chrono>
#include <cstdio>
#include <functional>
#include <random>
#include <string>
#include <vector>

namespace rp = eco::run::cache;

namespace {

using Result = std::function<void(const std::string &, bool, const std::string &)>;

rp::ProfileKey keyN(unsigned n) {
    rp::ProfileKey k{};
    const std::string s = "unit-" + std::to_string(n);
    const auto d = llvm::BLAKE3::hash(llvm::ArrayRef<uint8_t>(reinterpret_cast<const uint8_t *>(s.data()), s.size()));
    std::copy(d.begin(), d.end(), k.begin());
    return k;
}

std::string engineN(unsigned n) {
    std::string e(64, '0');
    const std::string t = std::to_string(n);
    e.replace(64 - t.size(), t.size(), t);
    return e;
}

rp::ProfileRecord rec(unsigned n, uint8_t seen, uint8_t hot, const std::string &head = "") {
    rp::ProfileRecord r;
    r.key = keyN(n);
    r.seen = seen;
    r.hot = hot;
    r.ord = n;
    r.firstMs = 10 * n;
    if (hot)
        r.hotMs = 20 * n;
    r.head = head.empty() ? "f" + std::to_string(n) : head;
    return r;
}

bool sameRecords(const rp::RunProfile &a, const rp::RunProfile &b) {
    if (a.sections.size() != b.sections.size())
        return false;
    for (const rp::ProfileSection &sa : a.sections) {
        const rp::ProfileSection *sb = b.section(sa.engine);
        if (!sb || sb->runs != sa.runs || sb->runMs != sa.runMs || sb->written != sa.written ||
            sb->records.size() != sa.records.size())
            return false;
        for (const rp::ProfileRecord &ra : sa.records) {
            bool found = false;
            for (const rp::ProfileRecord &rb : sb->records)
                if (rb.key == ra.key) {
                    found = rb.seen == ra.seen && rb.hot == ra.hot && rb.ord == ra.ord &&
                            rb.firstMs == ra.firstMs && rb.hotMs == ra.hotMs && rb.head == ra.head;
                    break;
                }
            if (!found)
                return false;
        }
    }
    return true;
}

// Replaces the end line of `text` with the right digest of what is before it.
std::string reseal(const std::string &text) {
    const size_t at = text.rfind("end ");
    std::string body = at == std::string::npos ? text : text.substr(0, at);
    const auto d = llvm::BLAKE3::hash(llvm::ArrayRef<uint8_t>(reinterpret_cast<const uint8_t *>(body.data()), body.size()));
    static const char hx[] = "0123456789abcdef";
    std::string h;
    for (uint8_t c : d) {
        h += hx[c >> 4];
        h += hx[c & 15];
    }
    return body + "end " + h + "\n";
}

std::string refusal(const std::string &bytes) {
    auto p = rp::decodeRunProfile(bytes);
    if (p)
        return "";
    return llvm::toString(p.takeError());
}

rp::ProfileSnapshot snap(std::vector<std::pair<unsigned, rp::ProfileVerdict>> obs, uint64_t runMs = 5000) {
    rp::ProfileSnapshot s;
    s.runMs = runMs;
    for (auto [n, v] : obs) {
        rp::ProfileObservation o;
        o.key = keyN(n);
        o.verdict = v;
        o.ord = n;
        o.firstMs = 10 * n;
        o.hotMs = v == rp::ProfileVerdict::Hot ? 20 * n : 0;
        if (v == rp::ProfileVerdict::Hot)
            o.head = "f" + std::to_string(n);
        s.observations.push_back(o);
    }
    return s;
}

const rp::ProfileRecord *find(const rp::RunProfile &p, const std::string &engine, unsigned n) {
    const rp::ProfileSection *s = p.section(engine);
    if (!s)
        return nullptr;
    for (const rp::ProfileRecord &r : s->records)
        if (r.key == keyN(n))
            return &r;
    return nullptr;
}

} // namespace

void runProfileLibraryCases(const Result &result) {
    const std::string E1 = engineN(1), E2 = engineN(2);
    {
        // Encode then decode: the same records; unknown keys and line kinds ignored; field order
        // free; heads with escapes survive.
        rp::RunProfile p;
        rp::ProfileSection s;
        s.engine = E1;
        s.runs = 3;
        s.runMs = 12345;
        s.written = 1700000000;
        s.records = {rec(1, 0x07, 0x05), rec(2, 0x01, 0x00), rec(3, 0x03, 0x01, "a b\\c\nd\x01")};
        p.sections.push_back(s);
        rp::ProfileSection s2 = s;
        s2.engine = E2;
        s2.records = {rec(4, 0xff, 0x80)};
        p.sections.push_back(s2);
        const std::string text = rp::encodeRunProfile(p, E1);
        auto back = rp::decodeRunProfile(text);
        bool ok = back && sameRecords(p, *back);
        if (!back)
            llvm::consumeError(back.takeError());
        // An unknown line kind, an unknown key, reordered fields.
        std::string t2 = text;
        const std::string u2 = "u " + std::string(64, 'a') + " zz=1 hot=00 head=x\n";
        t2.insert(t2.find("\nu ") + 1, "x-future some thing\n");
        size_t at = t2.find(" seen=");
        t2.insert(at, " future=7");
        auto back2 = rp::decodeRunProfile(reseal(t2));
        ok = ok && back2 && sameRecords(p, *back2);
        if (!back2)
            llvm::consumeError(back2.takeError());
        std::string t3 = "eco-run-profile=1\nsection written=5 engine=" + E1 + " runs=1 run_ms=9\nu " +
                         std::string(64, 'b') + " hot=01 first_ms=3 seen=01 ord=2 hot_ms=4 head=h h\n";
        auto back3 = rp::decodeRunProfile(reseal(t3));
        ok = ok && back3 && back3->sections.size() == 1 && back3->sections[0].records.size() == 1 &&
             back3->sections[0].records[0].head == "h h" && back3->sections[0].records[0].ord == 2 &&
             back3->sections[0].runs == 1 && back3->sections[0].written == 5;
        if (!back3)
            llvm::consumeError(back3.takeError());
        result("ProfileRoundTrip", ok, text.substr(0, 400));
    }
    {
        // Each refused as a whole, with a reason; random mutations never crash and never decode
        // partly (a mutation that keeps the digest valid is impossible without resealing).
        rp::RunProfile p;
        rp::ProfileSection s;
        s.engine = E1;
        s.runs = 1;
        s.records = {rec(1, 1, 1), rec(2, 1, 0)};
        p.sections.push_back(s);
        const std::string good = rp::encodeRunProfile(p, E1);
        const std::string k = std::string(64, 'c');
        auto withRecord = [&](const std::string &line) {
            return reseal("eco-run-profile=1\nsection engine=" + E1 + " runs=1\n" + line);
        };
        std::vector<std::pair<std::string, std::string>> cases = {
            {"wrong version", reseal("eco-run-profile=2\nsection engine=" + E1 + "\n")},
            {"no end", good.substr(0, good.rfind("end "))},
            {"wrong end", good.substr(0, good.size() - 3) + "00\n"},
            {"truncated", good.substr(0, good.size() - 1)},
            {"too large", reseal("eco-run-profile=1\n" + std::string(rp::kProfileMaxBytes, 'x') + "\n")},
            {"bad hex", withRecord("u " + std::string(64, 'g') + " seen=01 hot=01 head=x\n")},
            {"short key", withRecord("u abc seen=01 hot=01 head=x\n")},
            {"ord out of range", withRecord("u " + k + " seen=01 hot=01 ord=4294967296 head=x\n")},
            {"ms out of range", withRecord("u " + k + " seen=01 hot=01 first_ms=1099511627776 head=x\n")},
            {"hot without seen", withRecord("u " + k + " seen=01 hot=02 head=x\n")},
            {"no seen", withRecord("u " + k + " hot=01 head=x\n")},
            {"mask width", withRecord("u " + k + " seen=1 hot=01 head=x\n")},
            {"head 1025", withRecord("u " + k + " seen=01 hot=01 head=" + std::string(1025, 'h') + "\n")},
            {"record first", reseal("eco-run-profile=1\nu " + k + " seen=01 hot=01 head=x\n")},
            {"duplicate key", withRecord("u " + k + " seen=01 hot=01 head=x\nu " + k + " seen=01 hot=01 head=y\n")},
        };
        {
            std::string many = "eco-run-profile=1\nsection engine=" + E1 + "\n";
            for (unsigned i = 0; i <= rp::kProfileRecordsMax; ++i) {
                const rp::ProfileKey key = keyN(i);
                static const char hx[] = "0123456789abcdef";
                std::string h;
                for (uint8_t c : key) {
                    h += hx[c >> 4];
                    h += hx[c & 15];
                }
                many += "u " + h + " seen=01 hot=01 head=\n";
            }
            cases.push_back({"16385 records", reseal(many)});
            std::string five = "eco-run-profile=1\n";
            for (unsigned i = 0; i < 5; ++i)
                five += "section engine=" + engineN(10 + i) + "\n";
            cases.push_back({"5 sections", reseal(five)});
        }
        bool ok = refusal(good).empty() && refusal(rp::encodeRunProfile(rp::RunProfile{}, E1)).empty();
        std::string why;
        for (auto &[name, bytes] : cases) {
            const std::string r = refusal(bytes);
            if (r.empty()) {
                ok = false;
                why += name + " accepted; ";
            }
        }
        // Accepted at exactly the bounds: a head of 1,024 bytes, 16,384 records.
        if (!refusal(withRecord("u " + k + " seen=01 hot=01 head=" + std::string(1024, 'h') + "\n")).empty()) {
            ok = false;
            why += "head 1024 refused; ";
        }
        std::mt19937 rng(7);
        unsigned mutated = 0;
        for (int i = 0; i < 1000; ++i) {
            std::string m = good;
            const size_t at = rng() % m.size();
            m[at] = (char)(m[at] ^ (1 + rng() % 255));
            auto d = rp::decodeRunProfile(m);
            if (d) {
                // Only a flip inside the end line's own hex that still names the same digest
                // could pass, which cannot happen: any accepted mutation is a failure.
                ok = false;
                why += "mutation at " + std::to_string(at) + " accepted; ";
                break;
            }
            llvm::consumeError(d.takeError());
            ++mutated;
        }
        result("ProfileRefused", ok && mutated == 1000, why);
    }
    {
        // 4 sections of 16,384 records with 1 KiB heads: within 4 MiB, other sections evicted
        // first, then the own section's records in eviction order; the result decodes.
        rp::RunProfile p;
        for (unsigned s = 0; s < 4; ++s) {
            rp::ProfileSection sec;
            sec.engine = engineN(100 + s);
            sec.written = 1000 + s;   // engineN(100) is the least recently written
            for (unsigned i = 0; i < rp::kProfileRecordsMax; ++i)
                sec.records.push_back(rec(s * 100000 + i, 0x0f, (uint8_t)(i % 3 == 0 ? 0x01 : 0x02),
                                          std::string(1024, (char)('a' + i % 26))));
            p.sections.push_back(std::move(sec));
        }
        const std::string own = engineN(101);
        const auto t0 = std::chrono::steady_clock::now();
        const std::string text = rp::encodeRunProfile(p, own);
        const auto t1 = std::chrono::steady_clock::now();
        auto back = rp::decodeRunProfile(text);
        const auto t2 = std::chrono::steady_clock::now();
        bool ok = text.size() <= rp::kProfileMaxBytes && back;
        std::string why = std::to_string(text.size()) + " bytes";
        if (back) {
            ok = ok && back->sections.size() == 1 && back->sections[0].engine == own &&
                 !back->sections[0].records.empty();
            // Kept in eviction order: every kept record's newest hot bit is the latest (0x01),
            // the ones dropped first had 0x02.
            size_t newest = 0;
            for (const rp::ProfileRecord &r : back->sections[0].records)
                newest += (r.hot & 1) != 0;
            ok = ok && newest == back->sections[0].records.size();
            why += ", " + std::to_string(back->sections[0].records.size()) + " records kept";
        } else {
            why += ": " + llvm::toString(back.takeError());
        }
        // A maximal file of short heads: one section of 16,384 records fits whole.
        rp::RunProfile q;
        rp::ProfileSection sec;
        sec.engine = own;
        for (unsigned i = 0; i < rp::kProfileRecordsMax; ++i)
            sec.records.push_back(rec(i, 0xff, 0xff, "Some.Module.function" + std::to_string(i)));
        q.sections.push_back(sec);
        const std::string qt = rp::encodeRunProfile(q, own);
        const auto t3 = std::chrono::steady_clock::now();
        auto qb = rp::decodeRunProfile(qt);
        const auto t4 = std::chrono::steady_clock::now();
        ok = ok && qb && qb->sections[0].records.size() == rp::kProfileRecordsMax;
        if (!qb)
            llvm::consumeError(qb.takeError());
        auto ms = [](auto a, auto b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
        std::printf("  ProfileEncoderFits: maximal encode %.1f ms, decode %.1f ms (%zu bytes); "
                    "16,384-record file %zu bytes, decode %.1f ms\n",
                    ms(t0, t1), ms(t1, t2), text.size(), qt.size(), ms(t3, t4));
        result("ProfileEncoderFits", ok, why);
    }
    {
        // Design 4's merge and votes.
        bool ok = true;
        std::string why;
        auto check = [&](bool c, const std::string &w) {
            if (!c) {
                ok = false;
                why += w + "; ";
            }
        };
        using V = rp::ProfileVerdict;
        // Run 1: 1 hot, 2 seen (no record: seen never creates), 3 hot.
        rp::RunProfile p0;
        rp::RunProfile p1 = rp::mergeRunProfile(p0, E1, snap({{1, V::Hot}, {2, V::Seen}, {3, V::Hot}}), 100);
        check(p1.section(E1) && p1.section(E1)->runs == 1 && p1.section(E1)->records.size() == 2, "run 1 records");
        check(find(p1, E1, 1) && find(p1, E1, 1)->seen == 1 && find(p1, E1, 1)->hot == 1, "run 1 masks");
        // No double count within a run: merging the same base with a later snapshot.
        rp::RunProfile p1b = rp::mergeRunProfile(p0, E1, snap({{1, V::Hot}, {3, V::Hot}}, 7000), 101);
        check(p1b.section(E1)->runs == 1 && find(p1b, E1, 1)->hot == 1, "no double count");
        // Run 2: 1 seen, 3 hot; run 3: 1 seen.
        rp::RunProfile p2 = rp::mergeRunProfile(p1, E1, snap({{1, V::Seen}, {3, V::Hot}}), 200);
        rp::RunProfile p3 = rp::mergeRunProfile(p2, E1, snap({{1, V::Seen}}), 300);
        const rp::ProfileRecord *r1 = find(p3, E1, 1), *r3 = find(p3, E1, 3);
        check(r1 && r1->seen == 0b111 && r1->hot == 0b100, "unit 1 masks after 3 runs");
        check(r3 && r3->seen == 0b110 && r3->hot == 0b110, "unit 3 masks after 3 runs");
        // Votes: unit 1 hot once in 3 seen runs -> not predicted (2*1 < 3); unit 3 predicted,
        // confident (2 hot, one in the last two).
        check(!rp::profileVote(r1->seen, r1->hot).predicted, "unit 1 predicted");
        check(rp::profileVote(r3->seen, r3->hot).predicted && rp::profileVote(r3->seen, r3->hot).confident,
              "unit 3 votes");
        // Table: one hot run is enough to predict; PT needs two and one of the last two.
        check(rp::profileVote(0x01, 0x01).predicted && !rp::profileVote(0x01, 0x01).confident, "one hot run");
        check(rp::profileVote(0x03, 0x02).predicted && !rp::profileVote(0x03, 0x02).confident, "1 of 2");
        check(!rp::profileVote(0x07, 0x04).predicted, "1 of 3");
        check(rp::profileVote(0x0c, 0x0c).predicted && !rp::profileVote(0x0c, 0x0c).confident,
              "two hot runs, neither in the last two");
        check(!rp::profileVote(0x00, 0x00).predicted, "nothing");
        // The PT re-check cycle: hot in two runs, then PT-published runs cast no vote (the unit is
        // `none`, so only the masks shift): confident for at most two following runs.
        {
            uint8_t seen = 0b11, hot = 0b11;
            int confidentRuns = 0;
            for (int run = 0; run < 4; ++run) {
                if (rp::profileVote(seen, hot).confident)
                    ++confidentRuns;
                else
                    break;
                seen = (uint8_t)(seen << 1);   // the run was PT-published: no vote
                hot = (uint8_t)(hot << 1);
            }
            check(confidentRuns == 2, "PT runs before the re-check: " + std::to_string(confidentRuns));
        }
        // Means decay by half; hot_ms only when hot this run.
        check(r3->ord == 3 && r3->firstMs == 30, "means of equal values");
        // Sections apart: another engine's run leaves E1's section alone.
        rp::RunProfile p4 = rp::mergeRunProfile(p3, E2, snap({{9, V::Hot}}), 400);
        check(p4.section(E1) && p4.section(E2) && p4.section(E1)->runs == 3 && !find(p4, E1, 9) &&
                  find(p4, E2, 9),
              "sections apart");
        // A record seen by no run of the window is dropped (8 runs without the unit).
        rp::RunProfile p5 = p3;
        for (int i = 0; i < 8; ++i)
            p5 = rp::mergeRunProfile(p5, E1, snap({}), 500 + i);
        check(p5.section(E1)->records.empty(), "aged out");
        // A fifth section evicts the least recently written at encode time.
        rp::RunProfile p6;
        for (unsigned s = 0; s < 5; ++s)
            p6 = rp::mergeRunProfile(p6, engineN(200 + s), snap({{s, V::Hot}}), 1000 + s);
        auto d6 = rp::decodeRunProfile(rp::encodeRunProfile(p6, engineN(204)));
        check(d6 && d6->sections.size() == 4 && !d6->section(engineN(200)) && d6->section(engineN(204)),
              "fifth section");
        if (!d6)
            llvm::consumeError(d6.takeError());
        result("ProfileMergeVotes", ok, why);
    }
    {
        bool ok = true;
        uint8_t u = 0;
        rp::RunProfileMode m;
        ok = ok && rp::parseRunProfileUse("lb,sd", u) && u == (rp::kRunProfileLB | rp::kRunProfileSD);
        ok = ok && rp::parseRunProfileUse("none", u) && u == 0 && !rp::parseRunProfileUse("lb,", u) &&
             !rp::parseRunProfileUse("xx", u);
        ok = ok && rp::parseRunProfileMode("record", m) && m == rp::RunProfileMode::Record &&
             !rp::parseRunProfileMode("yes", m) && !rp::parseRunProfileMode("", m);
        ok = ok && rp::runProfileUseName(rp::kRunProfileSD | rp::kRunProfileLB) == "lb,sd";
        result("ProfileSwitches", ok, "the switch parsers");
    }
}
