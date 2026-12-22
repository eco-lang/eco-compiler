//===- EcoUnitDigest.cpp - Content digests and facts of cached units ------===//

#include "EcoUnitDigest.h"

#include "mlir/IR/OperationSupport.h"
#include "llvm/Support/BLAKE3.h"
#include "llvm/Support/raw_ostream.h"

#include <cstring>
#include <limits>

namespace eco::jit {

namespace {

/**
 * A stream that feeds everything written to it into a BLAKE3 hasher, so a
 * module is digested as it is printed, without its text in memory.
 */
class Blake3Stream final : public llvm::raw_ostream {
public:
    Blake3Stream() { SetBufferSize(1 << 16); }
    ~Blake3Stream() override { flush(); }
    // Returns the digest of everything written.
    Digest finish() {
        flush();
        return hasher_.final();
    }

private:
    void write_impl(const char *p, size_t n) override {
        hasher_.update(llvm::ArrayRef<uint8_t>(reinterpret_cast<const uint8_t *>(p), n));
        pos_ += n;
    }
    uint64_t current_pos() const override { return pos_; }

    llvm::BLAKE3 hasher_;
    uint64_t pos_ = 0;
};

// Escapes `name` for one line of the facts text: `\` as `\\`, a newline as
// `\n`, every other byte below 0x20 or from 0x7f as `\xHH`.
std::string escapeName(llvm::StringRef name) {
    static const char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(name.size());
    for (unsigned char c : name) {
        if (c == '\\') {
            out += "\\\\";
        } else if (c == '\n') {
            out += "\\n";
        } else if (c < 0x20 || c >= 0x7f) {
            out += "\\x";
            out += hex[c >> 4];
            out += hex[c & 15];
        } else {
            out += (char)c;
        }
    }
    return out;
}

// Reverses `escapeName`; false on a malformed escape.
bool unescapeName(llvm::StringRef text, std::string &out) {
    out.clear();
    for (size_t i = 0; i < text.size(); ++i) {
        char c = text[i];
        if (c != '\\') {
            out += c;
            continue;
        }
        if (++i >= text.size())
            return false;
        if (text[i] == '\\') {
            out += '\\';
        } else if (text[i] == 'n') {
            out += '\n';
        } else if (text[i] == 'x' && i + 2 < text.size()) {
            unsigned v;
            if (text.substr(i + 1, 2).getAsInteger(16, v))
                return false;
            out += (char)v;
            i += 2;
        } else {
            return false;
        }
    }
    return true;
}

// Version 2 adds the diagnostics section (13 review K5): the unit's warnings
// and remarks, as one escaped line when there are any.
const char *const kFactsHeader = "eco-unit-facts=2";
constexpr int kSectionCount = 6;
const char *const kSections[kSectionCount] = {"bodies",     "stamped-defs",   "all-defs",
                                              "leaf-decls", "external-names", "diagnostics"};
const char *const kSwapSection = "swap";   // optional, after the six (CGEN_109)
const char *const kSwapSitesSection = "swap-sites";   // optional, after swap only (CGEN_110)
const char *const kProfileSection = "profile";   // optional, last (CGEN_112)

void appendSection(std::string &out, const char *name, const std::vector<std::string> &names) {
    out += name;
    out += '=';
    out += std::to_string(names.size());
    out += '\n';
    for (const std::string &n : names) {
        out += escapeName(n);
        out += '\n';
    }
}

// The profile layout as section lines (CGEN_112): `words <w> skipped <s>`, then per function
// `f <member> <hash> <blocks> <lost>` and `e` followed by its sites, each `s<ordinal>:<n>` with
// `@<first word>` unless lost and `!` when lost. (The `e` line held the branch edges of P3 too,
// before user ruling U20 removed them; a token that is not a site is refused.)
std::vector<std::string> profileLines(const eco::ProfileLayout &p) {
    std::vector<std::string> out;
    out.push_back("words " + std::to_string(p.words) + " skipped " + std::to_string(p.skipped));
    for (const eco::ProfileFunction &f : p.functions) {
        out.push_back("f " + std::to_string(f.member) + " " + f.hash + " " + std::to_string(f.blocks) +
                      " " + (f.lost ? "1" : "0"));
        std::string e = "e";
        for (const eco::ProfileSite &site : f.sites) {
            e += " s" + std::to_string(site.ordinal) + ":" + std::to_string(site.n);
            if (site.word >= 0)
                e += "@" + std::to_string(site.word);
            if (site.lost)
                e += "!";
        }
        out.push_back(std::move(e));
    }
    return out;
}

bool parseNumber(llvm::StringRef t, uint64_t limit, uint64_t &v) {
    if (t.empty() || t.size() > 10 || t.find_first_not_of("0123456789") != llvm::StringRef::npos ||
        t.getAsInteger(10, v))
        return false;
    return v <= limit;
}

// Reverses `profileLines`; false on anything else (a site's words outside the block or used
// twice, a token that is not a site, a function without a site).
bool parseProfile(llvm::ArrayRef<std::string> lines, eco::ProfileLayout &p) {
    if (lines.empty() || (lines.size() - 1) % 2 != 0)
        return false;
    llvm::SmallVector<llvm::StringRef, 4> h;
    llvm::StringRef(lines[0]).split(h, ' ');
    uint64_t words, skipped;
    if (h.size() != 4 || h[0] != "words" || h[2] != "skipped" ||
        !parseNumber(h[1], UINT32_MAX, words) || !parseNumber(h[3], UINT32_MAX, skipped))
        return false;
    p.words = (uint32_t)words;
    p.skipped = (uint32_t)skipped;
    std::vector<uint8_t> used(p.words, 0);
    for (size_t k = 1; k < lines.size(); k += 2) {
        llvm::SmallVector<llvm::StringRef, 6> f;
        llvm::StringRef(lines[k]).split(f, ' ');
        eco::ProfileFunction pf;
        uint64_t member, blocks;
        if (f.size() != 5 || f[0] != "f" || !parseNumber(f[1], UINT32_MAX, member) || f[2].size() != 16 ||
            f[2].find_first_not_of("0123456789abcdef") != llvm::StringRef::npos ||
            !parseNumber(f[3], UINT32_MAX - 1, blocks) || (f[4] != "0" && f[4] != "1"))
            return false;
        pf.member = (uint32_t)member;
        pf.hash = f[2].str();
        pf.blocks = (uint32_t)blocks;
        pf.lost = f[4] == "1";
        llvm::StringRef e = lines[k + 1];
        if (!e.consume_front("e"))
            return false;
        llvm::SmallVector<llvm::StringRef, 64> tokens;
        e.split(tokens, ' ', -1, /*KeepEmpty=*/true);
        if (tokens.empty() || !tokens[0].empty())
            return false;
        for (size_t j = 1; j < tokens.size(); ++j) {
            llvm::StringRef t = tokens[j];
            if (!t.consume_front("s"))
                return false;
            eco::ProfileSite site;
            site.lost = t.consume_back("!");
            auto [head, word] = t.split('@');
            auto [ord, n] = head.split(':');
            uint64_t o, nn;
            if (!parseNumber(ord, UINT32_MAX, o) || !parseNumber(n, UINT32_MAX, nn))
                return false;
            site.ordinal = (uint32_t)o;
            site.n = (uint32_t)nn;
            if (t.contains('@')) {
                uint64_t w;
                if (!parseNumber(word, (uint64_t)INT32_MAX, w) || w + eco::kProfileSiteWords > p.words)
                    return false;
                for (uint64_t k = w; k < w + eco::kProfileSiteWords; ++k) {
                    if (used[k])
                        return false;
                    used[k] = 1;
                }
                site.word = (int32_t)w;
            }
            pf.sites.push_back(site);
        }
        if (pf.sites.empty())
            return false;
        p.functions.push_back(std::move(pf));
    }
    return true;
}

} // namespace

Digest unitContentDigest(mlir::ModuleOp module) {
    // Every flag explicit: the constructor reads MLIR's printing options when
    // a host registered them (ecoc, eco-boot), and none may change the text.
    mlir::OpPrintingFlags flags;
    flags.printGenericOpForm(true)
        .enableDebugInfo(/*enable=*/true, /*prettyForm=*/false)
        .assumeVerified(true)
        .skipRegions(false)
        .useLocalScope(false)
        .printValueUsers(false)
        .printUniqueSSAIDs(false)
        .printNameLocAsPrefix(false)
        .elideLargeElementsAttrs(std::numeric_limits<int64_t>::max())    // never elide
        .elideLargeResourceString(std::numeric_limits<int64_t>::max())   // never elide
        .printLargeElementsAttrWithHex(100);                              // MLIR's default, fixed
    Blake3Stream os;
    module->print(os, flags);
    return os.finish();
}

std::string encodeUnitFacts(const eco::LoweredUnit &lowered) {
    std::string out = kFactsHeader;
    out += '\n';
    appendSection(out, kSections[0], lowered.bodies);
    appendSection(out, kSections[1], lowered.gcReport.stampedDefs);
    appendSection(out, kSections[2], lowered.gcReport.allDefs);
    appendSection(out, kSections[3], lowered.gcReport.leafDecls);
    appendSection(out, kSections[4], lowered.externalNames);
    std::vector<std::string> diagnostics;
    if (!lowered.diagnostics.empty())
        diagnostics.push_back(lowered.diagnostics);
    appendSection(out, kSections[5], diagnostics);
    // The swap facts (CGEN_109), an optional last section written only when
    // there are any, so the text of every other unit is unchanged: the
    // digest, then the loop entries in site order.
    if (!lowered.swap.empty()) {
        std::vector<std::string> swap{lowered.swap.digest};
        swap.insert(swap.end(), lowered.swap.entries.begin(), lowered.swap.entries.end());
        appendSection(out, kSwapSection, swap);
        // The lazy forms' site digests (CGEN_110), one per entry, only when
        // there are any: eager facts text is unchanged.
        if (!lowered.swap.siteDigests.empty())
            appendSection(out, kSwapSitesSection, lowered.swap.siteDigests);
    }
    // The profile layout (CGEN_112), last, only when there is one.
    if (!lowered.profile.empty())
        appendSection(out, kProfileSection, profileLines(lowered.profile));
    return out;
}

llvm::Error decodeUnitFacts(llvm::StringRef facts, eco::LoweredUnit &lowered) {
    auto bad = [](const llvm::Twine &why) {
        return llvm::createStringError(llvm::Twine("unit facts: ") + why);
    };
    // Every line ends with a newline, so the text splits into whole lines and
    // nothing trails the last section.
    if (facts.empty() || facts.back() != '\n')
        return bad("not newline-terminated");
    llvm::SmallVector<llvm::StringRef, 64> lines;
    facts.drop_back().split(lines, '\n', /*MaxSplit=*/-1, /*KeepEmpty=*/true);
    size_t at = 0;
    if (lines.empty() || lines[at++] != kFactsHeader)
        return bad("wrong header");
    std::vector<std::string> parsed[kSectionCount];
    for (int s = 0; s < kSectionCount; ++s) {
        if (at >= lines.size())
            return bad(llvm::Twine("missing section ") + kSections[s]);
        llvm::StringRef line = lines[at++];
        llvm::StringRef count;
        if (!line.consume_front(kSections[s]) || !line.consume_front("="))
            return bad(llvm::Twine("expected section ") + kSections[s]);
        count = line;
        uint64_t n;
        if (count.empty() || count.size() > 9 ||
            count.find_first_not_of("0123456789") != llvm::StringRef::npos ||
            count.getAsInteger(10, n))
            return bad(llvm::Twine("bad count in ") + kSections[s]);
        if (n > lines.size() - at)
            return bad(llvm::Twine("count beyond the text in ") + kSections[s]);
        parsed[s].reserve(n);
        for (uint64_t k = 0; k < n; ++k) {
            std::string name;
            if (!unescapeName(lines[at++], name))
                return bad(llvm::Twine("bad escape in ") + kSections[s]);
            parsed[s].push_back(std::move(name));
        }
    }
    // The optional sections, by name, in their one order: swap (CGEN_109), swap-sites (CGEN_110,
    // only after swap) and profile (CGEN_112); no other order and no repeat.
    eco::LoopSwapFacts swap;
    eco::ProfileLayout profile;
    auto header = [&](const char *name, uint64_t &n) {
        llvm::StringRef line = lines[at];
        return line.consume_front(name) && line.consume_front("=") && !line.empty() &&
               line.size() <= 9 && line.find_first_not_of("0123456789") == llvm::StringRef::npos &&
               !line.getAsInteger(10, n) && n <= lines.size() - at - 1;
    };
    auto isSection = [&](const char *name) {
        return at < lines.size() && lines[at].starts_with(name) &&
               lines[at].size() > strlen(name) && lines[at][strlen(name)] == '=';
    };
    if (isSection(kSwapSection)) {
        uint64_t n = 0;
        if (!header(kSwapSection, n) || n < 2)
            return bad("bad swap section");
        ++at;
        for (uint64_t k = 0; k < n; ++k) {
            std::string name;
            if (!unescapeName(lines[at++], name) || name.empty())
                return bad("bad escape in swap");
            if (k == 0)
                swap.digest = std::move(name);
            else
                swap.entries.push_back(std::move(name));
        }
        // Then, optionally, one site digest per entry (CGEN_110).
        if (isSection(kSwapSitesSection)) {
            uint64_t m = 0;
            if (!header(kSwapSitesSection, m) || m != swap.entries.size())
                return bad("bad swap-sites section");
            ++at;
            for (uint64_t k = 0; k < m; ++k) {
                std::string digest;
                if (!unescapeName(lines[at++], digest) || digest.empty())
                    return bad("bad escape in swap-sites");
                swap.siteDigests.push_back(std::move(digest));
            }
        }
    }
    if (isSection(kProfileSection)) {
        uint64_t n = 0;
        if (!header(kProfileSection, n))
            return bad("bad profile section");
        ++at;
        std::vector<std::string> plines;
        for (uint64_t k = 0; k < n; ++k) {
            std::string text;
            if (!unescapeName(lines[at++], text))
                return bad("bad escape in profile");
            plines.push_back(std::move(text));
        }
        if (!parseProfile(plines, profile))
            return bad("bad profile section");
    }
    if (at != lines.size())
        return bad("trailing lines");
    if (parsed[5].size() > 1 || (parsed[5].size() == 1 && parsed[5][0].empty()))
        return bad("bad diagnostics");
    lowered.bodies = std::move(parsed[0]);
    lowered.gcReport.stampedDefs = std::move(parsed[1]);
    lowered.gcReport.allDefs = std::move(parsed[2]);
    lowered.gcReport.leafDecls = std::move(parsed[3]);
    lowered.externalNames = std::move(parsed[4]);
    lowered.diagnostics = parsed[5].empty() ? std::string() : std::move(parsed[5][0]);
    lowered.swap = std::move(swap);
    lowered.profile = std::move(profile);
    return llvm::Error::success();
}

} // namespace eco::jit
