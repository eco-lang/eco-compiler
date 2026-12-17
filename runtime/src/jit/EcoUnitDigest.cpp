//===- EcoUnitDigest.cpp - Content digests and facts of cached units ------===//

#include "EcoUnitDigest.h"

#include "mlir/IR/OperationSupport.h"
#include "llvm/Support/BLAKE3.h"
#include "llvm/Support/raw_ostream.h"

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
    return llvm::Error::success();
}

} // namespace eco::jit
