//===- EcoUnitLoweringKey.cpp - Key lines of lowering requests ------------===//
//
// The first part of this file is a check made at compile time. For each struct
// through which settings reach the backend, a constant gives its number of fields,
// the comment on the constant says how each field gets into the cache key or why it
// need not, and a `static_assert` compares the constant with the struct.
//
// When an assertion fails because a field was added, write a key line for the field
// or add it to the comment with the reason why it has none, and then raise the
// count. The assertions check only the number of fields. They do not notice a field
// that is replaced by another or changes its type, a new enumerator, or a new field
// of a struct that is not counted here, such as `UnitFeedback`. Replacing a field
// that has a key line does fail to compile, because the functions below name it.
//
// Some fields need no line because `lowerUnitModule` always gives them the same
// value. Another value there means another build of eco, and the engine key holds the
// build ID.
//
//===----------------------------------------------------------------------===//

#include "EcoUnitLoweringKey.h"

#include <cstddef>

namespace eco::jit {

namespace {

/// A stand-in for a field's initializer, whatever the field's type.
struct AnyField {
    /// Converts to any type. It has no definition, so it can be used only where
    /// nothing is evaluated.
    template <class T>
    operator T() const;
};
/// Returns the number of fields of the aggregate `T`, found by adding initializers to
/// `T{...}` one at a time until it no longer compiles. `A` holds the initializers
/// already accepted, and a caller leaves it empty.
template <class T, class... A>
consteval std::size_t fieldCount() {
    if constexpr (requires { T{A{}..., AnyField{}}; })
        return fieldCount<T, A..., AnyField>();
    else
        return sizeof...(A);
}

/// The number of fields of `ObjectLoweringOptions`: `optLevel`, `flavour`, `unitMaxOps`,
/// `verbose`, `functionSections`, `dataSliceGlobals` and `jitInlineTls`.
///
/// All have a key line except `verbose`, which only asks for progress messages.
constexpr std::size_t kObjectLoweringOptionsFields = 7;
/// The number of fields of `UnitRequest`: `moduleName`, `owned`, `bodyPrefix`, `lowering`,
/// `counting`, `loopSwap`, `loopEntry`, `profiling` and `feedback`.
///
/// All are keyed. These have a line only when they are not at their default, so that the
/// lines of a request without them do not depend on them:
///
/// - `bodyPrefix`, when it is not `kLazyBodyPrefix`, which separates tier 1 from tier 0;
/// - `counting`, `loopSwap` and `profiling`, when they are not `None`, so that objects with
///   different forms never share an entry;
/// - `loopEntry`, when it is not empty, so that two loop entries of one unit never share one;
/// - `feedback`, when it is set, by the digest of its text, so that objects lowered with
///   feedback of different text never share one. The text leaves out `FeedbackSite::n` and
///   `FeedbackSite::entries`, which the digest of the unit's module has to tell apart.
constexpr std::size_t kUnitRequestFields = 9;
/// The number of fields of `EcoObjectCodegenOptions`: `dwarfUnwindAlways`, `useInitArray` and
/// `functionSections`. All have a key line.
constexpr std::size_t kCodegenOptionsFields = 3;
/// The number of fields of `EcoBackendJob`: `kind`, `tm`, `optLevel`, `needsFramePointerAttr`,
/// `preRS4GCDumpPath`, `postRS4GCDumpPath`, `objectFilePath`, `objectBuffer`, `inlineTls`,
/// `lazyUnit`, `cancel`, `splitCodegen`, `splitEligible`, `capClosedWorld`, `parallelOpt`,
/// `stats`, `partition` and `rs4gcAfterOpt`.
///
/// None has a line of its own, because `lowerUnitModule` makes the job:
///
/// - `kind`, `needsFramePointerAttr`, `splitCodegen`, `splitEligible`, `capClosedWorld`,
///   `parallelOpt` and `rs4gcAfterOpt` are constants there.
/// - `optLevel` comes from the keyed `optLevel`, and `inlineTls` from the keyed `flavour` and
///   `jitInlineTls`.
/// - `tm` follows from the triple, CPU and features, which the engine key has, and from the
///   optimization level and the code generation options, which have key lines.
/// - `partition` and `lazyUnit` point to structs that are counted below.
/// - `preRS4GCDumpPath`, `postRS4GCDumpPath` and `objectFilePath` stay empty.
/// - `objectBuffer` receives the object, and `stats` only records times.
/// - `cancel` can only stop the job, which then gives no object.
constexpr std::size_t kBackendJobFields = 18;

static_assert(fieldCount<eco::ObjectLoweringOptions>() == kObjectLoweringOptionsFields,
              "ObjectLoweringOptions: classify the new field for the eco-run cache key");
static_assert(fieldCount<eco::UnitRequest>() == kUnitRequestFields,
              "UnitRequest: classify the new field for the eco-run cache key");
static_assert(fieldCount<eco::EcoObjectCodegenOptions>() == kCodegenOptionsFields,
              "EcoObjectCodegenOptions: classify the new field for the eco-run cache key");
static_assert(fieldCount<eco::EcoBackendJob>() == kBackendJobFields,
              "EcoBackendJob: classify the new field for the eco-run cache key");

/// The number of fields of `PartitionWorkerInfo`, which `lowerUnitModule` fills and passes as
/// `EcoBackendJob::partition`: `index`, `exports`, `exportsLate`, `deletedLate`,
/// `markedSurvivors` and `gcReport`.
///
/// - `index` is 0 and `exportsLate` is empty in every unit.
/// - `exports` has the names in `UnitRequest::owned`, which are keyed, except for
///   `LoopSwap::Entry`, and the names of the loop entries the object defines, which follow
///   from the module and the keyed loop-swap fields.
/// - `deletedLate`, `markedSurvivors` and `gcReport` are outputs. The cache stores `gcReport`
///   among the facts it keeps with an object.
constexpr std::size_t kPartitionWorkerInfoFields = 6;
/// The number of fields of `LazyUnitNames`, which `lowerUnitModule` fills and passes as
/// `EcoBackendJob::lazyUnit`: `bodyPrefix`, `owned`, `counting`, `profiling`, `profilePoints`,
/// `bodies` and `externalNames`.
///
/// - `bodyPrefix`, `owned`, `counting` and `profiling` come from the keyed fields of
///   `UnitRequest` with the same names. `owned` stays empty for `LoopSwap::Entry`, and
///   `profiling` stays `None` if no function of the unit gets a profile layout, because
///   none has a generic call site or because the first that has one needs more than
///   `kTierProfileUnitWordsMax` words.
/// - `profilePoints` follows from the module, the keyed `profiling`, and `feedback` with
///   its resolved arms, for which see `kUnitRequestFields`. The sites that the backend
///   marks as lost in it reach the profile section of the facts that the cache stores with
///   the object.
/// - `bodies` and `externalNames` are outputs, which those facts also hold.
constexpr std::size_t kLazyUnitNamesFields = 7;

static_assert(fieldCount<eco::PartitionWorkerInfo>() == kPartitionWorkerInfoFields,
              "PartitionWorkerInfo: classify the new field for the eco-run cache key");
static_assert(fieldCount<eco::LazyUnitNames>() == kLazyUnitNamesFields,
              "LazyUnitNames: classify the new field for the eco-run cache key");

/// Returns `value` on one line and in printable ASCII, by the rules of
/// `eco::run::cache::escapeKeyValue`: a backslash becomes `\\`, a newline `\n`, and any
/// other byte below 0x20 or from 0x7f up `\xHH`, with two lowercase hex digits.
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

/// Appends the key line `<prefix><name>=<value>` to `out`. `value` is written as it is, so a
/// text that may hold a newline must be escaped first.
void line(std::string &out, llvm::StringRef prefix, llvm::StringRef name, llvm::StringRef value) {
    out += prefix;
    out += name;
    out += '=';
    out += value;
    out += '\n';
}

/// Returns the name of the enumerator `f`, or "?" for a value that is not one. The string is
/// a literal, valid for the whole run.
const char *flavourName(eco::ObjectFlavour f) {
    switch (f) {   // No default, so that a compiler can warn about an unnamed enumerator.
    case eco::ObjectFlavour::Linker: return "Linker";
    case eco::ObjectFlavour::Jit: return "Jit";
    }
    return "?";
}

/// Appends to `out` the key lines of `o`, with `prefix` before each name.
void objectLoweringLines(const eco::ObjectLoweringOptions &o, llvm::StringRef prefix,
                         std::string &out) {
    line(out, prefix, "optLevel", std::to_string(o.optLevel));
    line(out, prefix, "flavour", flavourName(o.flavour));
    // `lowerUnitModule` does not read this one. It decides which functions share a unit, so
    // the digest of the unit's content reflects it. With the line, runs with different caps
    // share no entry even where their units are the same.
    line(out, prefix, "unitMaxOps", std::to_string(o.unitMaxOps));
    line(out, prefix, "functionSections", o.functionSections ? "1" : "0");
    line(out, prefix, "dataSliceGlobals", std::to_string(o.dataSliceGlobals));
    line(out, prefix, "jitInlineTls", o.jitInlineTls ? "1" : "0");
}

} // namespace

bool appendObjectLoweringKey(const eco::ObjectLoweringOptions &options, std::string &out) {
    // A field that asks for an output besides the object must return false here when it is
    // set, before anything is appended.
    objectLoweringLines(options, "", out);
    return true;
}

void appendCodegenKey(const eco::EcoObjectCodegenOptions &codegen, std::string &out) {
    line(out, "codegen.", "dwarfUnwindAlways", codegen.dwarfUnwindAlways ? "1" : "0");
    line(out, "codegen.", "useInitArray", codegen.useInitArray ? "1" : "0");
    // `lowerUnitModule` replaces this value by `ObjectLoweringOptions::functionSections`,
    // which has a line of its own.
    line(out, "codegen.", "functionSections", codegen.functionSections ? "1" : "0");
    line(out, "", "lazy-call-forms", std::to_string(kLazyCallFormsVersion));
}

void appendUnitRequestKey(const eco::UnitRequest &request, std::string &out) {
    line(out, "", "moduleName", escapeValue(request.moduleName));
    // Not sorted: the order of the names is that of the bodies and of the slot stores. Each
    // name is escaped before they are joined, so a 0x1f inside a name becomes `\x1f` and
    // cannot be taken for the separator.
    std::string owned;
    for (size_t k = 0; k < request.owned.size(); ++k) {
        if (k)
            owned += '\x1f';
        owned += escapeValue(request.owned[k]);
    }
    line(out, "", "owned", owned);
    // Each field from here to `feedback` has a line only when it is not at its default. No
    // other line starts with the same name, so a missing line can only mean the default.
    if (request.bodyPrefix != eco::kLazyBodyPrefix)
        line(out, "", "bodyPrefix", escapeValue(request.bodyPrefix));
    if (request.counting != eco::UnitCounting::None)
        line(out, "", "counting", eco::unitCountingName(request.counting));
    if (request.loopSwap != eco::LoopSwap::None)
        line(out, "", "loopSwap", eco::loopSwapName(request.loopSwap));
    if (!request.loopEntry.empty())
        line(out, "", "loopEntry", escapeValue(request.loopEntry));
    if (request.profiling != eco::UnitProfiling::None)
        line(out, "", "profiling", eco::unitProfilingName(request.profiling));
    if (request.feedback)
        line(out, "", "feedback", escapeValue(request.feedback->digest));
    objectLoweringLines(request.lowering, "lowering.", out);
}

} // namespace eco::jit
