//===- eco-boot.cpp - Eco native compiler driver --------------------------===//
//
// eco-boot is a stand-alone command-line compiler that turns an Elm program into
// a native one without needing a native `eco`. That makes it usable for building
// `eco` itself, whose compiler is an Elm program.
//
// The input is a `.elm` file, a `.mlir` file, or a `.o` file that only has to be
// linked. The output, chosen by `--emit` and the output path, is an executable, a
// shared library (an output path ending in `.so` or `.node`, on Linux only), an
// object file, LLVM IR text, or, for `.elm` input, the front end's MLIR. A run
// goes through these steps as far as the requested output needs:
//
//   1. For `.elm` input, the Elm front end, a Node.js script named by
//      `--frontend`, writes the program as MLIR in the Eco dialect.
//   2. The MLIR is loaded, and lowered to the LLVM dialect by the pipeline that
//      `eco::buildEcoToLLVMPipeline` builds.
//   3. The module is translated to LLVM IR and lowered to object code by
//      `eco::runEcoBackend`. When `eco::mlirSplitPartitionCount` gives more than
//      one partition, it is instead split while still in MLIR, and
//      `eco::lowerMlirSplit` translates and lowers the partitions in parallel.
//   4. The object files are linked with the runtime and kernel libraries by
//      `eco::linkExecutable`. For object output there is no such link, but the
//      objects of several partitions are joined into one by
//      `eco::relocatableLink`.
//
// A `.o` input goes straight to step 4, so an object built earlier can be linked
// again, against rebuilt runtime and kernel libraries, without being lowered
// again.
//
// Two ideas shape `main`. The first is that an executable, or an object built
// with `--internalize-keep`, is *closed-world*: nothing outside the output is
// expected to refer to it except through a few named root symbols. The command
// line alone settles this, so it is known before the MLIR pipeline runs. The
// pipeline can then erase what the roots cannot reach, and the backend is told
// the same answer. The second is that the MLIR state can take much memory, so
// it lives in a nested scope that ends once the module is translated to LLVM
// IR, before the backend runs. A module split in MLIR is lowered inside that
// scope, because its partitions are translated and lowered together.
//
// The phases are timed into an `eco::LoweringStats`, which is printed to stderr
// at the end of the run unless `--lowering-stats=false` is given. Most errors
// before the last step end the run without printing it.
//
// `eco::compileMlirFileToExecutable` (`EcoNativeDriver.h`) does steps 2 to 4 as a
// library, with its own copy of the sequence written here.
//
// Usage: eco-boot <input.elm|input.mlir|input.o> [options]
//
//===----------------------------------------------------------------------===//

#include <cassert>
#include <cstring>
#include <algorithm>
#include <thread>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#include "mlir/Dialect/Arith/IR/Arith.h"
#include "mlir/Dialect/ControlFlow/IR/ControlFlow.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"
#include "mlir/Dialect/Func/Extensions/AllExtensions.h"
#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/Dialect/LLVMIR/Transforms/InlinerInterfaceImpl.h"
#include "mlir/Dialect/SCF/IR/SCF.h"

#include "mlir/Conversion/ArithToLLVM/ArithToLLVM.h"
#include "mlir/Conversion/ControlFlowToLLVM/ControlFlowToLLVM.h"
#include "mlir/Conversion/FuncToLLVM/ConvertFuncToLLVM.h"
#include "mlir/Conversion/FuncToLLVM/ConvertFuncToLLVMPass.h"
#include "mlir/Conversion/LLVMCommon/ConversionTarget.h"
#include "mlir/Conversion/LLVMCommon/TypeConverter.h"
#include "mlir/Conversion/SCFToControlFlow/SCFToControlFlow.h"
#include "mlir/Conversion/ReconcileUnrealizedCasts/ReconcileUnrealizedCasts.h"

#include "mlir/ExecutionEngine/OptUtils.h"

#include "mlir/IR/AsmState.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/OwningOpRef.h"
#include "mlir/IR/Verifier.h"

#include "mlir/Parser/Parser.h"
#include "mlir/Pass/Pass.h"
#include "mlir/Pass/PassManager.h"

#include "mlir/Support/FileUtilities.h"

#include "mlir/Target/LLVMIR/Dialect/Builtin/BuiltinToLLVMIRTranslation.h"
#include "mlir/Target/LLVMIR/Dialect/LLVMIR/LLVMToLLVMIRTranslation.h"
#include "mlir/Target/LLVMIR/Export.h"

#include "mlir/Transforms/Passes.h"

#include "llvm/ADT/ScopeExit.h"
#include "llvm/IR/LegacyPassManager.h"
#include "llvm/IR/Module.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/InitLLVM.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Program.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/Support/SourceMgr.h"

#include "llvm/Support/TargetSelect.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Target/TargetMachine.h"
#include "llvm/Target/TargetOptions.h"
#include "llvm/TargetParser/Host.h"
#include "llvm/TargetParser/SubtargetFeature.h"

#include "dialect/EcoDialect.h"
#include "dialect/EcoOps.h"
#include "Passes.h"
#include "EcoBackend.h"
#include "EcoPipeline.h"
#include "EcoProgramModule.h"
#include "EcoSplit.h"
#include "LoweringStats.h"

#include "llvm/Analysis/TargetLibraryInfo.h"

// Does nothing. A call to it keeps the registration of the "eco-gc" GC strategy
// in the link when the file that holds it comes from a static library.
namespace eco { void linkEcoGCStrategy(); }
/// An object whose only purpose is that its constructor calls
/// `eco::linkEcoGCStrategy`, so that the "eco-gc" strategy is linked in.
static struct EcoGCStrategyLinker {
    /// Calls `eco::linkEcoGCStrategy`.
    EcoGCStrategyLinker() { eco::linkEcoGCStrategy(); }
} ecoGCStrategyLinker;

// Generated by CMake.
#include "eco/EcoBootConfig.h"
#include "Passes/EcoSymbolGraph.h"
#include <cstdio>
#if !defined(_WIN32)
#include <unistd.h>
#endif
#include "llvm/IR/PassTimingInfo.h"
#if defined(__GLIBC__)
#include <malloc.h>
#endif

using namespace mlir;

namespace cl = llvm::cl;

//===----------------------------------------------------------------------===//
// Command Line Options
//===----------------------------------------------------------------------===//

/// The `--type-descs` option, which `main` passes to `eco::applyTypeDescsFlag`.
/// `native` lowers each type descriptor to a global of its own. `table` puts them
/// all in one table with ids fixed at compile time, a fallback for diagnosis. When
/// it is empty, the environment variable `ECO_TYPE_DESCS` decides, and without
/// that the mode is `native`.
static cl::opt<std::string> typeDescsMode(
    "type-descs",
    cl::desc("Lowering of eco.type_desc: native (default) or table (compile-time ranks)"),
    cl::value_desc("native|table"),
    cl::init(""));

/// The input file, whose extension (`.elm`, `.mlir` or `.o`) says what it holds.
static cl::opt<std::string> inputFilename(
    cl::Positional,
    cl::desc("<input .elm, .mlir, or .o file>"),
    cl::Required);

/// The `-o` option. When it is empty, `getOutputPath` chooses the path.
static cl::opt<std::string> outputFilename(
    "o",
    cl::desc("Output path (default: a.out for exe, <input>.o for obj)"),
    cl::value_desc("filename"),
    cl::init(""));

namespace {
/// The kind of output `--emit` asks for. The output path can change what `EmitExe`
/// produces, as `emitAction` describes.
enum Action {
    EmitExe,
    EmitObj,
    EmitLLVM,
    EmitMLIR ///< The front end's output, so only for `.elm` input.
};
} // namespace

/// The `--emit` option. With `EmitExe` and `.elm` or `.mlir` input, an output
/// path ending in `.o` gives an object file. One ending in `.so` or `.node` asks
/// for a shared library, for `.o` input too, which `eco::linkExecutable` refuses
/// on macOS and Windows. The executable is in the host's format, not always ELF.
static cl::opt<enum Action> emitAction(
    "emit",
    cl::desc("Select the kind of output desired"),
    cl::values(
        clEnumValN(EmitExe, "exe", "Emit linked ELF executable (default)"),
        clEnumValN(EmitObj, "obj", "Emit object file only"),
        clEnumValN(EmitLLVM, "llvm", "Emit LLVM IR"),
        clEnumValN(EmitMLIR, "mlir", "Emit MLIR (frontend only)")),
    cl::init(EmitExe));

/// The `-O` option, the LLVM optimization level. A value above 3 is treated as 3.
static cl::opt<unsigned> optLevel(
    "O",
    cl::desc("Optimization level (0-3)"),
    cl::value_desc("level"),
    cl::init(2));

/// The `--frontend` option, required for `.elm` input. A relative path is resolved
/// in the Elm project directory, where `compileElmToMlir` runs the script.
static cl::opt<std::string> frontendRunner(
    "frontend",
    cl::desc("Path to Node.js runner script (eco-boot-2-runner.js)"),
    cl::value_desc("path"),
    cl::init(""));

/// The `--workdir` option, the Elm project directory to run the front end in. When
/// it is empty, `findElmProjectRoot` looks for one.
static cl::opt<std::string> workDir(
    "workdir",
    cl::desc("Working directory for frontend (auto-detected from elm.json if omitted)"),
    cl::value_desc("path"),
    cl::init(""));

/// The `--verbose` option: print to stderr the command lines of the front end and
/// of the link of an executable or shared library, a line naming the output once
/// that link succeeds, and a line naming or counting the objects written when the
/// module was not split in MLIR. On Windows a line also says where the linker's
/// own output is sent. The command that joins partitions into one object is not
/// printed.
static cl::opt<bool> verbose(
    "verbose",
    cl::desc("Print subcommands being executed"),
    cl::init(false));

/// The `--gc-sections` option, as `eco::EcoNativeOptions::gcSections` defines it.
static cl::opt<bool> gcSections(
    "gc-sections",
    cl::desc("Link with --gc-sections (+ .llvm_stackmaps KEEP) to strip dead "
             "sections. Binary-size only; opt-in until broadly validated"),
    cl::init(false));

/// The `--split-codegen` option, the requested number of partitions, as
/// `eco::EcoBackendJob::splitCodegen` defines it. A program with few functions is
/// not split whatever is asked for; see `eco::choosePartitionCountForCount`.
static cl::opt<unsigned> splitCodegen(
    "split-codegen",
    cl::desc("Parallel lowering: split the module into N partitions "
             "lowered concurrently (executable and object output). "
             "0 = auto (cores), 1 = off; an explicit N is used as given, "
             "up to one partition per function"),
    cl::init(0));

/// The `--parallel-opt` option, the tier that `eco::ParallelOpt` defines. With
/// `-O` above 0 it applies to executables and, where the platform can join
/// partitions into one object, to object output.
static cl::opt<eco::ParallelOpt> parallelOpt(
    "parallel-opt",
    cl::desc("Parallelize the LLVM optimization stage across partitions "
             "(executable output only)"),
    cl::values(
        clEnumValN(eco::ParallelOpt::None, "none",
                   "whole-module -O2 then codegen-only split"),
        clEnumValN(eco::ParallelOpt::Dev, "dev",
                   "cheap IPO prologue + no-inline per-partition pipeline "
                   "(fastest compile, lower-quality output)"),
        clEnumValN(eco::ParallelOpt::Cgu, "cgu",
                   "cheap IPO prologue + full -O2 per partition (parallel opt, "
                   "keeps intra-partition inlining; default)")),
    cl::init(eco::ParallelOpt::Cgu));


/// The `--rs4gc-after-opt` option, as `eco::EcoBackendJob::rs4gcAfterOpt` defines
/// it. The backend does not honour it under the default `--parallel-opt=cgu`, but
/// whatever the tier it keeps the module from being split in MLIR.
static cl::opt<bool> rs4gcAfterOpt(
    "rs4gc-after-opt",
    cl::desc("EXPERIMENTAL: run RewriteStatepointsForGC after the O2 pipeline "
             "instead of before (faster opt, but risks REP_LLVM_001(a)). "
             "Off by default; needs GC-stress validation before default use"),
    cl::init(false));

/// The `--dump-rs4gc-ir` option: a file to write the LLVM IR to as text just after
/// RS4GC, the pass that turns calls that may collect into statepoints. Empty for no
/// dump. A module split in MLIR gives one file per partition, named by
/// `eco::partitionDumpPath`.
static cl::opt<std::string> dumpRS4GCIR(
    "dump-rs4gc-ir",
    cl::desc("Dump LLVM IR to file after RS4GC pass (for GC diagnostics)"),
    cl::value_desc("filename"),
    cl::init(""));

/// The `--dump-pre-rs4gc-ir` option: the same as `dumpRS4GCIR`, but just before
/// RS4GC.
static cl::opt<std::string> dumpPreRS4GCIR(
    "dump-pre-rs4gc-ir",
    cl::desc("Dump LLVM IR to file before RS4GC pass (for GC diagnostics)"),
    cl::value_desc("filename"),
    cl::init(""));

/// The `--internalize-keep` option: the only symbols of an object that code
/// outside it refers to, separated by commas and named as in LLVM IR, so that the
/// program's `main` is `eco_main`. It makes object output closed-world, and other
/// output ignores it. Nothing checks that no other symbol is needed.
static cl::opt<std::string> internalizeKeep(
    "internalize-keep",
    cl::desc("Object output only: internalize every definition except this "
             "comma-separated symbol list, then GlobalDCE (what executable "
             "output does with eco_main,__eco_init_globals). For objects whose "
             "consumer references only these symbols, e.g. bootstrap Stage 9"),
    cl::value_desc("sym1,sym2,..."),
    cl::init(""));

/// The `--lowering-stats` option: whether to print the timings, on by default.
static cl::opt<bool> printStats(
    "lowering-stats",
    cl::desc("Print lowering-pipeline timing breakdown to stderr at exit"),
    cl::init(true));

//===----------------------------------------------------------------------===//
// Frontend Invocation
//===----------------------------------------------------------------------===//

/// Returns whether `path` ends in `.elm`.
static bool isElmFile(llvm::StringRef path) {
    return path.ends_with(".elm");
}

/// Returns whether `path` ends in `.mlir`.
static bool isMlirFile(llvm::StringRef path) {
    return path.ends_with(".mlir");
}

/// Returns whether `path` ends in `.o`.
static bool isObjectFile(llvm::StringRef path) {
    return path.ends_with(".o");
}

/// Returns the nearest directory that contains `elm.json`, searching upwards from
/// the directory part of `startPath`, or an empty string if there is none.
///
/// Only directories written in `startPath` are searched. The current directory is
/// therefore searched for `./src/Main.elm`, whose path names it as `.`, but not
/// for `src/Main.elm`, and for a bare file name nothing is searched.
static std::string findElmProjectRoot(const std::string &startPath) {
    llvm::SmallString<256> dir(startPath);
    llvm::sys::path::remove_filename(dir);

    while (!dir.empty()) {
        llvm::SmallString<256> candidate(dir);
        llvm::sys::path::append(candidate, "elm.json");
        if (llvm::sys::fs::exists(candidate))
            return std::string(dir);

        // Copied, because `parent_path` returns a view into `dir`.
        std::string parent(llvm::sys::path::parent_path(dir));
        if (parent == std::string(dir))
            break;
        dir = parent;
    }
    return "";
}

/// Runs the Elm front end to compile `elmFile` into MLIR written to `mlirOutput`,
/// and waits for it. Returns 0 on success, and 1 on failure with the reason on
/// stderr.
///
/// The command is `node <--frontend> make --output=<mlirOutput> <elmFile>`, with
/// `mlirOutput` and `elmFile` made absolute. It runs in the Elm project directory,
/// which is `--workdir` if given, or else the one that `findElmProjectRoot` finds.
/// The call fails if `--frontend` is unset, `node` is not on the path or there is
/// no project directory.
///
/// The working directory of this process is changed while the child runs. A failure
/// to change it back is not reported.
static int compileElmToMlir(const std::string &elmFile,
                             const std::string &mlirOutput) {
    if (frontendRunner.empty()) {
        llvm::errs() << "Error: --frontend=<path> is required for .elm input\n";
        return 1;
    }

    auto nodeOrErr = llvm::sys::findProgramByName("node");
    if (!nodeOrErr) {
        llvm::errs() << "Error: 'node' not found in PATH\n";
        return 1;
    }

    std::string projectDir = workDir;
    if (projectDir.empty())
        projectDir = findElmProjectRoot(elmFile);
    if (projectDir.empty()) {
        llvm::errs() << "Error: Could not find elm.json for '" << elmFile
                     << "'. Use --workdir=<dir> to specify the project root.\n";
        return 1;
    }

    // Done before the working directory changes below.
    llvm::SmallString<256> absElm(elmFile);
    llvm::sys::fs::make_absolute(absElm);
    llvm::SmallString<256> absOutput(mlirOutput);
    llvm::sys::fs::make_absolute(absOutput);

    std::string outputArg = "--output=" + std::string(absOutput);

    llvm::SmallVector<llvm::StringRef> args;
    args.push_back(*nodeOrErr);
    args.push_back(frontendRunner);
    args.push_back("make");
    args.push_back(outputArg);
    args.push_back(llvm::StringRef(absElm));

    if (verbose) {
        llvm::errs() << "[eco-boot] frontend (cwd=" << projectDir << "):";
        for (auto &a : args)
            llvm::errs() << " " << a;
        llvm::errs() << "\n";
    }

    llvm::SmallString<256> savedCwd;
    llvm::sys::fs::current_path(savedCwd);
    if (auto ec = llvm::sys::fs::set_current_path(projectDir)) {
        llvm::errs() << "Error: Could not change to directory '"
                     << projectDir << "': " << ec.message() << "\n";
        return 1;
    }

    std::string errMsg;
    int rc = llvm::sys::ExecuteAndWait(
        *nodeOrErr, args, /*env=*/std::nullopt,
        /*redirects=*/{}, /*secondsToWait=*/0, /*memoryLimit=*/0, &errMsg);

    llvm::sys::fs::set_current_path(savedCwd);

    if (rc != 0) {
        llvm::errs() << "Error: frontend compilation failed";
        if (!errMsg.empty())
            llvm::errs() << ": " << errMsg;
        llvm::errs() << "\n";
        return 1;
    }
    return 0;
}

//===----------------------------------------------------------------------===//
// MLIR Loading and Pipeline
//===----------------------------------------------------------------------===//

/// Loads the program in the main buffer of `sourceMgr`, in any form that
/// `eco::loadProgramModule` reads, and verifies it. Returns null after a message on
/// stderr if either fails. `context` must outlive the module.
static OwningOpRef<ModuleOp> loadMLIR(MLIRContext &context,
                                       llvm::SourceMgr &sourceMgr) {
    auto module = eco::loadProgramModule(sourceMgr, &context);
    if (!module)
        llvm::errs() << "Error: Failed to parse MLIR file\n";
    return module;
}

/// Lowers `module` in place from the Eco dialect to the LLVM dialect with the
/// pipeline that `eco::buildEcoToLLVMPipeline` builds from `pipeOpts`. Returns 0 on
/// success, and 1 on failure, which can leave the module partly lowered.
///
/// MLIR's pass-manager command-line options apply, and must have been registered.
/// Each pass is timed into `stats`. The verifier runs after each pass only in a
/// build that defines `ECO_LOWERING_VALIDATION`.
static int runPipeline(ModuleOp module, eco::LoweringStats &stats,
                       const eco::EcoPipelineOptions &pipeOpts) {
    PassManager pm(module->getName());

    if (failed(applyPassManagerCLOptions(pm)))
        return 1;

#ifndef ECO_LOWERING_VALIDATION
    // Each verification walks the whole module, and `loadMLIR` has already
    // verified the input. Validation builds keep it, to find a pass that
    // emits invalid IR.
    pm.enableVerifier(false);
#endif

    pm.addInstrumentation(stats.makePassInstrumentation());

    eco::buildEcoToLLVMPipeline(pm, pipeOpts);

    if (failed(pm.run(module)))
        return 1;

    return 0;
}

//===----------------------------------------------------------------------===//
// LLVM IR Translation
//===----------------------------------------------------------------------===//

/// Translates the LLVM-dialect `module` into an LLVM module in `llvmContext`, with
/// the function `main` renamed `eco_main`. Returns null after a message on stderr if
/// translation fails.
///
/// `llvmContext` must outlive the result, but `module` and its context need not.
/// The result is verified only in a build that defines `ECO_LOWERING_VALIDATION`.
static std::unique_ptr<llvm::Module> translateToLLVMIR(
    ModuleOp module, llvm::LLVMContext &llvmContext) {
    registerBuiltinDialectTranslation(*module->getContext());
    registerLLVMDialectTranslation(*module->getContext());

    // Verification is left out for the same reason as in `runPipeline`.
#ifdef ECO_LOWERING_VALIDATION
    constexpr bool kDisableLLVMVerify = false;
#else
    constexpr bool kDisableLLVMVerify = true;
#endif
    auto llvmModule = translateModuleToLLVMIR(
        module, llvmContext, "LLVMDialectModule", kDisableLLVMVerify);
    if (!llvmModule) {
        llvm::errs() << "Error: Failed to translate MLIR to LLVM IR\n";
        return nullptr;
    }

    if (auto *mainFn = llvmModule->getFunction("main")) {
        mainFn->setName("eco_main");
    }

    return llvmModule;
}

//===----------------------------------------------------------------------===//
// Output Kind and Linking
//===----------------------------------------------------------------------===//

#include "EcoNativeDriver.h"

/// Returns whether `outputPath` ends in `.so` or `.node`, which asks for a shared
/// library.
static bool outputIsSharedLib(const std::string &outputPath) {
    auto endsWith = [&](const char *suffix) {
        size_t n = std::strlen(suffix);
        return outputPath.size() >= n &&
               outputPath.compare(outputPath.size() - n, n, suffix) == 0;
    };
    return endsWith(".so") || endsWith(".node");
}

// The next three functions decide, from the command line alone, whether the
// output is closed-world and which MLIR symbols stay visible, so that the MLIR
// pipeline can be told before it runs. `main` works out the output kind again
// when it considers an MLIR split (`isExe`) and after translation (`emitObjOnly`,
// `isExecutable`), and the names to keep after translation too. All of these must
// agree.

/// Returns whether the output is a single object file: `--emit=obj`, or `output`
/// ending in `.o`. Meaningful only for `--emit=exe` and `--emit=obj`, which it does
/// not check.
static bool capOutputObjOnly(const std::string &output) {
    return emitAction == EmitObj ||
           (output.size() >= 2 &&
            output.compare(output.size() - 2, 2, ".o") == 0);
}
/// Returns whether the output is closed-world: an executable, or an object with a
/// non-empty `--internalize-keep`. Shared libraries, `--emit=llvm` and
/// `--emit=mlir` are not.
static bool capClosedWorld(const std::string &output) {
    if (emitAction != EmitExe && emitAction != EmitObj)
        return false;
    const bool objOnly = capOutputObjOnly(output);
    if (!objOnly)
        return !outputIsSharedLib(output);
    return !internalizeKeep.empty();
}
/// Returns the MLIR pipeline options for `output`. For closed-world output they ask
/// for reachability. Its roots are `main` and `__eco_init_globals` for an
/// executable, and the `--internalize-keep` names for an object, with `eco_main`
/// given as `main`, its name in MLIR. The memory passes are for an executable, or an object
/// that keeps no more than one: other kept functions have callers that the passes do not see. For other output they are the defaults.
static eco::EcoPipelineOptions capPipelineOptions(const std::string &output) {
    eco::EcoPipelineOptions o;
    o.capClosedWorld = capClosedWorld(output);
    if (!o.capClosedWorld)
        return o;
    o.reachability = true;
    if (!capOutputObjOnly(output)) {
        o.capRoots = {"main", "__eco_init_globals"};
    } else {
        llvm::SmallVector<llvm::StringRef> parts;
        llvm::StringRef(internalizeKeep).split(parts, ',', -1, false);
        for (llvm::StringRef k : parts) {
            k = k.trim();
            o.capRoots.push_back(k == "eco_main" ? "main" : k.str());
        }
    }
    if (llvm::is_contained(o.capRoots, "main") && llvm::all_of(o.capRoots, [](const std::string &root) {
            return root == "main" || root == "__eco_init_globals";
        }))
        o.memory = eco::MemoryPasses::forExecutable();
    return o;
}

/// Links `objectFile` into `outputPath` with `eco::linkExecutable`, as a shared
/// library when `outputIsSharedLib` says so, passing on `--verbose` and
/// `--gc-sections`. Returns 0 on success, and 1 on failure with the reason on stderr.
static int linkExecutable(const std::string &objectFile,
                          const std::string &outputPath) {
    eco::EcoNativeOptions opts;
    opts.verbose = verbose;
    opts.gcSections = gcSections;
    return eco::linkExecutable(objectFile, outputPath, opts,
                               outputIsSharedLib(outputPath));
}

/// Links `objectFiles` into `outputPath`, as the single-object overload does.
static int linkExecutable(const std::vector<std::string> &objectFiles,
                          const std::string &outputPath) {
    eco::EcoNativeOptions opts;
    opts.verbose = verbose;
    opts.gcSections = gcSections;
    return eco::linkExecutable(objectFiles, outputPath, opts,
                               outputIsSharedLib(outputPath));
}

//===----------------------------------------------------------------------===//
// Output Path Logic
//===----------------------------------------------------------------------===//

/// Returns the output path: `-o` if given and not empty. Otherwise it is `a.out` for
/// `--emit=exe`, the input path with its extension replaced by `.o` or `.ll` for
/// `--emit=obj` or `--emit=llvm`, and `-` for `--emit=mlir`.
///
/// `-` means stdout for `--emit=llvm`. For `--emit=mlir`, `main` gives the front
/// end the path `/dev/stdout` in its place. Eco's own front end writes MLIR only
/// to a name ending in `.mlir`, so with it `-o` is needed. This driver gives `-`
/// no special meaning for the other kinds.
static std::string getOutputPath() {
    if (!outputFilename.empty())
        return outputFilename;

    switch (emitAction) {
    case EmitExe:
        return "a.out";
    case EmitObj: {
        llvm::SmallString<256> path(inputFilename.getValue());
        llvm::sys::path::replace_extension(path, ".o");
        return std::string(path);
    }
    case EmitLLVM: {
        llvm::SmallString<256> path(inputFilename.getValue());
        llvm::sys::path::replace_extension(path, ".ll");
        return std::string(path);
    }
    case EmitMLIR:
        return "-";
    }
    return "a.out";
}

//===----------------------------------------------------------------------===//
// Main
//===----------------------------------------------------------------------===//

/// Flushes LLVM's output streams, and except on Windows the C streams, and ends
/// the process at once with exit status `rc`, without running destructors or
/// freeing memory.
///
/// On Windows it never returns. It calls `TerminateProcess`, which also skips the
/// notice that a normal exit gives each DLL. Elsewhere it calls `_exit`, unless
/// `-time-passes` or LLVM's statistics are on. Their reports are printed during a
/// normal exit, so it then does nothing and returns, and the caller must return
/// from `main`.
///
/// Every output must be written and every temporary file removed before the call.
static void ecoBootFinalExit(int rc) {
#if defined(_WIN32)
    llvm::outs().flush();
    llvm::errs().flush();
    ::TerminateProcess(::GetCurrentProcess(), static_cast<UINT>(rc));
    // If `TerminateProcess` returns, wait here for the process to end rather
    // than fall through to a normal exit.
    for (;;) { ::Sleep(1000); }
#else
    if (!llvm::TimePassesIsEnabled && !llvm::AreStatisticsEnabled()) {
        llvm::outs().flush();
        llvm::errs().flush();
        std::fflush(nullptr);
        ::_exit(rc);
    }
#endif
}

#ifdef ECO_BOOT_JEMALLOC
/// The options jemalloc reads when it initialises itself. Background threads
/// return unused dirty pages to the system gradually over about a second, except
/// those of very large blocks, which are returned at once. The muzzy state, in
/// which the system may reclaim a page but need not, is skipped. An option also
/// given in the environment variable `MALLOC_CONF` overrides the one here.
///
/// `eco_jemalloc_musl.cpp` sets the same options for the tools that use jemalloc
/// in the static musl build, and the two should be changed together.
extern "C" const char *malloc_conf =
    "background_thread:true,dirty_decay_ms:1000,muzzy_decay_ms:0";
#endif

/// Compiles the input named on the command line into the output that `--emit` and
/// the output path ask for, as the file comment describes. Returns the process exit
/// status: 0 on success, and nonzero on failure with the reason on stderr.
///
/// Once the backend has written objects for an executable, a shared library or an
/// object file, the run ends through `ecoBootFinalExit`, even if the link fails. The
/// temporary MLIR and object files are removed whenever this function gets as far as
/// returning or making that call. For object output, a failure can leave
/// `<output>.part0.o` behind.
///
/// `--emit=mlir` is refused for `.mlir` input, and `.o` input allows only
/// `--emit=exe`.
///
/// Two environment variables are read here. `ECO_DUMP_LOWERED_MLIR` names a file to
/// write the module to as text, as the MLIR pipeline left it and before any split, so
/// that the output of two pipelines can be compared; `-` means stdout.
/// `ECO_REACH_VALIDATE`, when neither empty nor starting with `0`, checks the MLIR
/// symbol graph's answer to which functions have their address taken against LLVM's.
/// That check is made here only for closed-world output that the reachability pass has
/// stamped and that was not split in MLIR.
int main(int argc, char **argv) {
#if defined(__GLIBC__) && !defined(ECO_BOOT_MIMALLOC) && !defined(ECO_BOOT_JEMALLOC)
    // Settings for glibc's malloc that make it ask the kernel for memory, and give
    // it back, less often, so that threads allocating at once contend less for the
    // kernel's lock on the process's memory map. The heap grows by 64 MiB more than
    // is needed, only blocks of 32 MiB or more get a mapping of their own, and free
    // memory at the top of the heap is returned only above 1 GiB.
    mallopt(M_TOP_PAD, 64 << 20);
    mallopt(M_MMAP_THRESHOLD, 32 << 20);
    mallopt(M_TRIM_THRESHOLD, 1 << 30);
#endif
    llvm::InitLLVM initLLVM(argc, argv);

    llvm::InitializeNativeTarget();
    llvm::InitializeNativeTargetAsmPrinter();
    llvm::InitializeNativeTargetAsmParser();

    registerAsmPrinterCLOptions();
    registerMLIRContextCLOptions();
    registerPassManagerCLOptions();

    std::vector<const char *> args = eco::withDefaultCodegenArgs(argc, argv);
    cl::ParseCommandLineOptions((int)args.size(), args.data(),
        "Eco native compiler\n\n"
        "Compiles Elm source files or MLIR to native x86-64 Linux executables.\n");
    if (!eco::applyTypeDescsFlag(typeDescsMode)) {
        llvm::errs() << "Error: --type-descs must be 'table' or 'native', not '" << typeDescsMode << "'\n";
        return 1;
    }

    std::string output = getOutputPath();

    eco::LoweringStats stats;

    if (isObjectFile(inputFilename)) {
        if (emitAction != EmitExe) {
            llvm::errs()
                << "Error: when input is an object file, --emit must be 'exe' "
                << "(default); the MLIR/LLVM pipeline does not run for .o "
                << "input.\n";
            return 1;
        }
        int rc;
        {
            eco::LoweringStats::Scope scope(stats, "Link (clang++ driver)");
            rc = linkExecutable(inputFilename, output);
        }
        if (printStats) {
            stats.print(llvm::errs());
        }
        return rc;
    }

    std::string mlirFile;
    std::string tempMlirFile;
    // Covers every return. The explicit removals below matter where the run ends
    // in `ecoBootFinalExit`, which runs no destructors. Removing a file that is
    // already gone is harmless.
    llvm::scope_exit removeTempMlir([&] {
        if (!tempMlirFile.empty())
            llvm::sys::fs::remove(tempMlirFile);
    });

    if (isMlirFile(inputFilename)) {
        // Without this, the input would fall through to the code that makes
        // objects, executables and shared libraries, with `-` as the output path
        // unless `-o` is given.
        if (emitAction == EmitMLIR) {
            llvm::errs() << "Error: --emit=mlir needs an .elm input; " << inputFilename
                         << " is already MLIR (ecoc --emit=mlir prints it as text)\n";
            return 1;
        }
        mlirFile = inputFilename;
    } else if (isElmFile(inputFilename)) {
        if (emitAction == EmitMLIR) {
            std::string mlirOutput = (output == "-") ? "/dev/stdout" : output;
            int rc;
            {
                eco::LoweringStats::Scope scope(stats, "frontend (Elm -> MLIR)");
                rc = compileElmToMlir(inputFilename, mlirOutput);
            }
            if (printStats) {
                stats.print(llvm::errs());
            }
            return rc;
        }

        llvm::SmallString<256> tempPath;
        if (auto ec = llvm::sys::fs::createTemporaryFile(
                "eco-boot", "mlir", tempPath)) {
            llvm::errs() << "Error: Could not create temp file: "
                         << ec.message() << "\n";
            return 1;
        }
        tempMlirFile = std::string(tempPath);
        mlirFile = tempMlirFile;

        {
            eco::LoweringStats::Scope scope(stats, "frontend (Elm -> MLIR)");
            if (compileElmToMlir(inputFilename, mlirFile) != 0) {
                llvm::sys::fs::remove(tempMlirFile);
                return 1;
            }
        }
    } else {
        llvm::errs()
            << "Error: Input file must be .elm, .mlir, or .o (re-link only)\n";
        return 1;
    }

    // The MLIRContext, the input buffer (owned by `sourceMgr`) and the module
    // live in the nested block opened here, which ends right after translation, so
    // that they are freed before `runEcoBackend` runs. What is needed later is
    // declared outside it. `llvmContext` comes before `llvmModule` so that the
    // module is destroyed before its context.
    llvm::LLVMContext llvmContext;
    llvm::StringMap<bool> reachTaken;
    std::unique_ptr<llvm::Module> llvmModule;
    {
    DialectRegistry registry;
    eco::registerRequiredDialects(registry);

    MLIRContext context(registry);
#if defined(_WIN32)
    // MLIR runs on one thread on Windows. As a consequence
    // `eco::mlirSplitPartitionCount` returns 1 and the module is never split in
    // MLIR there.
    context.disableMultithreading();
#endif
    eco::loadRequiredDialects(context);
    context.allowUnregisteredDialects();

    std::string errorMessage;
    auto inputFile = openInputFile(mlirFile, &errorMessage);
    if (!inputFile) {
        llvm::errs() << "Error: " << errorMessage << "\n";
        if (!tempMlirFile.empty())
            llvm::sys::fs::remove(tempMlirFile);
        return 1;
    }

    llvm::SourceMgr sourceMgr;
    sourceMgr.AddNewSourceBuffer(std::move(inputFile), llvm::SMLoc());

    OwningOpRef<ModuleOp> module;
    {
        eco::LoweringStats::Scope scope(stats, "MLIR parse + verify");
        module = loadMLIR(context, sourceMgr);
        if (!module) {
            if (!tempMlirFile.empty())
                llvm::sys::fs::remove(tempMlirFile);
            return 1;
        }

#ifdef ECO_LOWERING_VALIDATION
        // `loadMLIR` has already verified the module; validation builds check
        // again.
        if (failed(verify(*module))) {
            llvm::errs() << "Error: Module verification failed\n";
            if (!tempMlirFile.empty())
                llvm::sys::fs::remove(tempMlirFile);
            return 1;
        }
#endif
    }

    {
        eco::LoweringStats::Scope scope(stats, "MLIR lowering pipeline");
        if (runPipeline(*module, stats, capPipelineOptions(output)) != 0) {
            if (!tempMlirFile.empty())
                llvm::sys::fs::remove(tempMlirFile);
            return 1;
        }
    }
    if (const char *dump = ::getenv("ECO_DUMP_LOWERED_MLIR"); dump && *dump) {
        std::error_code ec;
        llvm::raw_fd_ostream out(dump, ec, llvm::sys::fs::OF_None);
        if (ec) {
            llvm::errs() << "Error: cannot write " << dump << ": "
                         << ec.message() << "\n";
            return 1;
        }
        module->print(out);
    }

    // When `eco::mlirSplitPartitionCount` gives more than one partition, the
    // module is split in MLIR and the run ends in this branch. The module's
    // contents must not be used after `lowerMlirSplit`.
    if (emitAction == EmitExe || emitAction == EmitObj) {
        const bool objOnly = capOutputObjOnly(output);
        const bool isExe = !objOnly && !outputIsSharedLib(output);
        eco::EcoBackendJob job;
        job.kind = eco::BackendKind::EmitObjectFile;
        job.optLevel = optLevel > 0
            ? static_cast<llvm::CodeGenOptLevel>(std::min(optLevel.getValue(), 3u))
            : llvm::CodeGenOptLevel::None;
        job.needsFramePointerAttr = true;
        job.preRS4GCDumpPath = dumpPreRS4GCIR;
        job.postRS4GCDumpPath = dumpRS4GCIR;
        job.rs4gcAfterOpt = rs4gcAfterOpt;
        job.splitCodegen = splitCodegen;
        job.splitEligible = isExe || (objOnly && eco::kCanRelocatableLink);
        job.capClosedWorld = capClosedWorld(output);
        job.parallelOpt = parallelOpt;
        job.stats = &stats;
        const unsigned parts = eco::mlirSplitPartitionCount(*module, job);
        if (parts > 1) {
            std::string objFile;
            std::string tempObjFile;
            if (objOnly) {
                objFile = output;
                job.objectFilePath = objFile + ".part0.o";
            } else {
                llvm::SmallString<256> tempPath;
                if (auto ec = llvm::sys::fs::createTemporaryFile(
                        "eco-boot", "o", tempPath)) {
                    llvm::errs() << "Error: Could not create temp file: "
                                 << ec.message() << "\n";
                    return 1;
                }
                tempObjFile = std::string(tempPath);
                objFile = tempObjFile;
                job.objectFilePath = objFile;
            }
            eco::EcoBackendResult backendResult;
            {
                eco::LoweringStats::Scope scope(
                    stats, "LLVM backend (EcoSplit: translate + lower per "
                           "partition)");
                if (auto err = eco::lowerMlirSplit(*module, job, parts,
                                                   &backendResult)) {
                    llvm::errs() << "Error: backend pipeline failed: "
                                 << llvm::toString(std::move(err)) << "\n";
                    if (!tempObjFile.empty())
                        llvm::sys::fs::remove(tempObjFile);
                    if (!tempMlirFile.empty())
                        llvm::sys::fs::remove(tempMlirFile);
                    return 1;
                }
            }
            if (!tempMlirFile.empty())
                llvm::sys::fs::remove(tempMlirFile);
            int rc = 0;
            if (objOnly) {
                eco::LoweringStats::Scope scope(stats,
                                                "Relocatable link (ld -r)");
                rc = eco::relocatableLink(backendResult.objectFiles, objFile);
                for (const std::string &f : backendResult.objectFiles)
                    llvm::sys::fs::remove(f);
            } else {
                eco::LoweringStats::Scope scope(stats, "Link (clang++ driver)");
                rc = linkExecutable(backendResult.objectFiles, output);
                if (!tempObjFile.empty())
                    llvm::sys::fs::remove(tempObjFile);
            }
            for (auto &f : backendResult.ownedTempFiles)
                llvm::sys::fs::remove(f);
            if (printStats)
                stats.print(llvm::errs());
            eco::printOptPassTimes(llvm::errs());
            ecoBootFinalExit(rc);
            return rc;
        }
    }

    {
        eco::LoweringStats::Scope scope(stats, "MLIR -> LLVM IR translation");
        // Taken now, while there is MLIR to ask. `eco::checkAddressTaken`
        // compares it with LLVM's answer below.
        if (const char *e = ::getenv("ECO_REACH_VALIDATE"); e && *e && *e != '0')
            reachTaken = eco::symgraph::addressTakenByName(*module);
        llvmModule = translateToLLVMIR(*module, llvmContext);
        if (!llvmModule) {
            if (!tempMlirFile.empty())
                llvm::sys::fs::remove(tempMlirFile);
            return 1;
        }
    }
    } // The MLIR state is destroyed here.

    // Creating the target machine also sets the module's data layout and its
    // triple, which `runEcoBackend` needs.
    std::unique_ptr<llvm::TargetMachine> tm;
    {
        eco::LoweringStats::Scope scope(stats, "TargetMachine init");
        tm = eco::createEcoTargetMachine(*llvmModule, optLevel.getValue());
        if (!tm)
            return 1;
    }

    if (!tempMlirFile.empty())
        llvm::sys::fs::remove(tempMlirFile);

    // LLVM IR output: the backend's common work, RS4GC included, then, at -O
    // above 0, LLVM's standard optimization pipeline. The module stays whole and
    // open-world, and `job.optLevel` is left at `None`, so that the backend does
    // not inline small `$cap` functions. This is therefore not quite the IR that
    // an executable is made from.
    if (emitAction == EmitLLVM) {
        {
            eco::LoweringStats::Scope scope(stats, "LLVM RS4GC pipeline");
            eco::EcoBackendJob job;
            job.kind = eco::BackendKind::DumpLLVMText;
            job.tm = tm.get();
            job.needsFramePointerAttr = true;
            job.preRS4GCDumpPath = dumpPreRS4GCIR;
            job.postRS4GCDumpPath = dumpRS4GCIR;
            if (auto err = eco::runEcoBackend(*llvmModule, job)) {
                llvm::errs() << "Error: RS4GC failed: " << llvm::toString(std::move(err)) << "\n";
                return 1;
            }
        }
        if (optLevel > 0) {
            eco::LoweringStats::Scope scope(stats, "LLVM optimization (-O>0)");
            // Clamped to 3, as for the other kinds of output.
            auto optPipeline = makeOptimizingTransformer(
                std::min(optLevel.getValue(), 3u), /*sizeLevel=*/0, /*targetMachine=*/tm.get());
            if (auto err = optPipeline(llvmModule.get())) {
                llvm::errs() << "Error: LLVM optimization failed: " << llvm::toString(std::move(err)) << "\n";
                return 1;
            }
        }
        {
            eco::LoweringStats::Scope scope(stats, "Emit LLVM IR");
            if (output == "-") {
                llvm::outs() << *llvmModule << "\n";
            } else {
                std::error_code ec;
                llvm::raw_fd_ostream out(output, ec, llvm::sys::fs::OF_None);
                if (ec) {
                    llvm::errs() << "Error: Could not open output file: "
                                 << ec.message() << "\n";
                    return 1;
                }
                out << *llvmModule << "\n";
            }
        }
        if (printStats) {
            stats.print(llvm::errs());
        }
        return 0;
    }

    // Object, executable and shared-library output, for a module that was not
    // split in MLIR.
    std::string objFile;
    std::string tempObjFile;
    // Covers every return, as `removeTempMlir` does.
    llvm::scope_exit removeTempObj([&] {
        if (!tempObjFile.empty())
            llvm::sys::fs::remove(tempObjFile);
    });
    // The same test as `capOutputObjOnly`.
    bool emitObjOnly =
        (emitAction == EmitObj) ||
        (output.size() >= 2 &&
         output.compare(output.size() - 2, 2, ".o") == 0);
    if (emitObjOnly) {
        objFile = output;
    } else {
        llvm::SmallString<256> tempPath;
        if (auto ec = llvm::sys::fs::createTemporaryFile(
                "eco-boot", "o", tempPath)) {
            llvm::errs() << "Error: Could not create temp file: "
                         << ec.message() << "\n";
            return 1;
        }
        tempObjFile = std::string(tempPath);
        objFile = tempObjFile;
    }

    const bool isExecutable = !emitObjOnly && !outputIsSharedLib(output);

    // Closed-world output keeps only its roots visible and drops what they
    // cannot reach, before the backend runs. If the reachability pass has already
    // done that in MLIR, the module carries its stamp and `finishReachability`
    // completes the work. Otherwise, as when `ECO_REACH_MLIR=0` turns the pass
    // off, it is done here. Shared libraries and other object output keep every
    // symbol.
    if ((isExecutable || (emitObjOnly && !internalizeKeep.empty())) &&
        eco::hasReachabilityStamp(*llvmModule)) {
        eco::LoweringStats::Scope scope(stats, "Reachability finish (serial)");
        std::vector<std::string> keep = {"eco_main", "__eco_init_globals"};
        if (!isExecutable) {
            keep.clear();
            llvm::SmallVector<llvm::StringRef> parts;
            llvm::StringRef(internalizeKeep).split(parts, ',', -1, false);
            for (llvm::StringRef k : parts)
                keep.push_back(k.trim().str());
        }
        if (auto err = eco::finishReachability(*llvmModule, keep)) {
            llvm::errs() << "Error: " << llvm::toString(std::move(err)) << "\n";
            return 1;
        }
        if (!reachTaken.empty())
            if (auto err = eco::checkAddressTaken(*llvmModule, reachTaken)) {
                llvm::errs() << "Error: " << llvm::toString(std::move(err))
                             << "\n";
                return 1;
            }
    } else if (isExecutable) {
        eco::LoweringStats::Scope scope(stats, "Internalize + GlobalDCE");
        eco::internalizeAndDCEForExecutable(*llvmModule);
    } else if (emitObjOnly && !internalizeKeep.empty()) {
        eco::LoweringStats::Scope scope(stats, "Internalize + GlobalDCE");
        llvm::SmallVector<llvm::StringRef> parts;
        llvm::StringRef(internalizeKeep).split(parts, ',', -1, false);
        std::vector<std::string> keep;
        for (llvm::StringRef k : parts)
            keep.push_back(k.trim().str());
        eco::internalizeAndDCE(*llvmModule, keep);
    }

    // Object output is written under a separate name. A single object is then
    // renamed, and several are joined by a relocatable link below.
    std::string objPartsBase;
    if (emitObjOnly) {
        objPartsBase = objFile + ".part0.o";
    }

    // `runEcoBackend` may still split the module, as LLVM IR. `backendResult`
    // lists the objects it wrote.
    eco::EcoBackendResult backendResult;
    {
        eco::LoweringStats::Scope scope(stats,
            "LLVM backend (RS4GC + opt + object emission)");
        eco::EcoBackendJob job;
        job.kind = eco::BackendKind::EmitObjectFile;
        job.tm = tm.get();
        job.optLevel = optLevel > 0
            ? static_cast<llvm::CodeGenOptLevel>(std::min(optLevel.getValue(), 3u))
            : llvm::CodeGenOptLevel::None;
        job.needsFramePointerAttr = true;
        job.preRS4GCDumpPath = dumpPreRS4GCIR;
        job.postRS4GCDumpPath = dumpRS4GCIR;
        job.rs4gcAfterOpt = rs4gcAfterOpt;
        job.splitCodegen = splitCodegen;
        job.splitEligible = isExecutable || (emitObjOnly && eco::kCanRelocatableLink);
        job.capClosedWorld = capClosedWorld(output);
        job.parallelOpt = parallelOpt;
        job.stats = &stats;
        job.objectFilePath = emitObjOnly ? objPartsBase : objFile;
        if (auto err = eco::runEcoBackend(*llvmModule, job, &backendResult)) {
            llvm::errs() << "Error: backend pipeline failed: " << llvm::toString(std::move(err)) << "\n";
            if (!tempObjFile.empty())
                llvm::sys::fs::remove(tempObjFile);
            for (auto &f : backendResult.ownedTempFiles)
                llvm::sys::fs::remove(f);
            return 1;
        }
    }

    if (verbose)
        llvm::errs() << "[eco-boot] emitted object file(s): "
                     << (backendResult.objectFiles.size() > 1
                             ? std::to_string(backendResult.objectFiles.size()) +
                                   " partitions"
                             : objFile)
                     << "\n";

    if (emitObjOnly) {
        int rc = 0;
        if (backendResult.objectFiles.size() == 1) {
            if (auto ec = llvm::sys::fs::rename(backendResult.objectFiles[0],
                                                objFile)) {
                llvm::errs() << "Error: could not move object to '" << objFile
                             << "': " << ec.message() << "\n";
                rc = 1;
            }
        } else {
            eco::LoweringStats::Scope scope(stats, "Relocatable link (ld -r)");
            rc = eco::relocatableLink(backendResult.objectFiles, objFile);
            for (const std::string &f : backendResult.objectFiles)
                llvm::sys::fs::remove(f);
        }
        for (auto &f : backendResult.ownedTempFiles)
            llvm::sys::fs::remove(f);
        if (printStats) {
            stats.print(llvm::errs());
        }
        ecoBootFinalExit(rc);
        return rc;
    }

    int rc;
    {
        eco::LoweringStats::Scope scope(stats, "Link (clang++ driver)");
        rc = linkExecutable(backendResult.objectFiles, output);
    }

    if (!tempObjFile.empty())
        llvm::sys::fs::remove(tempObjFile);
    for (auto &f : backendResult.ownedTempFiles)
        llvm::sys::fs::remove(f);

    if (printStats) {
        stats.print(llvm::errs());
    }
    eco::printOptPassTimes(llvm::errs());

    ecoBootFinalExit(rc);
    return rc;
}
