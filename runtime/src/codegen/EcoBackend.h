//===- EcoBackend.h - Shared Eco LLVM backend helpers ---------------------===//
//
// Generated Elm code runs on a moving garbage collector, so before LLVM may
// compile it, every call that can start a collection must become a
// statepoint, a call whose live heap pointers are recorded so the collector
// can find and relocate them. This component is the one place that turns an
// LLVM module produced from Eco's MLIR into that form and then into an
// optimized object file (on disk, or in memory for the JIT). Its entry point
// is `runEcoBackend`.
//
// The lowering leaves some operations as markers: calls to declaration-only
// `__eco_*` functions such as `__eco_alloc_inline`, `__eco_resolve_fwd` and
// `__eco_value_eq`. A marker stands for code that needs new basic blocks in
// places where the MLIR lowering cannot create them. The backend expands every
// marker into open code before RS4GC (LLVM's RewriteStatepointsForGC), so that
// RS4GC sees the final control flow and tracks the pointers in it.
//
// The order of the work follows from two rules. A statepointed call is not
// inlined after RS4GC, so small `$cap` fast-evaluator bodies that may collect
// are inlined just before RS4GC. And a call
// that cannot collect needs no statepoint, so before RS4GC the backend marks
// functions that provably never collect with LLVM's `gc-leaf-function`
// attribute, or checks those marks when the MLIR pipeline already made them
// (CGEN_072). Capacity-check hoisting (CGEN_074) also happens before marker
// expansion completes: where the nursery space for a run of fixed-size
// allocations can be checked once, the allocations expand without their own
// checks, which can leave a function with nothing that collects.
//
// After RS4GC, an object-file job is optimized and emitted. A large executable
// may be emitted as several partitions on several threads. When the module was
// split in MLIR before translation (`EcoSplit`), each partition comes here on
// its own as a partition worker (`PartitionWorkerInfo`); otherwise the module
// may be split here with `llvm::SplitModule`.
//
// The terms used below: a *GC-free* function is one stamped
// `gc-leaf-function` because nothing it calls can collect. A *partition
// worker* is a call that lowers one partition of a split module. An *import
// copy* is an `available_externally` copy of a `$cap` function that another
// partition owns, present only so it can be inlined.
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
struct ProfilePoints;   // EcoProfile.h (CGEN_112)

//===----------------------------------------------------------------------===//
// Target machine configuration
//===----------------------------------------------------------------------===//

// The CPU that `createEcoTargetMachine` targets, chosen by the architecture
// this code is compiled for: `x86-64-v3` (AVX2, BMI2 and FMA, no AVX-512)
// on x86-64, and `apple-m1` on AArch64.
//
// It is pinned rather than detected from the host, so that an object built
// on a machine with wider vector units still runs on any CPU of the pinned
// level.
#if defined(__aarch64__) || defined(__arm64__)
inline constexpr const char *kEcoTargetCPU = "apple-m1";
#else
inline constexpr const char *kEcoTargetCPU = "x86-64-v3";
#endif

// The subtarget features added to `kEcoTargetCPU`. Empty, because the CPU
// level already implies the features wanted, and nothing host-specific is
// added.
inline constexpr const char *kEcoTargetFeatures = "";

/**
 * Code generation options of an object that are not part of `EcoBackendJob`
 * (the object flavour of CGEN_103 that lives in the target machine).
 */
struct EcoObjectCodegenOptions {
    // Emit a DWARF FDE for every function, even where the target would use
    // compact unwind (Apple). A JIT needs it: RuntimeDyld registers only
    // `__eh_frame`, and the collector's stack walk needs every JIT frame's
    // unwind information.
    bool dwarfUnwindAlways = false;
    // Put static initialisers in `.init_array` rather than `.ctors` (ELF). A
    // JIT needs it: the engine runs `.init_array` entries itself and refuses
    // `.ctors`. A system linker accepts either, so AOT objects keep LLVM's
    // default.
    bool useInitArray = false;
    // Each function in its own section (the default, as AOT objects have it).
    // Off only where a JIT object's per-section link cost is measured
    // (plans/eco-run-jit-11-jitlink.md, step 0, configurations C and D).
    bool functionSections = true;
};

// Creates the target machine for AOT object emission, for the host's default
// triple with `kEcoTargetCPU` and `kEcoTargetFeatures`, position-independent
// code, the small code model, and each function and data object in its own
// section. `optLevel` is clamped to 3 and becomes the codegen optimization
// level.
//
// Sets `module`'s target triple, and its data layout on success. On Apple
// platforms built with `ECO_MACOS_MIN`, the triple names that minimum macOS
// version. `codegen` adds the options of `EcoObjectCodegenOptions`; the
// default changes nothing. Returns null after printing a message to
// `llvm::errs()` if the target or the machine cannot be created.
std::unique_ptr<llvm::TargetMachine>
createEcoTargetMachine(llvm::Module &module, unsigned optLevel,
                       const EcoObjectCodegenOptions &codegen = {});

/**
 * The target a JIT unit is lowered for: what the eco-run object cache keys
 * (plans/eco-run-jit-13-warm-start-cache.md, Design 4.8).
 */
struct EcoTargetIdentity {
    std::string triple, cpu, features;
};

// The triple, CPU and feature string of the target machine
// `createEcoTargetMachine` makes with `codegen`, on a scratch module, so the
// cache key and the lowering cannot drift apart. The native target must be
// initialised. All three empty if no target machine can be made.
EcoTargetIdentity ecoTargetIdentity(const EcoObjectCodegenOptions &codegen = {});

// Returns eco's default LLVM code generation options that have no
// `TargetOptions` field, as command-line arguments: innermost loops aligned to
// 32 bytes (`-x86-experimental-pref-innermost-loop-alignment=5`, x86 hosts
// only; plans/mlir-split-backend-08-partition-invariant-inlining.md §2e).
// They are set through the command line because LLVM's option registry does
// not hold these target options outside `llvm::cl::ParseCommandLineOptions`.
std::vector<const char *> defaultCodegenArgs();

// Returns `argv` with each of `defaultCodegenArgs` appended that `argv` does
// not already set, for a tool that parses its own command line.
std::vector<const char *> withDefaultCodegenArgs(int argc, char **argv);

// Parses `defaultCodegenArgs` once per process, for a driver that never calls
// `llvm::cl::ParseCommandLineOptions` itself. Call it after the native target
// is initialized.
void setDefaultCodegenOptions();

/**
 * The settings for one `runRS4GCAndMaybeFramePointers` run.
 */
struct RS4GCOptions {
    // Where to write the module as text IR before RS4GC; empty for no dump.
    std::string preDumpPath;

    // Where to write the module as text IR after RS4GC; empty for no dump.
    std::string postDumpPath;

    // Whether to add `frame-pointer=all` to functions after RS4GC. By
    // default it goes only on functions that contain a statepoint or call
    // `eco_gc_push_stack_range`; with `ECO_FP_LEAF=0` it goes on every
    // defined function.
    bool addFramePointerAttr = false;
};

// Runs RS4GC on `m` through `addEcoGCPipeline`, with the dumps and frame
// pointers `opts` asks for. A dump file that cannot be opened is reported on
// stderr and skipped. A dump path is suffixed with the partition index on a
// partition worker's thread (see `setPartitionIndex`).
//
// When GC-free stamping is on (its default; `gcFreeLeafMode` in
// `Passes/EcoCapHoistCore.h`), the stamps are checked on both sides of RS4GC:
// before, a stamped definition must not have interposable or
// `available_externally` linkage and may make only calls RS4GC will not
// statepoint; after, it must contain no statepoint. A failed check stops the
// process with `llvm::report_fatal_error`; a failure of the check after
// RS4GC comes after the post-RS4GC dump has been written.
void runRS4GCAndMaybeFramePointers(llvm::Module &m,
                                   const RS4GCOptions &opts);

// CGEN_073, HEAP_101: returns an error naming the first defined function of
// `m` that contains a `gc.statepoint` but lacks `"frame-pointer"="all"`, so a
// stack walk may leave every frame with a stack-map record by its frame
// record. Runs after the last IR pass, first in every function that calls
// `TargetMachine::addPassesToEmitFile` (`emitObjectTo`, which writes every AOT
// object and every JIT unit). Read-only: emits and changes nothing.
llvm::Error checkStatepointFramePointers(const llvm::Module &m);

/**
 * What `runEcoBackend` produces after the common work of marker expansion
 * and RS4GC.
 */
enum class BackendKind {
    // Nothing more: the module is left after RS4GC, unoptimized, for the
    // caller to optimize or print.
    DumpLLVMText,

    // One or more optimized object files, in files or in memory (a JIT
    // unit). Linking stays with the caller. Inline TLS access to the bump
    // state and the root stack is used only for this kind, and only with
    // `EcoBackendJob::inlineTls`.
    EmitObjectFile,
};

/**
 * Where optimization runs for an `EmitObjectFile` job, and how much of it.
 *
 * Under `Dev` and `Cgu` each partition is optimized on its own thread, so no
 * function is inlined into a function of another partition.
 */
enum class ParallelOpt {
    // The whole module is optimized on one thread, and only object emission
    // is split.
    None,
    // Each partition gets the per-function simplification pipeline with no
    // cost-model inliner: a fast compile and slower code.
    Dev,
    // Each partition gets the full module pipeline, inlining included.
    Cgu,
};

/**
 * The names one partition defines, stamps GC-free, and declares as
 * gc-leaf, for the check that `joinPartitionGcLeafReports` makes across
 * partitions. Filled only when GC-free stamping is on.
 *
 * `stampedDefs` are the defined functions stamped `gc-leaf-function`,
 * `allDefs` every defined function, and `leafDecls` the declarations that
 * carry the attribute.
 */
struct GcLeafPartitionReport {
    std::vector<std::string> stampedDefs, allDefs, leafDecls;
};

/**
 * What a partition worker needs to know about the split, and what it
 * reports back. A `runEcoBackend` call with `EcoBackendJob::partition`
 * pointing at one of these lowers one partition of a module split in MLIR.
 *
 * The outputs are written during the call.
 */
struct PartitionWorkerInfo {
    // The partition's position in the split.
    unsigned index = 0;
    // Functions another partition references. Each local one is given
    // external linkage and hidden visibility before the prepass, so the
    // inliner cannot delete it.
    std::vector<std::string> exports;
    // Functions exported only if they survive the prepass. A survivor that
    // is local gets external linkage and hidden visibility; a name with no
    // definition left is added to `deletedLate`.
    std::vector<std::string> exportsLate;
    // Output: the names in `exportsLate` that have no definition after the
    // prepass.
    std::vector<std::string> deletedLate;
    // Output: import copies the prepass marked `alwaysinline` that still
    // have a body after it. Their bodies are then deleted.
    std::vector<std::string> markedSurvivors;
    // Output: this partition's report, filled after RS4GC on the
    // single-object path.
    GcLeafPartitionReport gcReport;
};

/**
 * What a partition worker that lowers one lazy JIT unit
 * (plans/eco-run-jit-05-lazy-engine.md, CGEN_106) renames, and what it
 * reports back.
 *
 * After optimisation and before emission, each owned definition `n` becomes
 * `bodyPrefix` plus `n` (`__eco_body.n` at tier 0, `__eco_hot.n` in a tier-1
 * object, CGEN_107), and a new hidden declaration `n` takes every use that is
 * not the callee of a call, so every address of `n` is the function's stub.
 */
struct LazyUnitNames {
    // The prefix of the body names: `UnitRequest::bodyPrefix`, one of
    // `kLazyBodyPrefix` and `kHotBodyPrefix`.
    std::string bodyPrefix = kLazyBodyPrefix;
    // The unit's functions, by their LLVM names (`main` is `eco_main`).
    std::vector<std::string> owned;
    // `UnitRequest::counting` (CGEN_108): with anything but `None`, each body
    // adds 1 to `__eco_count.<owned[0]>` at its entry (and, under
    // `EntriesAndLoops`, in each loop latch), after the renaming.
    UnitCounting counting = UnitCounting::None;
    // `UnitRequest::profiling` (CGEN_112): with anything but `None`, the
    // sites `profilePoints` holds get their probes of
    // `__eco_prof.<owned[0]>`, beside the counters.
    UnitProfiling profiling = UnitProfiling::None;
    // The side table `numberProfileSites` made on the translated module
    // (EcoProfile.h); owned by `lowerUnitModule`, null without a form or
    // feedback arms. Its lost flags and arm counts are outputs.
    ProfilePoints *profilePoints = nullptr;
    // Output: `bodyPrefix` plus `<n>` for each of `owned`, in the same order.
    std::vector<std::string> bodies;
    // Output: the names the final module uses but does not define
    // (`collectExternalNames`), for the JIT's per-unit symbol check.
    std::vector<std::string> externalNames;
};

/**
 * The settings for one `runEcoBackend` call: what to produce, and how.
 */
struct EcoBackendJob {
    BackendKind kind = BackendKind::DumpLLVMText;

    // The target machine to optimize for and emit with. Needed for single
    // object emission, which fails without it, and for whole-module
    // optimization, which is skipped without it. May be null otherwise. Must
    // outlive the call.
    llvm::TargetMachine *tm = nullptr;

    // The optimization level. At `None` the `$cap` inline prepass and all
    // optimization are skipped, and no parallel tier applies.
    llvm::CodeGenOptLevel optLevel = llvm::CodeGenOptLevel::None;

    // Whether to add frame-pointer attributes, as
    // `RS4GCOptions::addFramePointerAttr` describes.
    bool needsFramePointerAttr = false;

    // Where to write the module as text IR before and after RS4GC; empty for
    // no dump. Asking for either keeps RS4GC on the whole module, so the
    // dump shows all of it.
    std::string preRS4GCDumpPath;
    std::string postRS4GCDumpPath;

    // For `EmitObjectFile`, the object file to write, or the first of the
    // files when the module is split. When it is empty and `objectBuffer` is
    // null nothing is emitted, and a split is an error.
    std::string objectFilePath;

    // For a single `EmitObjectFile` object: where to write it in memory
    // instead of a file (a JIT unit). Null: `objectFilePath` decides.
    llvm::SmallVectorImpl<char> *objectBuffer = nullptr;

    // Whether an `EmitObjectFile` job reaches the bump state and the
    // root-stack cursor by inline initial-exec TLS (HEAP_034). True for
    // objects a system linker links. False for JIT objects (the object
    // flavour, CGEN_103), which reach them by calls because RuntimeDyld
    // mis-links initial-exec TLS relocations, unless the engine links with
    // JITLink and has the host's thread-pointer offsets (CGEN_104 JitHostTls,
    // `ObjectLoweringOptions::jitInlineTls`).
    bool inlineTls = true;

    // For a partition worker lowering one lazy JIT unit: the renaming of
    // `LazyUnitNames`, done after optimisation and before emission. Null for
    // every other job.
    LazyUnitNames *lazyUnit = nullptr;

    // For a speculative lazy JIT unit (plans/eco-run-jit-06-speculative-lowering.md): a flag
    // checked by the single-object path before RS4GC, between the optimiser's passes, before
    // emission and after it. Once it is set the job stops at the next check and returns
    // `LoweringCancelled` with the object buffer cleared, so a cancelled job never yields an
    // object. While it is clear the job runs exactly the passes it would run without it. Null for
    // every other job (AOT passes null).
    const std::atomic<bool> *cancel = nullptr;

    // The requested number of emission partitions: 0 for automatic, 1 for
    // none, or an explicit count. A module with fewer defined functions than
    // 256 (or `ECO_SPLIT_MIN_FUNCS`) is never split. Otherwise an explicit
    // count is taken as given, but never above the number of defined
    // functions, and 0 gives four times the number of hardware threads capped
    // at one partition per 128 functions, with at least 2. See
    // `choosePartitionCountForCount`.
    unsigned splitCodegen = 1;

    // Whether the output may be split and optimized in parallel at all.
    bool splitEligible = false;

    // Whether the output is closed-world for capacity hoisting (CGEN_074):
    // no function with internal linkage has a caller outside the module. It
    // must equal the setting the MLIR plan was computed with; a mismatch
    // with a stamped plan is an error.
    bool capClosedWorld = false;

    // The parallel-optimization tier. Honoured only for `EmitObjectFile`
    // with `optLevel` above `None` and `splitEligible`; otherwise `None`
    // applies. Under `Dev` or `Cgu`, RS4GC also runs per partition, unless
    // an RS4GC dump was asked for.
    ParallelOpt parallelOpt = ParallelOpt::None;

    // Where to record the time of each backend sub-phase, or null for no
    // recording. Partition threads record into it concurrently, which
    // `LoweringStats::record` allows. Must outlive the call.
    LoweringStats *stats = nullptr;

    // The partition this call lowers, or null when the call lowers a whole
    // module. Read and written during the call; see `PartitionWorkerInfo`.
    PartitionWorkerInfo *partition = nullptr;

    // Experimental and off by default: run RS4GC after optimization instead
    // of before it. Honoured only for `EmitObjectFile` with `parallelOpt`
    // `None`. The optimizer then works on IR without statepoints, but it may
    // move a `ptrtoint` of a heap pointer, such as a tag extraction, across
    // a call that becomes a statepoint, leaving a value that is stale after
    // a collection (REP_LLVM_001(a)). Nothing checks for that.
    bool rs4gcAfterOpt = false;
};

/**
 * The object files an `EmitObjectFile` run of `runEcoBackend` wrote.
 *
 * `objectFiles` lists every object to link. `ownedTempFiles` is the subset
 * the backend created as temporary files, which the caller must delete; it
 * never includes `EcoBackendJob::objectFilePath`. Without a split,
 * `objectFiles` is `{ job.objectFilePath }`, even when that path is empty and
 * nothing was written, and `ownedTempFiles` is empty.
 */
struct EcoBackendResult {
    std::vector<std::string> objectFiles;
    std::vector<std::string> ownedTempFiles;
};

// Lowers `m` in place for a garbage-collected runtime, and then produces
// what `job.kind` asks for.
//
// `m` must already carry its target triple, which the GC-free checks read.
// Every kind first:
//   - checks the MLIR pipeline's GC-free and capacity-hoisting plan flags
//     for consistency;
//   - expands every marker, with capacity-check hoisting decided between
//     the other expansions and the allocation markers;
//   - inlines small `$cap` bodies, unless `job.optLevel` is `None`;
//   - deletes the body of any import copy that survives, and on a partition
//     worker exports what `job.partition` names;
//   - stamps or checks GC-free functions (CGEN_072), unless GC-free
//     stamping is switched off;
//   - runs RS4GC with `runRS4GCAndMaybeFramePointers`, unless it is
//     deferred or moved into partition threads, as `EcoBackendJob` says.
// The plan flags and capacity-hoisting attributes are removed from `m`.
//
// For `EmitObjectFile` it then writes objects, optimizing when `tm` is set
// and `job.optLevel` is not `None` (under a parallel tier, each partition is
// optimized in its own worker after the split). When
// `job.splitEligible` and the partition count from `job.splitCodegen` is
// above 1, `m` is split with `llvm::SplitModule` and each part is emitted on
// its own thread, part 0 to `job.objectFilePath` and the others to new
// temporary files; the files are reported through `result`. `result` may be
// null, and is not written for the other kinds.
//
// Returns an error for inconsistent plan flags or plan facts, a failed
// check of GC-free stamps against the MLIR plan, an import copy left before
// RS4GC, an unnamed global in a partition, a file that cannot be created, a
// failed optimization, or a failed emission. Temporary files it created are removed on a split
// failure. Several internal checks stop the process with
// `llvm::report_fatal_error` instead.
//
// The call may run on several threads at once for distinct modules.
llvm::Error runEcoBackend(llvm::Module &m, const EcoBackendJob &job,
                          EcoBackendResult *result = nullptr);

// Runs `internalizeAndDCE` keeping only `eco_main` and `__eco_init_globals`,
// the two symbols a program's entry code resolves by name.
//
// Only for executable output: shared-library and object-only output need
// other symbols to stay visible. Run it before `runEcoBackend`, so that
// RS4GC and the stack map cover only live functions. Modules stamped by MLIR
// reachability need `finishReachability` instead.
void internalizeAndDCEForExecutable(llvm::Module &m);

// Gives internal linkage to every global of `m` not named in `keep`, then
// deletes the globals nothing reachable uses (LLVM's GlobalDCE). Internal
// linkage also lets the optimizer treat the code as non-preemptible.
void internalizeAndDCE(llvm::Module &m, llvm::ArrayRef<std::string> keep);

// Returns whether `m` carries the `eco-reach` module flag, which says that
// unreachable code was already erased and the rest internalized in MLIR
// (CGEN_081).
bool hasReachabilityStamp(const llvm::Module &m);
// Finishes MLIR reachability on the LLVM side: removes the `eco-reach` flag
// and the unused constant expressions left on functions and globals, which
// would otherwise make a function look address-taken.
//
// Returns an error if `m` has no `eco-reach` flag. When `ECO_REACH_VALIDATE`
// is set to a value other than "0" and `partition` is false, it also runs
// `internalizeAndDCE(m, keep)` and returns an error if that removed or
// relinked anything. In a partition the check is skipped, because it would
// remove definitions only other partitions use.
llvm::Error finishReachability(llvm::Module &m,
                               llvm::ArrayRef<std::string> keep,
                               bool partition = false);

// Returns the number of partitions for a module with `numDefinedFns` defined
// functions, given the request `request` (0 automatic, 1 none, or a count).
// Returns 1 when `eligible` is false, the request is 1, or there are fewer
// functions than 256 (or than `ECO_SPLIT_MIN_FUNCS`, read once). Otherwise
// returns an explicit request as given but at most `numDefinedFns`, or for 0
// four times the number of hardware threads capped at `numDefinedFns / 128`
// but never below 2. EcoSplit runs at most one partition per hardware thread
// at a time.
unsigned choosePartitionCountForCount(unsigned numDefinedFns, unsigned request,
                                      bool eligible);
// Records, for the calling thread only, that it lowers partition `i`, or no
// partition when `i` is -1. Only `partitionDumpPath` reads it.
void setPartitionIndex(int i);
// Returns `path` with `.p<i>` appended when the calling thread lowers
// partition i, and `path` unchanged otherwise, so that partition threads
// never write the same diagnostic file.
std::string partitionDumpPath(llvm::StringRef path);
// Returns an error naming the first gc-leaf declaration in `reports` whose
// function some partition defines but no partition stamps. A declaration no
// partition defines is a runtime or kernel function and is trusted. Returns
// success at once unless GC-free stamping is on.
llvm::Error joinPartitionGcLeafReports(
    const std::vector<GcLeafPartitionReport> &reports);
// Compares, for each function `m` defines, `Function::hasAddressTaken` with
// the MLIR symbol graph's answer in `mlirTaken`, and returns an error if any
// differ. `eco_main` is looked up as `main` when it is absent; functions
// missing from `mlirTaken` were created in LLVM and are skipped. Prints the
// counts and up to 20 mismatches to stderr.
llvm::Error checkAddressTaken(const llvm::Module &m,
                              const llvm::StringMap<bool> &mlirTaken);

// Prints to `os` the exclusive time of each LLVM optimization pass and
// analysis that took at least 0.05 s, summed over every thread, longest
// first, with the total. Does nothing unless `ECO_OPT_PASS_TIMES` is set.
void printOptPassTimes(llvm::raw_ostream &os);

// Whether the call census is on in this process: `ECO_CALL_CENSUS` set to a
// non-empty value other than "0", read once. Every object lowered under it
// has an initialiser (its registration), so a tier-1 object is refused
// (CGEN_107) and eco-run's tiering is off (HEAP_106).
bool callCensusEnabled();

} // namespace eco

#endif // ECO_BACKEND_H
