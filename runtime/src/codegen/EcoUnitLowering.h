//===- EcoUnitLowering.h - Lower one JIT unit through the AOT backend -----===//
//
// The lazy JIT compiles a program a piece at a time. This component turns the
// MLIR module of one piece into an object in memory. It does so with the backend
// that also compiles programs ahead of time, so the two kinds of native code get
// the same treatment, above all in what the garbage collector relies on.
//
// The piece is a unit: one or more functions, or the data unit, which holds the
// program's global data and can be cut into several modules, called slices.
// `EcoObjectLowering.h` introduces units, their two tiers, loop entries, and the
// stubs that own the functions' public names.
//
// Code for a unit is made in three stages:
//
//   1. Extraction. `buildUnitModuleFor` clones the unit out of the program's
//      module, which stays as it is. For the data unit it is
//      `buildDataUnitModuleFor`, or `cloneDataSliceModule` in `EcoSplit.h`.
//   2. Lowering. `lowerUnitModule` translates that module to LLVM IR, runs the
//      backend on it as on one partition of a program, and emits the object.
//   3. Linking and publishing, which belong to the JIT engine and not to this
//      component.
//
// A `UnitRequest` says how the second stage is to be done, and a `LoweredUnit` is
// its result. The object differs from that of an ahead-of-time partition mainly
// in its names: the body of function `n` is not called `n`, but `n` after a prefix
// that depends on the tier. The name `n` stands for the function's stub, whose
// address does not change when the body is replaced (see `LazyUnitNames`).
//
// A tier-0 object comes from a request of `unitRequestFor` and a module extracted
// with the split facts of the run's base level. A tier-1 object comes from a
// request of `hotUnitRequestFor` and a module extracted with the split facts of
// the tier-1 level. The members and their order are the same, because both take
// them from the one unit plan, but the tier-1 module can hold more functions to
// inline.
//
// Tier-1 code takes over calls from callers that were compiled earlier, and that
// is sound only if two things those callers assumed still hold:
//
// - The function is called in the same way. `lowerUnitModule` compares the calling
//   interface of each body with that of the function as translated, and
//   `LoweredUnit::abiStable` is the answer.
// - A function they took to be free of garbage collection still is. Such a
//   function has LLVM's `gc-leaf-function` attribute, its stamp, and a call to it
//   has no safepoint, so a collection inside it would miss the caller's pointers.
//   `GcLeafLedger` checks the stamps, between units as well as between tiers.
//
// The census functions stop before the backend. They report what a lowering would
// find in a unit, for tests and checking tools.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_UNIT_LOWERING_H
#define ECO_UNIT_LOWERING_H

#include "EcoBackend.h"
#include "EcoObjectLowering.h"
#include "EcoProfileLayout.h"
#include "EcoSplit.h"
#include "EcoUnitPlan.h"

#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/OwningOpRef.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/MemoryBuffer.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace mlir {
class MLIRContext;
}
namespace llvm {
class Function;
}

namespace eco {

/// What `lowerUnitModule` is to make of a unit's module.
///
/// `unitRequestFor`, `hotUnitRequestFor` and `dataUnitRequest` make requests in
/// which every optional form is off, and the caller then sets the ones it wants.
/// `EcoObjectLowering.h` describes the forms and which objects can have them.
///
/// The JIT's object cache makes the request part of the key it stores an object under.
/// `jit/EcoUnitLoweringKey.cpp` does that, and checks the number of members when it is
/// compiled, so a new member must be dealt with there.
struct UnitRequest {
    /// The name of the LLVM module and of the object's buffer. It also begins most
    /// error messages.
    std::string moduleName;
    /// The public names of the unit's functions, its members, with the head first.
    /// The program's `main` is `eco_main` here. Empty for the data unit.
    std::vector<std::string> owned;
    /// `kLazyBodyPrefix` for a tier-0 object or the data unit, `kHotBodyPrefix` for a
    /// tier-1 object. This is what tells `lowerUnitModule` the tier.
    std::string bodyPrefix = kLazyBodyPrefix;
    ObjectLoweringOptions lowering;
    UnitCounting counting = UnitCounting::None;
    LoopSwap loopSwap = LoopSwap::None;
    /// The name of the loop entry to make, `__eco_loop.<k>.<f>`. `LoopSwap::Entry`
    /// needs it, and it must be empty with any other form.
    std::string loopEntry;
    UnitProfiling profiling = UnitProfiling::None;
    /// What tier 0 learned about the targets of the unit's closure calls, or null for
    /// no feedback. Only a tier-1 request may have it. Its arms must have been
    /// resolved by `resolveFeedbackArms`, because an unresolved arm is ignored.
    std::shared_ptr<const UnitFeedback> feedback;
};

/// The result of lowering a unit: its object, and the facts about it that the
/// engine needs to check, link and report it.
///
/// `lowerUnitModule` makes one. The JIT's object cache can restore one, but does not
/// store `abiStable`, `abiChanged` or `profileApplied`.
struct LoweredUnit {
    std::unique_ptr<llvm::MemoryBuffer> object;
    /// The names of the bodies: the request's prefix and the public name of each
    /// member, in member order. Empty for the data unit and for an object that
    /// holds one loop entry.
    std::vector<std::string> bodies;
    /// What the object defines and assumes about GC-free functions. Functions have
    /// their public names here, and loop entries their own.
    GcLeafPartitionReport gcReport;
    /// The names that the final LLVM module uses but does not define, as
    /// `collectExternalNames` lists them. The object can need others, such as library
    /// functions that code generation calls.
    std::vector<std::string> externalNames;
    /// The objects of the data unit's slices after the first, in order, when the
    /// engine lowered it in slices. `object` is then slice 0, and all of them are
    /// linked together. `lowerUnitModule` makes one object and leaves this empty.
    std::vector<std::unique_ptr<llvm::MemoryBuffer>> moreObjects;
    /// The warnings and remarks that LLVM reported during the call and, if `installUnitDiagnosticRouting` was called
    /// for the context, those that MLIR reported during translation. Each has its kind in front and a newline at the
    /// end. Notes are left out, and so are the source locations of MLIR's diagnostics. The text of an LLVM diagnostic
    /// can contain a location. The warnings and remarks are kept instead of printed, so that the caller can print
    /// them only for a unit that comes into use.
    std::string diagnostics;
    /// Whether each body, and each loop entry that the object defines, has the
    /// calling interface that its function had right after translation, as
    /// `memberAbiSignature` gives it. True for the data unit.
    ///
    /// False means a difference only in the result of `lowerUnitModule`. In a unit
    /// restored from the cache it means that the answer is not known, until the
    /// reader sets it.
    bool abiStable = false;
    /// What made `abiStable` false: the public names of members, in member order,
    /// then the names of loop entries.
    std::vector<std::string> abiChanged;
    /// What the request's loop-swap form made. Empty without one, and when no loop of
    /// the unit was admitted.
    LoopSwapFacts swap;
    /// What the words of the unit's profile block mean. Empty without a profiling
    /// form, and when the unit has no generic call site. The object refers to
    /// `__eco_prof.<head>` exactly when `words` is not 0.
    ProfileLayout profile;
    ProfileApplied profileApplied;
};

/// Returns the profile layout that the functions of `request.owned` get when they
/// are numbered in the translated `unitModule`, as `lowerUnitModule` numbers them for
/// `UnitProfiling::Targets`. The form in `request.profiling` is ignored.
///
/// No site is marked as lost, because that is known only after the backend has run.
/// `unitModule` may be rewritten as `lowerUnitModule` describes, and its context needs
/// what `lowerUnitModule` needs.
///
/// Returns a `LoweringError` if the translation fails.
llvm::Expected<ProfileLayout> profileCensus(mlir::ModuleOp unitModule, const UnitRequest &request);

/// Returns, as text, the LLVM IR of the translated `unitModule` with the feedback of
/// `request` applied and then its loop entries added, if its form is `Entries` or
/// `Entry`. This is what a tier-1 lowering gives to the backend, except that
/// `lowerUnitModule` also sets the target triple and the data layout.
///
/// The request is not checked as `lowerUnitModule` checks it, and any other loop-swap
/// form is ignored. `applied` may be null. Otherwise it receives what the feedback
/// did, with 0 for the counts that only the backend can give. It is written once the
/// feedback has been applied, even if the loop entry then fails.
///
/// `unitModule` may be rewritten as `lowerUnitModule` describes, and its context needs
/// what `lowerUnitModule` needs.
///
/// Returns a `LoweringError` if the translation fails or the loop entry cannot be
/// made.
llvm::Expected<std::string> feedbackCensus(mlir::ModuleOp unitModule, const UnitRequest &request,
                                           ProfileApplied *applied);

/// One loop of a unit, with whether it can take part in loop swapping.
struct LoopCensusRow {
    /// The public name of the function that contains the loop.
    std::string function;
    /// The loop's number, as `LoopSwapPlan` defines it, and its nesting depth. The
    /// depth is set only for a refused loop, and stays 1 for an admitted one.
    unsigned number = 0, depth = 1;
    /// Why the loop is refused, or empty when it is admitted.
    std::string refusal;
    /// For an admitted loop, the number of its live-ins, how many of those go through
    /// the transfer area, and the number of its local allocas (see `LoopSwapLoop`).
    /// All are 0 for a refused loop.
    unsigned liveIns = 0, slots = 0, localAllocas = 0;
};

/// Returns a row for each loop of the functions in `request.owned`, as `planLoopSwaps`
/// judges them in the translated `unitModule`. The rows are in the order of `owned`,
/// and within a function the admitted loops come before the refused ones. A function
/// that the module does not define is passed over.
///
/// If `dump` is not null, the LLVM IR of each function that has a loop is appended to
/// it as text.
///
/// `unitModule` may be rewritten as `lowerUnitModule` describes, and its context needs
/// what `lowerUnitModule` needs.
///
/// Returns a `LoweringError` if the translation fails.
llvm::Expected<std::vector<LoopCensusRow>> loopSwapCensus(mlir::ModuleOp unitModule,
                                                          const UnitRequest &request,
                                                          std::string *dump = nullptr);

/// Returns the code generation options of a JIT unit's object: `dwarfUnwindAlways` when
/// this code is compiled for an Apple platform, and `useInitArray` otherwise.
/// `EcoObjectCodegenOptions` says why a JIT needs them.
///
/// `lowerUnitModule` uses these for every request, except that it takes
/// `functionSections` from the request.
EcoObjectCodegenOptions unitCodegenOptions();

/// Returns the tier-0 request for unit `u` of `plan`, with the module name
/// `eco-unit-<head>`, where `<head>` is the public name of the unit's first function.
///
/// `u` must be the number of a unit in `plan`, and the unit must not be empty.
/// Neither is checked.
UnitRequest unitRequestFor(const UnitPlan &plan, uint32_t u,
                           const ObjectLoweringOptions &lowering);

/// Returns the tier-1 request for unit `u` of `plan`: that of `unitRequestFor` with
/// the module name `eco-hot-<head>`, the prefix `kHotBodyPrefix`, and `lowering` with
/// its level replaced by `eco::jit::kTierUpLevel`.
///
/// The module to lower with it is the one that `buildUnitModuleFor` makes with the
/// split facts of that level, which are those that `buildSplitFacts` gives for
/// `splitFactsParamsForLevel(eco::jit::kTierUpLevel)`. Whether the unit may be lowered
/// again at all is for the caller to decide (see `eco::jit::tierEligible`). `u` is as
/// for `unitRequestFor`.
UnitRequest hotUnitRequestFor(const UnitPlan &plan, uint32_t u,
                              const ObjectLoweringOptions &lowering);

/// Returns the request for the data unit, with the module name `eco-data` and no
/// owned function.
UnitRequest dataUnitRequest(const ObjectLoweringOptions &lowering);

/// Builds the module of unit `u` of `plan` for `lowerUnitModule`, as clones from
/// `module`, by the rules of `cloneUnitModule`. The declarations of the program's own
/// symbols, and the import copies, are hidden.
///
/// `module` must have been prepared by `prepareSplitSource`, or stored after that and
/// loaded again. It is not changed, and nothing else may change it during the call.
/// Several threads may call this at once with the same `module` and `facts`, on the
/// condition that `SplitFacts` gives.
///
/// `extraImports` has the MLIR names of further symbols that the module must hold,
/// such as those `armImportNames` returns. `UnitModuleSpec::extraImports` says what
/// becomes of them. A name that `module` does not have is ignored.
///
/// Returns an error if `plan` has no unit `u`, if `module` lacks one of its functions,
/// or if `cloneUnitModule` fails, as it does when `facts` are not bound to `module`.
llvm::Expected<mlir::OwningOpRef<mlir::ModuleOp>>
buildUnitModuleFor(mlir::ModuleOp module, const SplitFacts &facts,
                   const UnitPlan &plan, uint32_t u,
                   llvm::ArrayRef<std::string> extraImports = {});

/// Returns `feedback` with its arms resolved: a copy in which `FeedbackSite::entries`
/// has, for each descriptor of a site, the symbol of the function to call directly.
///
/// The functions come from the initializers of the descriptors, which are globals of
/// the facts' module: for a site with `n` new arguments, the address stored in
/// `EvaluatorDesc::sat[n]`. An entry is an empty string if no function's address is
/// stored there, if the descriptor is not a global with an initializer region, if `n`
/// is 0, or if `facts` are not bound.
///
/// The text and the digest stay the same. If `feedback` is null or has no site, it is
/// returned as it is.
std::shared_ptr<const UnitFeedback> resolveFeedbackArms(const SplitFacts &facts,
                                                        std::shared_ptr<const UnitFeedback> feedback);

/// Returns the symbols that a tier-1 unit module needs so that the backend can build
/// the arms of `feedback`, for `buildUnitModuleFor` to take as `extraImports`.
///
/// For each resolved arm they are its descriptor, its entry and the functions the
/// entry calls directly, as `splitFactsCallees` finds them. Each name comes once, in
/// the order in which the arms first need it. Arms without an entry add nothing.
std::vector<std::string> armImportNames(const SplitFacts &facts, const UnitFeedback &feedback);

/// Builds the module of the data unit, or of one slice of it, for `lowerUnitModule`, as
/// clones from `module`.
///
/// With `maxGlobalsPerObject` 0 the module has every global definition of `module` and
/// hidden declarations of the program symbols they need, and `part` is ignored.
/// Otherwise it is the module of slice `part`, of as many slices as `dataSliceCount`
/// gives, where `dataSliceOf` decides the slice of each definition. A definition of
/// another slice is turned into a hidden declaration, with length 0 if it is an array,
/// and then every declaration that nothing in the module names is dropped. If there is
/// no slice `part`, the module defines no global.
///
/// `definitions` may be null. Otherwise it receives the number of global definitions
/// in the whole data unit, from which the caller can compute the number of slices. It
/// is not written if the call fails.
///
/// Each call clones all the global data, whatever the size of the slice.
/// `planDataSlices` and `cloneDataSliceModule` build the same slices without that, and
/// this function is a reference to compare them with.
///
/// The requirements on `module` and `facts`, and the use from several threads, are as
/// for `buildUnitModuleFor`. Returns an error if `cloneUnitModule` does.
llvm::Expected<mlir::OwningOpRef<mlir::ModuleOp>>
buildDataUnitModuleFor(mlir::ModuleOp module, const SplitFacts &facts,
                       unsigned maxGlobalsPerObject = 0, unsigned part = 0,
                       uint64_t *definitions = nullptr);

/// Returns a text that describes how `function` is called, for comparing the calling
/// interfaces of two functions.
///
/// It has the function type, the calling convention, the GC strategy and, for the
/// return value and each parameter, the attributes that LLVM counts as part of the ABI
/// (`llvm::Attribute::isABIAttr`). It adds `align` for a value passed in memory, which
/// is one marked `byval`, `byref`, `sret`, `inalloca` or `preallocated`. Elsewhere
/// `align` only states a fact about the value, which the optimizer may change. Other
/// attributes, such as `noundef`, and those of the function itself are left out.
std::string memberAbiSignature(const llvm::Function &function);

/// Returns why `object` is not acceptable as a tier-1 object, or an empty string if it
/// is.
///
/// A tier-1 object is linked while the unit's tier-0 object is in use, so it may
/// bring only code and read-only data, such as constants, jump tables and stack maps. It
/// must have no state of its own, nothing that runs when it is loaded, and no symbol
/// that another object may define too. `bodies` has the names it may define, its
/// bodies and its loop entries. The reasons are, in the order of the checks:
///
/// - "initialiser section <name>": it has a section named `.init_array`,
///   `.fini_array`, `.ctors`, `.dtors` or `.preinit_array`, or one of these with a
///   suffix that starts with a dot, or `__mod_init_func` or `__mod_term_func`.
/// - "defines <name>, not a body": it defines a symbol that is not local and not in
///   `bodies`. The underscore that Mach-O puts before a name is disregarded.
/// - "writable data section <name>": it has a writable section that is not empty. Only
///   an ELF object is checked for this.
///
/// An object that cannot be read gives "does not parse: <text>", at whichever check
/// finds it.
std::string hotObjectRefusal(llvm::MemoryBufferRef object,
                             llvm::ArrayRef<std::string> bodies);

/// Lowers `unitModule`, the module of a unit or of a data slice, to one object in
/// memory, in the way `request` says.
///
/// `unitModule` is translated. The translation may first rewrite it into an equivalent
/// form, for example by adding a block where a block names one successor twice with
/// different arguments, so nothing else may use the module during the call. The
/// translations that `prepareSplitSource` registers must be registered on its context,
/// and the native target must be initialized. Several threads may call this at once
/// with different modules of one context, if multithreading is enabled on the context.
/// Each call has an `LLVMContext` and a target machine of its own.
///
/// `stats` may be null. Otherwise the times of the translation and of the backend's
/// phases are recorded in it.
///
/// `cancel` may be null. Otherwise another thread may set it to stop the call, which
/// then returns `LoweringCancelled` and no object. It is read before and after the
/// translation and where `EcoBackendJob::cancel` says, so a flag set after the last of
/// these has no effect. The flag does not affect an object that is returned, so it is
/// not part of the request.
///
/// Any other failure is a `LoweringError` of the stage `Backend`. The call fails:
///
/// - if the request is not consistent, which includes an unknown body prefix, the
///   tier-1 prefix without an owned function, and a form that the tier or the data
///   unit cannot have;
/// - if the translation fails, with the text of the MLIR errors if
///   `installUnitDiagnosticRouting` was called for the context;
/// - if LLVM reports an error diagnostic, such as one about inline assembly;
/// - if the loop entry that the request names cannot be made, or the code added for
///   loop swapping is not valid or is damaged by the backend;
/// - if the backend fails, or `hotObjectRefusal` refuses a tier-1 object.
///
/// A changed calling interface is not a failure: the caller must look at
/// `LoweredUnit::abiStable`. Some internal errors of the backend stop the process, as
/// `runEcoBackend` says.
llvm::Expected<LoweredUnit> lowerUnitModule(mlir::ModuleOp unitModule,
                                            const UnitRequest &request,
                                            LoweringStats *stats = nullptr,
                                            const std::atomic<bool> *cancel = nullptr);

/// Returns whether the calling thread is in the backend stage of `lowerUnitModule`,
/// which lasts from the end of a successful translation until the call starts to
/// destroy its LLVM module and context, just before it returns.
///
/// In this stage the call no longer uses the MLIR context, which it shares with other
/// threads. A handler of LLVM's fatal errors can therefore stop the thread there
/// without leaving a lock of that context held.
bool inUnitBackendStage();

/// Installs a diagnostic handler on `context` that collects the errors, warnings and
/// remarks that MLIR reports on a thread while `lowerUnitModule` translates a unit
/// there. If the translation fails, the text of the errors becomes part of the call's
/// error. If it succeeds, they are dropped. Warnings and remarks go to
/// `LoweredUnit::diagnostics`. Attached notes and source locations are not kept. Any
/// other diagnostic is passed on to the handlers installed before.
///
/// Call it once for each context, before units are lowered from it. The handler stays
/// installed.
void installUnitDiagnosticRouting(mlir::MLIRContext &context);

/// A record of which functions the objects linked so far define, stamp GC-free and
/// assume to be GC-free, against which each further object is checked.
///
/// An object that declares a program function with the `gc-leaf-function` attribute
/// calls it without a safepoint. That is sound only if the object that defines the
/// function has stamped it too. Units are linked one by one and in no fixed order, so
/// either of the two can come first. `joinPartitionGcLeafReports` makes the same check
/// for partitions whose reports are all there at once.
///
/// A ledger starts empty. Check a report before the object is linked, and commit it
/// afterwards. A function that no committed report defines is not an error: it may be
/// defined later, or belong to the runtime.
///
/// A ledger does no locking. While one thread commits, no other may use it.
class GcLeafLedger {
public:
    /// Checks `report` against the committed ones. Returns an error, which names
    /// the function, if one of them assumes a function to be GC-free and the other
    /// defines it without a stamp. The ledger is not changed.
    llvm::Error check(const GcLeafPartitionReport &report) const;
    /// Adds `report`, which must have passed `check`, once its object is linked.
    void commit(const GcLeafPartitionReport &report);
    /// Checks the report of a tier-1 object whose unit's tier-0 report is committed.
    /// Call it as well as `check`.
    ///
    /// Returns an error if `report` defines without a stamp a function whose tier-0
    /// definition is stamped. Callers already linked may have no safepoint at their
    /// calls to it, so a body that can collect must not take its place. The same holds
    /// for a loop entry, which goes on with a call of its function: it must be stamped
    /// if the function's tier-0 definition is. The ledger is not changed.
    llvm::Error checkRelower(const GcLeafPartitionReport &report) const;
    /// Adds the report of a tier-1 object that passed `check` and `checkRelower`, once
    /// the object is linked. Only its assumptions are added. The definitions stay as
    /// tier 0 has them, so a stamp that only tier 1 has is not relied on, because the
    /// tier-0 code can still run.
    void commitRelower(const GcLeafPartitionReport &report);

private:
    // The functions that the reports given to `commit` define and stamp, and those that
    // any added report assumes to be GC-free and `defs_` does not have. Runtime
    // functions stay in the last for good.
    llvm::StringSet<> defs_, stamped_, pendingLeafDecls_;
};

} // namespace eco

#endif // ECO_UNIT_LOWERING_H
