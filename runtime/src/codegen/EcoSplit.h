//===- EcoSplit.h - Partition in MLIR, translate and lower in parallel ----===//
//
// Translating a large program's final LLVM-dialect MLIR module into one
// `llvm::Module` is serial, so this component splits the module while it is
// still MLIR and translates and lowers the pieces in parallel (CGEN_083).
//
// A *partition* is a self-contained module made from part of the source
// module. Every defined symbol has exactly one *owner*, the partition that
// holds its definition. By default the partitions are the module's *units*
// (`EcoUnitPlan.h`): source-module-aligned, from the stable-identity
// metadata, with oversized units split by owner and a *link unit* holding
// entry points, shared helpers and the module's non-symbol top-level
// operations, which it also declares the targets of. The unit set is
// independent of the worker count and of the object cache, and each unit is
// cached on its own (`EcoArtifactCache.h`). With the job's
// `options.splitLpt`, functions are instead assigned to a fixed number of
// partitions by longest-processing-time scheduling on their MLIR operation
// counts (largest first, each to the partition with the least work so far,
// ties broken by name); a global goes with the first function, or global
// already placed, in module order that references it; anything else defined
// goes to partition 0, which then plays the link unit's part. Within a
// partition, every symbol it does not own but names, other than an import
// copy (below), becomes a *declaration*: a function or global with external
// linkage, default visibility and no body or initializer, but otherwise with
// all of the definition's attributes. An *import copy*, as `EcoBackend.h`
// defines it, is an `available_externally` clone of a `$cap` function owned elsewhere, made
// so the backend's `$cap` inline prepass can inline it. Import copies are
// made only at an optimization level above `None` and when
// `ECO_CAP_INLINE_MAX_INSTS` is not 0 (default 64), and they cover every
// `$cap` reachable from the partition's own definitions through direct calls,
// because inlining is recursive.
//
// A *leaf import copy* (plan 08, option P) is an `available_externally` clone
// of a function owned elsewhere that is stamped `gc-leaf-function`, is not a
// `$cap`, and has at most K MLIR operations, where K is the job's
// `options.splitImportLeafMaxOps` (default 128; 0 turns them off). They are
// made only under parallel-opt `cgu`, for every such function reachable
// through direct calls from the partition's own definitions or copies. Unlike
// `$cap` copies they survive the prepass and RS4GC, which gives them no
// statepoint, so the -O2 inliner can inline them; the rest are discarded and
// never emitted. Under `cgu` the backend also keeps a `$cap` import copy
// stamped `gc-leaf-function` the same way, unless the job's
// `options.splitKeepLeafCapCopies` is false.
//
// A *solo callee* is a GC-free function other than `main` with exactly one
// direct call site in the module, no address taken and no reference from a
// non-symbol operation. In the whole module LLVM would inline it at almost
// any size, as the last use of a local function; in a partition it is often
// exported, which loses that bonus. So under `cgu` every definition of a solo
// callee, owned or copied, carries `function-inline-threshold`, 15225 by
// default (LLVM's 225 plus its 15,000 bonus), from the job's
// `options.splitSoloInlineThreshold`; 0 turns the stamp off.
//
// The backend's capacity-check hoisting reads the `eco-cap-*` function
// attributes of callees, and a declaration or import copy missing one of its
// owner's, such as `eco-cap-covered`, could corrupt the heap. So the split
// fails if any of them differs from the owner's (the fact check; the
// environment variable `ECO_SPLIT_FAULT_DROP_COVERED` removes
// `eco-cap-covered` from the copies and declarations of the symbol it names,
// or of all with `*`, so that tests can see the check fire).
//
// Each partition is then translated on its own thread into its own
// `llvm::LLVMContext` and lowered by `runEcoBackend` as a partition worker,
// with its own target machine. When this path is not taken, `runEcoBackend`
// lowers the whole module and may split it later with `llvm::SplitModule`.
//
//===----------------------------------------------------------------------===//
#ifndef ECO_SPLIT_H
#define ECO_SPLIT_H

#include "EcoBackend.h"

#include "mlir/IR/BuiltinOps.h"
#include "llvm/Support/Error.h"

namespace eco {

// Returns how many worker threads `lowerMlirSplit` should use for `module`
// and `job`, where 1 means that the module should not be split in MLIR at
// all. Under the default unit policy this is only the worker count: the
// number of partitions is the number of units. Under `options.splitLpt` it is
// also the number of partitions.
//
// The result is 1 when the environment variable `ECO_MLIR_SPLIT` is `0`, when
// `job` is not an `EmitObjectFile` job at an optimization level above `None`
// with `parallelOpt` `Cgu` or `Dev` and without `rs4gcAfterOpt`, or when the
// module's MLIRContext has multithreading disabled. Otherwise it is what
// `choosePartitionCountForCount` gives for the module's defined functions,
// `job.splitCodegen`, `job.splitEligible` and `job.options.splitMinFunctions`.
unsigned mlirSplitPartitionCount(mlir::ModuleOp module,
                                 const EcoBackendJob &job);

// Splits `module` into partitions (its units, or with `options.splitLpt`
// `workers` LPT partitions) and lowers each to an object file, as
// `runEcoBackend` would lower the whole module for `base`, on a pool of
// `workers` threads, largest partition first. Which thread lowers a
// partition never changes its bytes. A function named `main` is renamed
// `eco_main` in the objects; the caller must not rename it beforehand.
//
// `workers` must be at least 1, normally the count from
// `mlirSplitPartitionCount`. With the object cache off, partition 0 is
// written to `base.objectFilePath` and the others to new temporary files;
// with it on, every partition is either a verified private link to its
// cached object or a scratch file in the store, published once lowered. On
// success, if `result` is not null, its `objectFiles` lists one object per
// partition, in unit-id order, and its `ownedTempFiles` those the caller
// must delete after linking.
//
// Once the partitions are built, the operations in `module`'s body are erased
// on another thread, which is joined before the call returns. The caller must
// not use the module's contents after the call, even on failure; only when
// building the partitions fails is the module left as it was. Its
// MLIRContext is shared by the partitions and must outlive the call.
//
// Returns an error if a definition's identity metadata is incomplete, of an
// unknown version, or names another symbol, if a declaration or import copy
// does not carry its owner's `eco-cap-*` attributes, if a temporary file
// cannot be created, if translating, finishing reachability, creating the
// target machine or `runEcoBackend` fails for a partition (the error of the
// lowest-numbered failing partition is returned), if a partition kept an
// import copy whose owner's prepass deleted the body, which would leave an
// undefined reference at link time, or if `joinPartitionGcLeafReports`
// fails. The last two checks run over every partition, reused or lowered.
// On any error after the partitions are built, the temporary files are
// removed; `base.objectFilePath` is not.
llvm::Error lowerMlirSplit(mlir::ModuleOp module, const EcoBackendJob &base,
                           unsigned workers, EcoBackendResult *result);

// The backend object cache. Objects, their side reports and whole-input
// manifests live in the verified store `EcoArtifactCache.h` describes, under
// `objCacheDir()`. Every hit is checksum-verified and leased into a private
// path; a corrupt, torn or old-format entry is a miss and is removed; and
// nothing a cache operation does can fail a build that would succeed
// without it.

// Returns whether the backend object and manifest cache is active for a job
// with `options`: not when `options.cache.enabled` is false or the legacy
// off switch `ECO_OBJ_CACHE` is `0`, nor when a diagnostic or census switch
// needs the backend passes to run.
bool objCacheActive(const EcoBackendOptions &options = {});

// Returns the store root for `options`: `options.cache.directory`, else
// `ECO_OBJ_CACHE_DIR`, else `~/.cache/eco/obj`, else a directory under the
// system temporary directory. Least-recently-used eviction keeps it under
// `options.cache.maxBytes` (as first opened in this process). Neither the
// location nor the budget is part of any key.
std::string objCacheDir(const EcoBackendOptions &options = {});

// Returns a stable producer fingerprint covering the running compiler binary's
// path/size/mtime, full target triple, target CPU/features, macOS floor, and
// all codegen-affecting ECO_* environment switches.
const std::string &backendProducerFingerprint();

// Computes a whole-input manifest hash from raw MLIR input bytes plus backend
// lowering parameters, the semantic (split) fields of `options`, the store
// layout and the producer fingerprint.
std::string computeBackendManifestHash(llvm::StringRef inputBytes,
                                       bool objOnly, unsigned optLevel,
                                       unsigned splitCodegen,
                                       unsigned parallelOpt,
                                       bool capClosedWorld,
                                       const EcoBackendOptions &options = {});

// Probes the whole-input backend manifest cache. On a hit, fills
// `objectFiles` with this process's verified private links to the cached
// objects, in link order, and returns true, letting the caller skip
// MLIRContext creation, parsing, all MLIR passes and EcoSplit. A split
// manifest's objects must also pass B4 and the gc-leaf join again, from
// their stored side reports. The caller may remove the paths after linking;
// any it leaves go when the process exits. If the link of a hit fails, the
// caller should call `purgeBackendManifest` and rebuild once without it.
bool lookupBackendManifest(llvm::StringRef manifestHash,
                           std::vector<std::string> &objectFiles,
                           const EcoBackendOptions &options = {});

// Publishes a whole-input manifest mapping `manifestHash` to the ordered
// objects `objectFiles`, which are either all paths `lowerMlirSplit` returned
// (already in the store) or all whole-module objects, which are stored first
// under the hash of their content. Failures leave the cache without the
// manifest and are otherwise ignored.
void storeBackendManifest(llvm::StringRef manifestHash,
                          const std::vector<std::string> &objectFiles,
                          const EcoBackendOptions &options = {});

// Removes the manifest for `manifestHash`, if any.
void purgeBackendManifest(llvm::StringRef manifestHash,
                          const EcoBackendOptions &options = {});

} // namespace eco

#endif // ECO_SPLIT_H
