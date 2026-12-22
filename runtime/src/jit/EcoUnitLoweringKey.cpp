//===- EcoUnitLoweringKey.cpp - Key lines of lowering requests ------------===//

#include "EcoUnitLoweringKey.h"

#include <cstddef>

namespace eco::jit {

namespace {

// Counts an aggregate's fields: the largest number of initialisers `T{...}`
// accepts (plans/eco-run-jit-13-warm-start-cache.md, Design 4.2).
struct AnyField {
    template <class T>
    operator T() const;   // unevaluated use only
};
template <class T, class... A>
consteval std::size_t fieldCount() {
    if constexpr (requires { T{A{}..., AnyField{}}; })
        return fieldCount<T, A..., AnyField>();
    else
        return sizeof...(A);
}

// A new field: key it (or name it below as not keyed, with the reason), then
// raise the count.
constexpr std::size_t kObjectLoweringOptionsFields = 7;
// optLevel, flavour, unitMaxOps, verbose, functionSections, dataSliceGlobals, jitInlineTls
constexpr std::size_t kUnitRequestFields = 9;
// moduleName, owned, bodyPrefix, lowering, counting, loopSwap, loopEntry, profiling, feedback
// bodyPrefix: keyed, by a line only when it is not kLazyBodyPrefix, so the lines of a tier-0
// request are the ones written before the field existed (CGEN_107).
// counting: keyed, by a line only when it is not UnitCounting::None, so the lines of an
// uncounted request are unchanged and a counted object never shares an entry with an uncounted
// one (CGEN_108).
// loopSwap: keyed, by a line only when it is not LoopSwap::None, so the lines of a request
// without the form are unchanged, and an object with swap sites or loop entries never shares an
// entry with one without (CGEN_109).
// loopEntry: keyed, by a line only when it is not empty (only with LoopSwap::Entry), so the
// lines of every other request are unchanged and two entries of one unit never share an entry
// (CGEN_110).
// profiling: keyed, by a line only when it is not UnitProfiling::None, so the lines of an
// unprofiled request are unchanged and a profiled object never shares an entry with an
// unprofiled one (CGEN_112).
// feedback: keyed, by `feedback=<digest of its canonical text>` only when set (tier 1 only), so
// objects lowered with different arms never share an entry (CGEN_112, CGEN_113).
constexpr std::size_t kCodegenOptionsFields = 3;   // dwarfUnwindAlways, useInitArray, functionSections
constexpr std::size_t kBackendJobFields = 18;
// kind, tm, optLevel, needsFramePointerAttr, preRS4GCDumpPath, postRS4GCDumpPath, objectFilePath,
// objectBuffer, inlineTls, lazyUnit, cancel, splitCodegen, splitEligible, capClosedWorld,
// parallelOpt, stats, partition, rs4gcAfterOpt. lowerUnitModule fills every one itself:
// constants of lowerUnitModule (covered by the build ID): kind, needsFramePointerAttr,
// splitCodegen, splitEligible, capClosedWorld, parallelOpt, rs4gcAfterOpt; from keyed fields:
// optLevel (optLevel), inlineTls (flavour, jitInlineTls), tm (the triple, cpu and features
// lines and appendCodegenKey); side outputs, empty in units: preRS4GCDumpPath,
// postRS4GCDumpPath; outputs: objectFilePath, objectBuffer; observes: stats; derived from
// UnitRequest::owned: partition (exports), lazyUnit (renaming); cancel only stops a job, which
// then yields no object.

static_assert(fieldCount<eco::ObjectLoweringOptions>() == kObjectLoweringOptionsFields,
              "ObjectLoweringOptions: classify the new field for the eco-run cache key");
static_assert(fieldCount<eco::UnitRequest>() == kUnitRequestFields,
              "UnitRequest: classify the new field for the eco-run cache key");
static_assert(fieldCount<eco::EcoObjectCodegenOptions>() == kCodegenOptionsFields,
              "EcoObjectCodegenOptions: classify the new field for the eco-run cache key");
static_assert(fieldCount<eco::EcoBackendJob>() == kBackendJobFields,
              "EcoBackendJob: classify the new field for the eco-run cache key");

// The structs lowerUnitModule fills and hands to the backend through
// EcoBackendJob::partition and EcoBackendJob::lazyUnit (13 review K8): a new
// input field there changes objects as a new EcoBackendJob field would.
constexpr std::size_t kPartitionWorkerInfoFields = 6;
// index: 0 in every unit (a constant of lowerUnitModule, covered by the build ID); exports:
// UnitRequest::owned (keyed in the request lines); exportsLate: empty in every unit (a
// constant); deletedLate, markedSurvivors, gcReport: outputs (gcReport reaches the facts).
constexpr std::size_t kLazyUnitNamesFields = 7;
// bodyPrefix: UnitRequest::bodyPrefix (keyed); owned: UnitRequest::owned (keyed); counting:
// UnitRequest::counting (keyed); profiling: UnitRequest::profiling (keyed); profilePoints: side
// state derived from the translated module and the keyed profiling and feedback fields (its
// site lost flags reach the facts' profile section); bodies, externalNames: outputs (in the
// facts).
static_assert(fieldCount<eco::PartitionWorkerInfo>() == kPartitionWorkerInfoFields,
              "PartitionWorkerInfo: classify the new field for the eco-run cache key");
static_assert(fieldCount<eco::LazyUnitNames>() == kLazyUnitNamesFields,
              "LazyUnitNames: classify the new field for the eco-run cache key");

// Escapes a key value: `\` as `\\`, a newline as `\n`, every other byte below
// 0x20 or from 0x7f as `\xHH` (as eco::run::cache::escapeKeyValue).
std::string escapeValue(llvm::StringRef value) {
    static const char hex[] = "0123456789abcdef";
    std::string out;
    for (unsigned char c : value) {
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

void line(std::string &out, llvm::StringRef prefix, llvm::StringRef name, llvm::StringRef value) {
    out += prefix;
    out += name;
    out += '=';
    out += value;
    out += '\n';
}

const char *flavourName(eco::ObjectFlavour f) {
    switch (f) {   // no default: a new enumerator must be named here
    case eco::ObjectFlavour::Linker: return "Linker";
    case eco::ObjectFlavour::Jit: return "Jit";
    }
    return "?";
}

void objectLoweringLines(const eco::ObjectLoweringOptions &o, llvm::StringRef prefix,
                         std::string &out) {
    line(out, prefix, "optLevel", std::to_string(o.optLevel));
    line(out, prefix, "flavour", flavourName(o.flavour));
    // The effective cap (ECO_JIT_UNIT_MAX_OPS or kDefaultUnitMaxOps). It
    // decides which unit modules exist, so the content digest covers it too;
    // keyed anyway, as sub-plan 05 asks, so 0 and 1 (the same plan) never
    // share entries.
    line(out, prefix, "unitMaxOps", std::to_string(o.unitMaxOps));
    // verbose: not keyed, it only prints progress lines.
    line(out, prefix, "functionSections", o.functionSections ? "1" : "0");
    line(out, prefix, "dataSliceGlobals", std::to_string(o.dataSliceGlobals));
    line(out, prefix, "jitInlineTls", o.jitInlineTls ? "1" : "0");
}

} // namespace

bool appendObjectLoweringKey(const eco::ObjectLoweringOptions &options, std::string &out) {
    // No field of ObjectLoweringOptions asks for a side output today; one that
    // does returns false here when it is set.
    objectLoweringLines(options, "", out);
    return true;
}

void appendCodegenKey(const eco::EcoObjectCodegenOptions &codegen, std::string &out) {
    line(out, "codegen.", "dwarfUnwindAlways", codegen.dwarfUnwindAlways ? "1" : "0");
    line(out, "codegen.", "useInitArray", codegen.useInitArray ? "1" : "0");
    // lowerUnitModule takes functionSections from ObjectLoweringOptions; the
    // value here is unitCodegenOptions()'s, keyed all the same.
    line(out, "codegen.", "functionSections", codegen.functionSections ? "1" : "0");
    line(out, "", "lazy-call-forms", std::to_string(kLazyCallFormsVersion));
}

void appendUnitRequestKey(const eco::UnitRequest &request, std::string &out) {
    line(out, "", "moduleName", escapeValue(request.moduleName));
    // Member order, not sorted: the order of the bodies and of the slot stores.
    // Each name is escaped before the join, so a 0x1f inside a name (escaped
    // to `\x1f`) never reads as a separator and the line is injective on its
    // own (13 review K10).
    std::string owned;
    for (size_t k = 0; k < request.owned.size(); ++k) {
        if (k)
            owned += '\x1f';
        owned += escapeValue(request.owned[k]);
    }
    line(out, "", "owned", owned);
    // Absent for the default: no other line starts with `bodyPrefix=`, so the
    // lines stay injective and a tier-0 request's lines do not change.
    if (request.bodyPrefix != eco::kLazyBodyPrefix)
        line(out, "", "bodyPrefix", escapeValue(request.bodyPrefix));
    // The same rule for the counting form (CGEN_108): `counting=entries` or
    // `counting=entries+loops`, absent for `None`.
    if (request.counting != eco::UnitCounting::None)
        line(out, "", "counting", eco::unitCountingName(request.counting));
    // And for the loop-swap form (CGEN_109): `loopSwap=sites` or `loopSwap=entries`.
    if (request.loopSwap != eco::LoopSwap::None)
        line(out, "", "loopSwap", eco::loopSwapName(request.loopSwap));
    // And the one entry of an entry object (CGEN_110), absent when empty.
    if (!request.loopEntry.empty())
        line(out, "", "loopEntry", escapeValue(request.loopEntry));
    // The profiling form and the feedback (CGEN_112), each absent by default.
    if (request.profiling != eco::UnitProfiling::None)
        line(out, "", "profiling", eco::unitProfilingName(request.profiling));
    if (request.feedback)
        line(out, "", "feedback", escapeValue(request.feedback->digest));
    objectLoweringLines(request.lowering, "lowering.", out);
}

} // namespace eco::jit
