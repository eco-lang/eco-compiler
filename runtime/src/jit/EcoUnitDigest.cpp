//===- EcoUnitDigest.cpp - Content digests and facts of cached units ------===//
//
// The text form of the unit facts is made of lines, each ended by a newline. The first line gives the version of the
// format. After it come sections. A section is a line `<name>=<count>` followed by that many lines, each holding one
// string, escaped so that it cannot contain a newline.
//
// Six sections are always present, in a fixed order. Up to three more follow, also in a fixed order, and each is
// written only when it has something to say: `swap`, `swap-sites` (only after `swap`) and `profile`. A unit that has
// none of these facts has a text of six sections.
//
//===----------------------------------------------------------------------===//

#include "EcoUnitDigest.h"

#include "mlir/IR/AsmState.h"
#include "mlir/IR/BuiltinAttributes.h"
#include "mlir/IR/OperationSupport.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/Support/BLAKE3.h"
#include "llvm/Support/raw_ostream.h"

#include <cstring>
#include <limits>
#include <optional>

namespace eco::jit {

namespace {

/// An output stream that computes the BLAKE3 digest of what is written to it.
///
/// It does not keep the text, so a large module can be digested as it is printed.
class Blake3Stream final : public llvm::raw_ostream {
public:
    /// Creates a stream to which nothing has been written.
    Blake3Stream() { SetBufferSize(1 << 16); }
    ~Blake3Stream() override { flush(); }
    /// Returns the digest of everything written so far.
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
    uint64_t pos_ = 0;   ///< The number of bytes given to `hasher_`, without those still in the buffer.
};

/// Returns `name` in a form that fits on one line of the facts text: a backslash becomes `\\`, a newline becomes `\n`,
/// and any other byte below 0x20 or above 0x7e becomes `\x` and two hexadecimal digits.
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

/// Writes to `out` the string that `escapeName` turned into `text`, and returns whether every escape in `text` is well
/// formed. If one is not, `out` holds the part before it.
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

/// The first line of the facts text, with the version of the format. `decodeUnitFacts` refuses any other, so the number
/// must change with any change of format that would make an older text be read wrongly.
const char *const kFactsHeader = "eco-unit-facts=2";
/// The number of sections that are always present.
constexpr int kSectionCount = 6;
/// The names of the sections that are always present, in the order in which they are written. `encodeUnitFacts` and
/// `decodeUnitFacts` refer to them by index. The first five hold `bodies`, the `stampedDefs`, `allDefs` and
/// `leafDecls` of `gcReport`, and `externalNames`. `diagnostics` holds the whole text as one string, or nothing if
/// the lowering reported nothing.
const char *const kSections[kSectionCount] = {"bodies",     "stamped-defs",   "all-defs",
                                              "leaf-decls", "external-names", "diagnostics"};
/// The name of the optional section for the loop-swap facts: the digest of the loops together, then the names of the
/// loop entries.
const char *const kSwapSection = "swap";
/// The name of the optional section for the digest of each loop by itself, one for each entry in the `swap` section.
const char *const kSwapSitesSection = "swap-sites";
/// The name of the optional section for the profile layout, in the lines that `profileLines` makes.
const char *const kProfileSection = "profile";

/// Appends to `out` the section `name`, with one escaped line for each string in `names`.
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

/// Returns the lines of the `profile` section for `p`, not yet escaped.
///
/// The first is `words <words> skipped <skipped>`. Each function then has two lines. The first is
/// `f <member> <hash> <blocks> <lost>`, where `<lost>` is 0 or 1. The second is `e`, then for each site a space and
/// `s<ordinal>:<n>`, followed by `@<word>` if the site has words in the profile block and by `!` if it is lost. A lost
/// site can have both.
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

/// Parses `t` as a decimal number of one to ten digits and returns whether it is one and is at most `limit`. `v`
/// receives the number, and is meaningful only if the result is true.
bool parseNumber(llvm::StringRef t, uint64_t limit, uint64_t &v) {
    if (t.empty() || t.size() > 10 || t.find_first_not_of("0123456789") != llvm::StringRef::npos ||
        t.getAsInteger(10, v))
        return false;
    return v <= limit;
}

/// Reads into `p`, which must be empty, the layout that `profileLines` turned into `lines`, and returns whether the
/// lines are well formed. If they are not, `p` may be partly filled.
///
/// Besides the form of the lines, this checks that each function has a site, and that the words of the sites lie
/// within the profile block and do not overlap. To do so it allocates one byte for each word of the block. The number
/// of words is taken from the text and is limited only to 32 bits.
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

namespace {

/// Computes the digest of `moduleStructureDigest`. An object is used for one module.
///
/// Every value and block is given a number, in the order in which they are defined, so that a use can refer to one that
/// is defined later. Each item is written with a length or a count before anything of varying size, so that two different
/// structures cannot give the same bytes.
class StructureHasher {
public:
    explicit StructureHasher(mlir::ModuleOp module) : state_(module.getContext(), printingFlags()) {}

    /// Returns the digest of `module`, or `std::nullopt` if it holds an attribute that says less when it is printed alone
    /// than when the module is printed.
    std::optional<Digest> run(mlir::ModuleOp module) {
        number(module);
        operation(module);
        flush();
        if (unsupported_)
            return std::nullopt;
        return hasher_.final();
    }

    /// Returns flags for the printer that leave nothing out, whatever defaults the command line has set.
    static mlir::OpPrintingFlags printingFlags() {
        mlir::OpPrintingFlags flags;
        flags.printGenericOpForm(true)
            .enableDebugInfo(/*enable=*/true, /*prettyForm=*/false)
            .assumeVerified(true)
            .skipRegions(false)
            .useLocalScope(false)
            .printValueUsers(false)
            .printUniqueSSAIDs(false)
            .printNameLocAsPrefix(false)
            .elideLargeElementsAttrs(std::numeric_limits<int64_t>::max())
            .elideLargeResourceString(std::numeric_limits<int64_t>::max())
            .printLargeElementsAttrWithHex(100);   // MLIR's own default.
        return flags;
    }

private:
    void number(mlir::Operation *op) {
        for (mlir::Value v : op->getResults())
            values_.try_emplace(v, values_.size());
        for (mlir::Region &region : op->getRegions())
            for (mlir::Block &block : region) {
                blocks_.try_emplace(&block, blocks_.size());
                for (mlir::Value v : block.getArguments())
                    values_.try_emplace(v, values_.size());
                for (mlir::Operation &inner : block)
                    number(&inner);
            }
    }

    void operation(mlir::Operation *op) {
        text(op->getName().getStringRef());
        attribute(op->getLoc());
        attribute(op->getPropertiesAsAttribute());
        attribute(op->getDiscardableAttrDictionary());
        count(op->getNumOperands());
        for (mlir::Value v : op->getOperands())
            value(v);
        count(op->getNumResults());
        for (mlir::Type t : op->getResultTypes())
            type(t);
        count(op->getNumSuccessors());
        for (mlir::Block *b : op->getSuccessors())
            count(blocks_.lookup(b));
        count(op->getNumRegions());
        for (mlir::Region &region : op->getRegions()) {
            count(region.getBlocks().size());
            for (mlir::Block &block : region) {
                count(block.getNumArguments());
                for (mlir::BlockArgument a : block.getArguments()) {
                    type(a.getType());
                    attribute(a.getLoc());
                }
                count(block.getOperations().size());
                for (mlir::Operation &inner : block)
                    operation(&inner);
            }
        }
    }

    void value(mlir::Value v) {
        auto it = values_.find(v);
        // A module has no operand from outside it.
        if (it == values_.end())
            unsupported_ = true;
        else
            count(it->second);
    }

    /// Adds `a`, which may be null. The entries of a dictionary are added one by one, because the dictionary of a symbol
    /// occurs only once while most of its entries occur in many.
    void attribute(mlir::Attribute a) {
        if (!a) {
            count(0);
            return;
        }
        if (auto d = mlir::dyn_cast<mlir::DictionaryAttr>(a)) {
            count(1);
            count(d.size());
            for (mlir::NamedAttribute n : d) {
                text(n.getName().getValue());
                attribute(n.getValue());
            }
            return;
        }
        // The type of a string attribute is nearly always none. The printed form below covers one that is not.
        if (auto s = mlir::dyn_cast<mlir::StringAttr>(a); s && mlir::isa<mlir::NoneType>(s.getType())) {
            count(2);
            text(s.getValue());
            return;
        }
        count(3);
        memo(a.getAsOpaquePointer(), [&](llvm::raw_ostream &os) {
            // Where it is used, the identity of a distinct attribute shows only from its number in the module's text, and
            // the content of a resource comes at the end of the text.
            a.walk([&](mlir::Attribute inner) {
                if (mlir::isa<mlir::DistinctAttr, mlir::DenseResourceElementsAttr>(inner))
                    unsupported_ = true;
            });
            a.print(os, state_);
        });
    }

    void type(mlir::Type t) {
        memo(t.getAsOpaquePointer(), [&](llvm::raw_ostream &os) { t.print(os, state_); });
    }

    /// Adds the digest of what `print` writes, which is asked for only once for each `key`.
    void memo(const void *key, llvm::function_ref<void(llvm::raw_ostream &)> print) {
        auto [it, isNew] = printed_.try_emplace(key);
        if (isNew) {
            Blake3Stream os;
            print(os);
            it->second = os.finish();
        }
        raw(it->second.data(), it->second.size());
    }

    void count(uint64_t n) {
        uint8_t bytes[8];
        for (int k = 0; k < 8; ++k)
            bytes[k] = (uint8_t)(n >> (8 * k));
        raw(bytes, sizeof bytes);
    }
    void text(llvm::StringRef s) {
        count(s.size());
        raw(s.data(), s.size());
    }
    void raw(const void *p, size_t n) {
        buffer_.append(static_cast<const char *>(p), n);
        if (buffer_.size() >= (1 << 16))
            flush();
    }
    void flush() {
        hasher_.update(llvm::ArrayRef<uint8_t>(reinterpret_cast<const uint8_t *>(buffer_.data()), buffer_.size()));
        buffer_.clear();
    }

    mlir::AsmState state_;
    llvm::BLAKE3 hasher_;
    std::string buffer_;   ///< What has not been given to `hasher_` yet.
    llvm::DenseMap<mlir::Value, uint64_t> values_;
    llvm::DenseMap<mlir::Block *, uint64_t> blocks_;
    /// The digests of printed attributes and types. The two never share an address, since both live in the context.
    llvm::DenseMap<const void *, Digest> printed_;
    bool unsupported_ = false;
};

} // namespace

Digest unitContentDigest(mlir::ModuleOp module) {
    // Every flag is set, because the constructor takes defaults from MLIR's command-line options where a program has
    // registered them, and those must not change the text.
    const mlir::OpPrintingFlags flags = StructureHasher::printingFlags();
    Blake3Stream os;
    module->print(os, flags);
    return os.finish();
}

Digest moduleStructureDigest(mlir::ModuleOp module) {
    const std::optional<Digest> found = StructureHasher(module).run(module);
    // The mark keeps the two kinds of digest apart.
    Blake3Stream os;
    const Digest d = found ? *found : unitContentDigest(module);
    os << (found ? "structure" : "text") << llvm::StringRef(reinterpret_cast<const char *>(d.data()), d.size());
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
    if (!lowered.swap.empty()) {
        std::vector<std::string> swap{lowered.swap.digest};
        swap.insert(swap.end(), lowered.swap.entries.begin(), lowered.swap.entries.end());
        appendSection(out, kSwapSection, swap);
        if (!lowered.swap.siteDigests.empty())
            appendSection(out, kSwapSitesSection, lowered.swap.siteDigests);
    }
    if (!lowered.profile.empty())
        appendSection(out, kProfileSection, profileLines(lowered.profile));
    return out;
}

llvm::Error decodeUnitFacts(llvm::StringRef facts, eco::LoweredUnit &lowered) {
    auto bad = [](const llvm::Twine &why) {
        return llvm::createStringError(llvm::Twine("unit facts: ") + why);
    };
    // The last newline is dropped, because the split would otherwise give an extra empty line after the last one.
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
    eco::LoopSwapFacts swap;
    eco::ProfileLayout profile;
    // Whether the line at `at` is the header of section `name`, with a count, stored in `n`, that the lines after it
    // can satisfy.
    auto header = [&](const char *name, uint64_t &n) {
        llvm::StringRef line = lines[at];
        return line.consume_front(name) && line.consume_front("=") && !line.empty() &&
               line.size() <= 9 && line.find_first_not_of("0123456789") == llvm::StringRef::npos &&
               !line.getAsInteger(10, n) && n <= lines.size() - at - 1;
    };
    // Whether the line at `at` begins with `name=`. A bad count is then an error in that section, not a sign that the
    // section is absent.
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
    // Nothing can fail from here on, so an error leaves `lowered` unchanged.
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
