//===- EcoBackend.h - Shared Eco LLVM backend helpers ---------------------===//
//
// Native Elm code runs on a moving garbage collector, so before LLVM may compile
// it, every call that can start a collection must become a statepoint, a call whose
// live heap pointers are recorded so the collector can find and relocate them. This
// component is the one place that turns an LLVM module translated from Eco's MLIR
// into that form and then into an optimized object file (on disk, or in memory for
// the JIT). Its entry point is `runEcoBackend`.
//
// The lowering leaves some operations as markers: calls to `__eco_*` functions that
// are declared and never defined, such as `__eco_alloc_inline`, `__eco_resolve_fwd`
// and `__eco_value_eq`. A marker stands for inline code. Most of that code needs
// new basic blocks, in places where the MLIR lowering cannot create them. The
// backend expands the markers before RS4GC (LLVM's RewriteStatepointsForGC pass),
// so that RS4GC sees the final control flow and tracks the pointers in it. The
// exceptions are the cast barriers of `Passes/EcoSlotCastBarriers.h`, which must
// stay calls until RS4GC has run and are replaced just after it.
//
// The order of the work follows from two rules. A statepointed call is not inlined
// after RS4GC, so small bodies of `$cap` functions, the fast entry points of
// closures, are inlined just before RS4GC even if they may collect. And a call that
// cannot collect needs no statepoint, so before RS4GC the backend marks functions
// that provably never collect with LLVM's `gc-leaf-function` attribute, or checks
// those marks when the MLIR pipeline already made them. Capacity-check hoisting
// also happens before the allocation markers are expanded: where the nursery space
// for several allocations of fixed size can be checked once, the allocations expand
// without checks of their own, which can leave a function with nothing that
// collects.
//
// After RS4GC, an object-file job is optimized and emitted. A large program may be
// emitted as several partitions on several threads. Usually the module was already
// split in MLIR, before translation (`EcoSplit.h`), and each partition comes here
// on its own as a partition worker (`PartitionWorkerInfo`). A module that was not
// may be split here with `llvm::SplitModule`.
//
// The terms used below: a *GC-free* function is one stamped `gc-leaf-function`
// because no call in it can reach a collection. A *partition worker* is a
// `runEcoBackend` call that lowers one partition of a module split in MLIR, or one
// unit of a JIT program. An *import copy* is an `available_externally` copy of a
// function that another object defines, present only so that it can be inlined.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_BACKEND_H
#define ECO_BACKEND_H

#include "EcoObjectLowering.h"

#include <atomic>
#include <memory>
#include <string>
#include <vector>

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/Support/CodeGen.h"
#include "llvm/Support/Error.h"

namespace llvm {
class Module;
class TargetMachine;
} // namespace llvm

namespace eco {

class LoweringStats;
struct ProfilePoints;   // Defined in EcoProfile.h.

//===----------------------------------------------------------------------===//
// Target machine configuration
//===----------------------------------------------------------------------===//

/// The CPU that `createEcoTargetMachine` targets, chosen by the architecture this
/// code is compiled for: `apple-m1` on AArch64, and `x86-64-v3` (AVX2, BMI2 and
/// FMA, no AVX-512) everywhere else.
///
/// It is pinned rather than detected from the host, so that an object built on a
/// machine with wider vector units still runs on any CPU of the pinned level.
#if defined(__aarch64__) || defined(__arm64__)
inline constexpr const char *kEcoTargetCPU = "apple-m1";
#else
/// The CPU that `createEcoTargetMachine` targets; see the AArch64 definition above.
inline constexpr const char *kEcoTargetCPU = "x86-64-v3";
#endif

/// The subtarget features added to `kEcoTargetCPU`. Empty, because the CPU level
/// already implies the features wanted.
inline constexpr const char *kEcoTargetFeatures = "";

/// The code generation options of an object that `createEcoTargetMachine` builds
/// into the target machine, so that they are not part of `EcoBackendJob`.
///
/// The defaults suit an object that a system linker links.
struct EcoObjectCodegenOptions {
    /// Whether to emit a DWARF FDE for every function, even where the target would
    /// use compact unwind (Apple). A JIT needs it: RuntimeDyld registers only
    /// `__eh_frame`, and the collector's stack walk needs unwind information for
    /// every JIT frame.
    bool dwarfUnwindAlways = false;
    /// Whether to put static initialisers in `.init_array` rather than `.ctors`
    /// (ELF). A JIT needs it: the engine runs `.init_array` entries itself and
    /// refuses `.ctors`. A system linker accepts either, so its objects keep LLVM's
    /// default.
    bool useInitArray = false;
    /// Whether each function gets a section of its own. Turning it off serves only
    /// to measure what the sections cost a JIT link.
    bool functionSections = true;
};

/// Creates a target machine for object emission, for the host's default triple with
/// `kEcoTargetCPU` and `kEcoTargetFeatures`, position-independent code, the small
/// code model, and each data object in its own section. `optLevel` is clamped to 3
/// and becomes the code generation optimization level, and `codegen` adds its
/// options.
///
/// Sets `module`'s target triple, and its data layout on success. On Apple
/// platforms built with `ECO_MACOS_MIN`, the triple names that minimum macOS
/// version.
///
/// The native target must be initialized. Returns null after printing a message to
/// `llvm::errs()` if the target or the machine cannot be created.
std::unique_ptr<llvm::TargetMachine>
createEcoTargetMachine(llvm::Module &module, unsigned optLevel,
                       const EcoObjectCodegenOptions &codegen = {});

/// The target that a JIT unit's object is lowered for. The object cache of
/// `eco-run` makes it part of the key an object is stored under.
struct EcoTargetIdentity {
    std::string triple, cpu, features;
};

/// Returns the triple, CPU and feature string of the target machine that
/// `createEcoTargetMachine` makes with `codegen`. All three are empty if it can
/// make none. It asks a machine made for a scratch module, so the answer cannot
/// drift from what the lowering uses.
///
/// The native target must be initialized.
EcoTargetIdentity ecoTargetIdentity(const EcoObjectCodegenOptions &codegen = {});

/// Returns eco's default LLVM code generation options that have no
/// `TargetOptions` field, as command-line arguments. On an x86-64 host there is
/// one, `-x86-experimental-pref-innermost-loop-alignment=5`, which aligns
/// innermost loops to 32 bytes; on other hosts the list is empty.
///
/// The pointers are to string literals.
std::vector<const char *> defaultCodegenArgs();

/// Returns the `argc` arguments of `argv`, followed by each of `defaultCodegenArgs`
/// that `argv` does not already set, for a tool that parses its own command line.
/// The first pointers are those of `argv`, so the result is valid only as long as
/// they are.
std::vector<const char *> withDefaultCodegenArgs(int argc, char **argv);

/// Parses `defaultCodegenArgs` as a command line, for a driver that never calls
/// `llvm::cl::ParseCommandLineOptions` itself. Only the first call in the process
/// has an effect. A parse error is not reported.
///
/// Call it after the native target is initialized.
void setDefaultCodegenOptions();

/// The settings for one `runRS4GCAndMaybeFramePointers` run.
struct RS4GCOptions {
    /// Where to write the module as text IR before RS4GC; empty for no dump.
    std::string preDumpPath;

    /// Where to write the module as text IR after RS4GC; empty for no dump.
    std::string postDumpPath;

    /// Whether to add `frame-pointer=all` to functions after RS4GC. It goes on the
    /// functions that then contain a statepoint or a call to
    /// `eco_gc_push_stack_range`; a push that was already expanded inline does not
    /// count. With `ECO_FP_LEAF=0` it goes on every defined function.
    bool addFramePointerAttr = false;
};

/// Runs RS4GC on `m` through `addEcoGCPipeline`, with the dumps and frame pointers
/// `opts` asks for. A dump file that cannot be opened is reported on stderr and
/// skipped. The file written is the one that `partitionDumpPath` gives for the dump
/// path.
///
/// When GC-free stamping is on (the default; see `gcFreeLeafMode` in
/// `Passes/EcoCapHoistCore.h`), the stamps are checked on both sides of RS4GC.
/// Before it, a stamped definition must not have linkage that lets another
/// definition replace it at link time, and may make only calls that RS4GC will not
/// turn into statepoints. After it, a stamped definition must contain no
/// statepoint. A failed check stops the process with `llvm::report_fatal_error`.
/// The check after RS4GC runs once the post-RS4GC dump has been written.
void runRS4GCAndMaybeFramePointers(llvm::Module &m,
                                   const RS4GCOptions &opts);

/// Returns an error naming the first defined function of `m` that contains a
/// `gc.statepoint` but lacks `"frame-pointer"="all"`, and success if there is none.
/// The collector's stack walk relies on this: it may leave every frame that has a
/// stack-map record by its frame record.
///
/// The answer holds only for the attributes `m` has when the object is emitted, so
/// a function that emits one calls it after the last IR pass. It changes nothing.
llvm::Error checkStatepointFramePointers(const llvm::Module &m);

/// What `runEcoBackend` produces after the common work of marker expansion and
/// RS4GC.
enum class BackendKind {
    /// Nothing more. The module is left unoptimized after RS4GC, for the caller to
    /// optimize or print. On a partition worker RS4GC is not run unless a dump path
    /// is set.
    DumpLLVMText,

    /// One or more object files, in files or in memory (a JIT unit). Linking stays
    /// with the caller. Inline TLS access to the bump state and the root stack is
    /// used only for this kind, and only with `EcoBackendJob::inlineTls`.
    EmitObjectFile,
};

/// Where optimization runs for an `EmitObjectFile` job, and how much of it.
///
/// Under `Dev` and `Cgu` each partition is optimized on its own, so a function of
/// another partition can be inlined only if the partition has an import copy of it.
enum class ParallelOpt {
    /// The whole module is optimized on one thread, and only object emission is
    /// split.
    None,
    /// Each partition gets the per-function simplification pipeline with no
    /// cost-model inliner: a fast compile and slower code.
    Dev,
    /// Each partition gets the full module pipeline, inlining included.
    Cgu,
};

/// What one partition defines, stamps GC-free and declares gc-leaf, by name, for
/// the check that `joinPartitionGcLeafReports` makes across partitions.
///
/// `stampedDefs` are the defined functions stamped `gc-leaf-function`, and
/// `allDefs` every defined function. Neither holds an import copy. `leafDecls` are
/// the declarations and import copies that carry the attribute. All three stay
/// empty unless GC-free stamping is on.
struct GcLeafPartitionReport {
    std::vector<std::string> stampedDefs, allDefs, leafDecls;
};

/// What a partition worker needs to know about the split, and what it reports back.
///
/// A `runEcoBackend` call with `EcoBackendJob::partition` pointing at one of these
/// lowers one partition of a module split in MLIR, or one unit of a JIT program.
/// The members marked as outputs are written during the call.
struct PartitionWorkerInfo {
    /// The partition's position in the split.
    unsigned index = 0;
    /// The functions that another partition references. Each one defined here with
    /// local linkage is given external linkage and hidden visibility before the
    /// prepass that inlines `$cap` functions, so the inliner cannot delete it.
    std::vector<std::string> exports;
    /// The functions to export only if they survive the prepass. A survivor with
    /// local linkage gets external linkage and hidden visibility. A name with no
    /// definition left is added to `deletedLate`.
    std::vector<std::string> exportsLate;
    /// Output: the names in `exportsLate` that have no definition after the
    /// prepass.
    std::vector<std::string> deletedLate;
    /// Output: the import copies that the prepass marked `alwaysinline` and that
    /// still have a body after it.
    std::vector<std::string> markedSurvivors;
    /// Output: this partition's report, filled after RS4GC by an `EmitObjectFile`
    /// job that emits a single object.
    GcLeafPartitionReport gcReport;
};

/// What a partition worker that lowers one lazy JIT unit renames, and what it
/// reports back.
///
/// After optimization and before emission, each definition `n` in `owned` becomes
/// `bodyPrefix` plus `n`, and a new hidden declaration `n` takes every use that is
/// not the callee of a call. Every address of `n` in the object is then the address
/// of the function's stub, the fixed address that leads to its current code.
struct LazyUnitNames {
    /// The prefix of the body names, `kLazyBodyPrefix` or `kHotBodyPrefix`.
    std::string bodyPrefix = kLazyBodyPrefix;
    /// The functions to rename, by their LLVM names, in which the program's `main` is
    /// `eco_main`. They are the unit's functions, and the first is the unit's head,
    /// whose name ends the symbols of the unit's counter word and profile block. Empty
    /// for an object that holds one loop entry and no body; then nothing is renamed and
    /// no counting or profiling code is added.
    std::vector<std::string> owned;
    /// What the unit's bodies count in the unit's counter word, as `UnitCounting`
    /// describes. The code is added after the renaming.
    UnitCounting counting = UnitCounting::None;
    /// What the unit records about its call sites. With anything but `None`, the
    /// sites that `profilePoints` holds get probes, which write to the unit's
    /// profile block. A site whose probes cannot be placed is marked as lost there.
    UnitProfiling profiling = UnitProfiling::None;
    /// The table that tracks the unit's call sites, or null when the unit neither
    /// records a profile nor has feedback to use. For a profile it holds the sites
    /// that `numberProfileSites` found in the translated module. For feedback it may
    /// hold no sites, but it must still be given, because without it the direct
    /// calls that the feedback asks for are not built. Must outlive the
    /// `runEcoBackend` call, which also writes to it.
    ProfilePoints *profilePoints = nullptr;
    /// Output: `bodyPrefix` plus the name, for each of `owned`, in the same order.
    std::vector<std::string> bodies;
    /// Output: the names the final module uses but does not define, as
    /// `collectExternalNames` lists them, so that the JIT can check that it has
    /// each one.
    std::vector<std::string> externalNames;
};

/// The settings for one `runEcoBackend` call: what to produce, and how.
///
/// The pointers are used only during the call, and what they point to must stay
/// valid that long.
struct EcoBackendJob {
    BackendKind kind = BackendKind::DumpLLVMText;

    /// The target machine to optimize for and emit with. `EmitObjectFile` needs it
    /// to emit a single object, and fails without it. It is also needed for
    /// whole-module optimization, which is silently skipped without it. It may be
    /// null when the module is split here under a parallel tier, because each part
    /// then makes a machine of its own.
    llvm::TargetMachine *tm = nullptr;

    /// The optimization level. At `None` the prepass that inlines `$cap` functions
    /// and all optimization are skipped, and no parallel tier applies.
    llvm::CodeGenOptLevel optLevel = llvm::CodeGenOptLevel::None;

    /// Whether to add frame-pointer attributes, as
    /// `RS4GCOptions::addFramePointerAttr` describes. Emission fails for a module
    /// that contains a statepoint without them, so an `EmitObjectFile` job for code
    /// that may collect must set it.
    bool needsFramePointerAttr = false;

    /// Where to write the module as text IR before RS4GC; empty for no dump. Asking
    /// for this dump or the next keeps RS4GC on the whole module, so the dump shows
    /// all of it.
    std::string preRS4GCDumpPath;
    /// Where to write the module as text IR after RS4GC; empty for no dump.
    std::string postRS4GCDumpPath;

    /// For `EmitObjectFile`, the object file to write, or the first of the files
    /// when the module is split here. When it is empty and `objectBuffer` is null
    /// nothing is emitted. A split with it empty is an error.
    std::string objectFilePath;

    /// For a single `EmitObjectFile` object, the buffer to write it to instead of a
    /// file, as for a JIT unit. When null, `objectFilePath` decides.
    llvm::SmallVectorImpl<char> *objectBuffer = nullptr;

    /// Whether an `EmitObjectFile` job reaches the bump state and the root-stack
    /// cursor, two thread-local variables of the runtime, by inline initial-exec
    /// TLS. When it is false the code reaches them by calls.
    ///
    /// It must be true only where the linker can resolve such an access. A system
    /// linker can. In a JIT, RuntimeDyld links initial-exec TLS relocations
    /// wrongly, so it is true only when the engine links with JITLink and has the
    /// host's thread-pointer offsets (see `ObjectLoweringOptions::jitInlineTls`).
    bool inlineTls = true;

    /// For a partition worker lowering one lazy JIT unit, the renaming to do after
    /// optimization and before emission. Null for every other job.
    LazyUnitNames *lazyUnit = nullptr;

    /// A flag that another thread sets to stop the job, or null for a job that
    /// cannot be cancelled.
    ///
    /// Only the path that emits a single object tests it, at a few points of which
    /// the last is after emission. When a test finds it set, the job stops there and
    /// returns `LoweringCancelled` with the object buffer cleared. A file already
    /// written to `objectFilePath` is left. Under a parallel tier the optimizer also
    /// skips its remaining optional passes once the flag is set. Whole-module
    /// optimization does not read it. While it is clear, the job runs exactly the
    /// passes it would run without it.
    const std::atomic<bool> *cancel = nullptr;

    /// The requested number of emission partitions: 0 for automatic, 1 for none, or
    /// an explicit count. `choosePartitionCountForCount` says how many that gives.
    unsigned splitCodegen = 1;

    /// Whether the output may be split and optimized in parallel at all.
    bool splitEligible = false;

    /// Whether capacity hoisting may assume that no function with internal linkage
    /// has a caller outside the module.
    ///
    /// It must equal the setting that the MLIR plan was computed with
    /// (`EcoPipelineOptions::capClosedWorld`). A module whose plan was made with
    /// the other value is an error.
    bool capClosedWorld = false;

    /// The parallel-optimization tier. Honoured only for `EmitObjectFile` with
    /// `optLevel` above `None` and `splitEligible`; otherwise `None` applies. Under
    /// `Dev` or `Cgu`, RS4GC also runs in each partition's own thread, unless an
    /// RS4GC dump was asked for.
    ParallelOpt parallelOpt = ParallelOpt::None;

    /// Where to record the time of each backend sub-phase, or null for no
    /// recording. Partition threads record into it at the same time, which
    /// `LoweringStats::record` allows.
    LoweringStats *stats = nullptr;

    /// The partition this call lowers, or null when the call lowers a whole module.
    /// Read and written during the call; see `PartitionWorkerInfo`.
    PartitionWorkerInfo *partition = nullptr;

    /// Whether to run RS4GC after optimization instead of before it. Experimental,
    /// and honoured only for `EmitObjectFile` with `parallelOpt` `None`.
    ///
    /// The optimizer then works on IR without statepoints, but it may move a
    /// `ptrtoint` of a heap pointer, such as a tag extraction, across a call that
    /// becomes a statepoint, which leaves a value that is stale after a collection.
    /// Nothing checks for that.
    bool rs4gcAfterOpt = false;
};

/// The object files an `EmitObjectFile` run of `runEcoBackend` wrote.
///
/// `objectFiles` lists every object to link. `ownedTempFiles` is the subset that
/// the backend created as temporary files, which the caller must delete. It never
/// includes `EcoBackendJob::objectFilePath`. Without a split, `objectFiles` holds
/// just `job.objectFilePath`, even when that path is empty and no file was written,
/// and `ownedTempFiles` is empty.
struct EcoBackendResult {
    std::vector<std::string> objectFiles;
    std::vector<std::string> ownedTempFiles;
};

/// Lowers `m` in place for a garbage-collected runtime, and then produces what
/// `job.kind` asks for.
///
/// `m` must already carry its target triple, which the GC-free checks read. Every
/// kind first:
/// - checks the MLIR pipeline's GC-free and capacity-hoisting plan flags for
///   consistency, and removes them and the capacity-hoisting attributes;
/// - expands the markers, with capacity-check hoisting decided just before the allocation markers are expanded;
/// - inlines small `$cap` bodies, unless `job.optLevel` is `None`;
/// - turns the import copies that are left back into declarations, except those
///   stamped GC-free that the optimizer may still inline, and on a partition worker
///   exports what `job.partition` names;
/// - stamps or checks GC-free functions, unless GC-free stamping is switched off;
/// - runs RS4GC with `runRS4GCAndMaybeFramePointers`, unless it is deferred or
///   moved into partition threads, as `EcoBackendJob` says.
///
/// For `EmitObjectFile` it then optimizes and writes the object, or splits `m`. It
/// splits when `job.splitEligible` is set and the partition count from
/// `job.splitCodegen` is above 1. `llvm::SplitModule` makes the parts, and each is
/// emitted on its own thread, part 0 to `job.objectFilePath` and the others to new
/// temporary files. `result` receives the files. It may be null, and is not written
/// for the other kinds.
///
/// Returns an error for inconsistent plan flags or plan facts, a failed check of
/// the GC-free stamps in `m` or across the parts of a split, a declaration used
/// by marker expansion whose gc-leaf attribute is not the expected one, an import
/// copy left before RS4GC, an unnamed global in a partition, a lazy unit that
/// cannot be renamed, a file that cannot be created, a failed optimization or a
/// failed emission. It returns `LoweringCancelled` when `job.cancel` stopped it.
/// After a failed split the temporary files are removed, and whatever was written
/// to `job.objectFilePath` is left. After any error `m` is partly lowered and
/// must not be used. Several internal checks stop the process with
/// `llvm::report_fatal_error` instead.
///
/// The call may run on several threads at once for distinct modules in distinct
/// `LLVMContext`s.
llvm::Error runEcoBackend(llvm::Module &m, const EcoBackendJob &job,
                          EcoBackendResult *result = nullptr);

/// Runs `internalizeAndDCE` with `eco_main` and `__eco_init_globals` as `keep`, the
/// two symbols a program's entry code resolves by name.
///
/// It is only for executable output, because shared-library and object-only output
/// need other symbols to stay visible. Run it before `runEcoBackend`, so that RS4GC
/// and the stack map cover only live functions. A module stamped by MLIR
/// reachability needs `finishReachability` instead.
void internalizeAndDCEForExecutable(llvm::Module &m);

/// Runs LLVM's internalizer on `m`, which gives internal linkage to globals that
/// `keep` does not name, then deletes the globals that nothing reachable uses
/// (LLVM's GlobalDCE). The internalizer leaves some other globals as they are too,
/// such as those LLVM reserves for itself. Internal linkage also lets the optimizer
/// treat the code as non-preemptible.
void internalizeAndDCE(llvm::Module &m, llvm::ArrayRef<std::string> keep);

/// Returns whether `m` carries the `eco-reach` module flag, which says that
/// unreachable code was already erased, and the rest internalized, in MLIR.
bool hasReachabilityStamp(const llvm::Module &m);
/// Finishes MLIR reachability on the LLVM side: removes the `eco-reach` flag and
/// the unused constant expressions left on functions and globals, which would
/// otherwise make a function look address-taken.
///
/// Returns an error if `m` has no `eco-reach` flag. When `ECO_REACH_VALIDATE` is
/// set to a non-empty value other than "0" and `partition` is false, it also runs
/// `internalizeAndDCE(m, keep)` and returns an error if that removed or relinked
/// anything. In a partition the check is skipped, because it would remove
/// definitions that only other partitions use.
llvm::Error finishReachability(llvm::Module &m,
                               llvm::ArrayRef<std::string> keep,
                               bool partition = false);

/// Returns the number of partitions for a module with `numDefinedFns` defined
/// functions, given the request `request` (0 automatic, 1 none, or a count).
///
/// Returns 1 when `eligible` is false, the request is 1, or there are fewer
/// functions than 256 (or than `ECO_SPLIT_MIN_FUNCS`, read once). Otherwise it
/// returns an explicit request as given but at most `numDefinedFns`. For 0 it
/// returns four times the number of hardware threads, at most `numDefinedFns / 128`
/// and never below 2.
unsigned choosePartitionCountForCount(unsigned numDefinedFns, unsigned request,
                                      bool eligible);
/// Records, for the calling thread only, that it lowers partition `i`, or no
/// partition when `i` is -1. Only diagnostic output uses it.
void setPartitionIndex(int i);
/// Returns `path` with `.p<i>` appended when `setPartitionIndex` last gave the
/// calling thread the index i, and `path` unchanged when it gave none or -1. Threads
/// without an index, such as those that lower JIT units, share the unchanged path.
std::string partitionDumpPath(llvm::StringRef path);
/// Returns an error naming the first name in the `leafDecls` of `reports` that some
/// partition defines but no partition stamps. A name that no partition defines is
/// taken to be a runtime or kernel function and is trusted. Returns success at once
/// unless GC-free stamping is on.
llvm::Error joinPartitionGcLeafReports(
    const std::vector<GcLeafPartitionReport> &reports);
/// Compares, for each function `m` defines, `Function::hasAddressTaken` with the
/// MLIR symbol graph's answer in `mlirTaken`, and returns an error if any differ.
/// `eco_main` is looked up as `main` when it is absent, and functions missing from
/// `mlirTaken` were created in LLVM and are skipped. Prints the counts and up to 20
/// mismatches to stderr.
llvm::Error checkAddressTaken(const llvm::Module &m,
                              const llvm::StringMap<bool> &mlirTaken);

/// Prints to `os` the exclusive time of each pass and analysis of the backend's
/// main optimization pipelines that took at least 0.05 s, summed over every
/// thread, longest first, with the total of all of them. Other pass runs, such as
/// that of RS4GC, are not timed. Does nothing unless `ECO_OPT_PASS_TIMES` is set.
void printOptPassTimes(llvm::raw_ostream &os);

/// Returns whether the call census, which counts calls that native code makes,
/// is on in this process: whether `ECO_CALL_CENSUS` is set to a non-empty value
/// other than "0". The variable is read once.
///
/// An object lowered under it that has call sites to count gets an initialiser,
/// which registers its counters. The JIT refuses a tier-1 object that has an
/// initialiser, so `eco-run` turns tiering off while the census is on.
bool callCensusEnabled();

} // namespace eco

#endif // ECO_BACKEND_H
