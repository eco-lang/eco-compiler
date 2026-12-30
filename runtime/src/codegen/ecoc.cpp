//===- ecoc.cpp - Eco dialect compiler driver -----------------------------===//
//
// The lowering of a program from the Eco dialect to LLVM IR is long, and a developer or a test often needs to see the
// program partway through it, or to run a small piece of MLIR without the rest of the compiler. This command-line tool
// does both. Tests compare its output with expected text.
//
// Usage: ecoc <input> [-emit=<action>] [options]
//
// The input is one program, either a single MLIR module or a bundle of fragments, the two forms that
// `eco::loadProgramModule` reads. `-emit` says how far to lower it and what to do with the result:
//
//   mlir       Print the verified input, with no passes run.
//   mlir-eco   Print the module after `eco::buildEcoToEcoPipeline`.
//   mlir-opt   Print the module after `eco::buildEcoToOptPipeline`.
//   mlir-llvm  Print the module after `eco::buildEcoToLLVMPipeline`. This is the default.
//   llvm       Print the LLVM IR translated from that, after `eco::runEcoBackend` has inserted the statepoints
//              through which the collector finds roots (LLVM's RewriteStatepointsForGC pass, RS4GC for short).
//   jit        Load the program into the lazy JIT, which lowers a function at the latest when it is first called, and
//              run its `main`.
//   unit-plan  Print the units, the groups of functions that the lazy JIT would lower together.
//
// The first four print to standard error, because they use MLIR's `dump`. The others print to standard output. Errors
// go to standard error. The line for a function that cannot be lowered or linked while the program runs begins with
// `eco-run: `, as in the tool of that name.
//
// The three pipelines are nested, each a prefix of the next, so stopping early shows the module as a full lowering with
// the same options has it at that point. MLIR's verifier runs after each pass here. The JIT action uses the loader's
// own pipeline run, which does not verify between passes in an ordinary build.
//
// The result differs in these ways, among others, from what an ahead-of-time build makes of the same module for an
// executable:
//
//   - `mlir-eco`, `mlir-opt`, `mlir-llvm` and `llvm` lower open world, that is, as if code outside the module could use
//     its symbols. With `-exe-reachability`, the last two erase unreachable code as for an executable. `jit` and
//     `unit-plan` are closed world: only `main` and `__eco_init_globals` can be used from outside.
//   - `llvm` targets the CPU of the host, not the fixed one of `eco::createEcoTargetMachine`, and the program's entry
//     point is still called `main`. The JIT does use `eco::createEcoTargetMachine`.
//   - Boxed Int, Float and Char values are allowed, because hand-written tests make them. In a build with
//     `ECO_FORBID_PRIMITIVE_BOXES` at 1, a compiled program aborts on one, and so does this tool if it is given
//     `-forbid-primitive-boxes`.
//
// To run `main`, this executable contains the runtime and the kernels. It is also a test host for the JIT's tiering,
// the lowering of busy units again at a higher level: with `ECO_RUN_TIER_TESTING` defined,
// `eco::jit::applyTierTestEnvironment` sets its load options from the test variables.
//
//===----------------------------------------------------------------------===//

#include <cassert>

#include "../allocator/BoxPolicy.hpp"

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

#include "mlir/ExecutionEngine/ExecutionEngine.h"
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

#include "llvm/ExecutionEngine/Orc/JITTargetMachineBuilder.h"
#include "llvm/IR/Module.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/InitLLVM.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/TargetSelect.h"
#include "llvm/Support/raw_ostream.h"

#include "dialect/EcoDialect.h"
#include "dialect/EcoOps.h"
#include "Passes.h"
#include "EcoBackend.h"
#include "EcoPipeline.h"
#include "EcoProgramModule.h"
#include "llvm/Support/Format.h"
#include <chrono>
#include "RuntimeSymbols.h"
#include "EcoJIT.h"
#include "EcoProgramLoader.h"
#ifdef ECO_RUN_TIER_TESTING
#include "EcoTierTesting.h"
#endif
#include "../allocator/RuntimeExports.h"
#include "EcoSplit.h"
#include "EcoUnitPlan.h"

#include "llvm/Analysis/TargetLibraryInfo.h"

/// Does nothing. Calling it makes the linker keep the object file that registers the "eco-gc" garbage collection
/// strategy with LLVM, when that file comes from a static library.
namespace eco { void linkEcoGCStrategy(); }
/// An object whose constructor calls `eco::linkEcoGCStrategy`, so that this program contains the "eco-gc" strategy.
static struct EcoGCStrategyLinker {
    /// Calls `eco::linkEcoGCStrategy`.
    EcoGCStrategyLinker() { eco::linkEcoGCStrategy(); }
} ecoGCStrategyLinker;
#include "../allocator/StackMap.hpp"

#include "../allocator/Allocator.hpp"
#include "../platform/ProgramStart.hpp"
#include "KernelExports.h"

/// Registers the scanners of the garbage collector roots that the Eco kernel holds, and calls the `Order` hook below if
/// it is linked. Defined in eco-kernel. The calling thread must have an Elm heap.
extern "C" void Eco_Kernel_register_all_gc_roots();
// elm-kernel's hook for any roots of its `Order` values. They need none, so elm-kernel's definition does nothing.
//
// Off Windows the declaration is weak, so the address is null if nothing linked defines the hook. On Windows it is an
// ordinary declaration, which needs a definition.
#if defined(_WIN32)
extern "C" void Eco_Kernel_Order_register_gc_roots();
#else
extern "C" __attribute__((weak)) void Eco_Kernel_Order_register_gc_roots();
#endif

/// Registers the kernels' garbage collector roots for the calling thread's heap, as
/// `eco::ProgramHooks::registerKernelGcRoots` requires.
///
/// It calls the `Order` hook a second time, after `Eco_Kernel_register_all_gc_roots` has done so. That is harmless,
/// because the hook does nothing.
static void registerKernelRootsForEcoc() {
    Eco_Kernel_register_all_gc_roots();
    // Null when the weak declaration has no definition. On Windows the test always passes.
    if (Eco_Kernel_Order_register_gc_roots)
        Eco_Kernel_Order_register_gc_roots();
}

using namespace mlir;

namespace cl = llvm::cl;

//===----------------------------------------------------------------------===//
// Command Line Options
//===----------------------------------------------------------------------===//

/// The `-type-descs` option: how type descriptors (`eco.type_desc`) are lowered, `native` or `table`.
///
/// `native` makes each descriptor a global of its own. `table` turns them all into one type table with ids fixed at
/// compile time, and is a fallback for diagnosis. `main` hands the value to `eco::applyTypeDescsFlag`, so it applies to
/// every action that runs passes. Empty means not given, and then the environment variable `ECO_TYPE_DESCS` decides.
static cl::opt<std::string> typeDescsMode(
    "type-descs",
    cl::desc("Lowering of eco.type_desc: native (default) or table (compile-time ranks)"),
    cl::value_desc("native|table"),
    cl::init(""));

/// The input file, which holds one MLIR module, as text or bytecode, or a bundle.
static cl::opt<std::string> inputFilename(
    cl::Positional,
    cl::desc("<input .mlir file>"),
    cl::Required);

/// The `-o` option. It is accepted and has no effect: output goes to standard output or standard error, as the file
/// comment says.
static cl::opt<std::string> outputFilename(
    "o",
    cl::desc("Output filename (default: stdout)"),
    cl::value_desc("filename"),
    cl::init("-"));

namespace {
/// What `-emit` asks for: where the lowering stops and what is done with the result. The file comment says what each
/// action produces.
enum Action {
    None, ///< Not a value that `-emit` accepts.
    DumpMLIR,
    DumpMLIREco,
    DumpMLIROpt,
    DumpMLIRLLVM,
    DumpLLVMIR,
    RunJIT,
    DumpUnitPlan
};
} // namespace

/// The `-emit` option: the action to carry out.
static cl::opt<enum Action> emitAction(
    "emit",
    cl::desc("Select the kind of output desired"),
    cl::values(
        clEnumValN(DumpMLIR, "mlir", "Dump input MLIR (no lowering)"),
        clEnumValN(DumpMLIREco, "mlir-eco", "Dump MLIR after eco-to-eco passes"),
        clEnumValN(DumpMLIROpt, "mlir-opt",
                   "Dump MLIR after the M4 slot (fold-project + CSE), before GC prep"),
        clEnumValN(DumpMLIRLLVM, "mlir-llvm", "Dump MLIR after LLVM lowering"),
        clEnumValN(DumpLLVMIR, "llvm", "Dump LLVM IR"),
        clEnumValN(RunJIT, "jit", "JIT compile and run"),
        clEnumValN(DumpUnitPlan, "unit-plan",
                   "Print the lazy JIT's unit plan (closed world)")),
    cl::init(DumpMLIRLLVM));

/// The `-opt` option: whether to optimize the code that `-emit=llvm` prints or `-emit=jit` runs. The other actions
/// ignore it.
///
/// For `llvm` the backend job then runs at `llvm::CodeGenOptLevel::Aggressive`, which makes it inline small `$cap`
/// functions before RS4GC, and LLVM's O3 pipeline runs before the module is printed. For `jit` the level is 2 instead
/// of 0, unless `ECO_RUNNER_FLAGS` gives another.
static cl::opt<bool> enableOpt(
    "opt",
    cl::desc("Enable LLVM optimizations"),
    cl::init(false));

/// The `-exe-reachability` option: whether to run the pass of `eco::createEcoReachabilityPass` with the roots `main`
/// and `__eco_init_globals`, as for an executable. The pass erases unreachable symbols and makes most of the other
/// definitions internal, but leaves a module with neither root as it is.
///
/// The option affects `-emit=mlir-llvm` and `-emit=llvm` only. `jit` and `unit-plan` run the pass whether or not it is
/// given, and the shorter pipelines do not contain the pass. If the environment variable `ECO_REACH_MLIR` is `0`, no
/// action runs it. Of a closed-world lowering the option turns on only this part: `EcoPipelineOptions::capClosedWorld`
/// stays false, which it must, because it has to agree with the backend job that `dumpLLVMIR` makes.
static cl::opt<bool> exeReachability(
    "exe-reachability",
    cl::desc("Erase what main/__eco_init_globals cannot reach and "
             "internalize the rest, as for an executable"),
    cl::init(false));

/// The `-forbid-primitive-boxes` option: whether to abort when the program run by `-emit=jit` boxes an Int, Float or
/// Char, as a compiled program does.
///
/// Without it such boxes are permitted, because hand-written MLIR makes them on purpose. A test can use it to check
/// that the abort happens. It has no effect in a build with `ECO_FORBID_PRIMITIVE_BOXES` at 0.
static cl::opt<bool> forbidPrimitiveBoxes(
    "forbid-primitive-boxes",
    cl::desc("Abort on a boxed Int, Float or Char, as a program does (needs ECO_FORBID_PRIMITIVE_BOXES)"),
    cl::init(false));

/// The `-verify-diagnostics` option. It is accepted and has no effect.
static cl::opt<bool> verifyDiagnostics(
    "verify-diagnostics",
    cl::desc("Check that emitted diagnostics match expected"),
    cl::init(false));

/// The `-dump-rs4gc-ir` option: the file to which `-emit=llvm` also writes the module as text right after RS4GC, and so
/// before the O3 pipeline that `-opt` adds. Empty for none. The other actions ignore it.
static cl::opt<std::string> dumpRS4GCIR(
    "dump-rs4gc-ir",
    cl::desc("Dump LLVM IR to file after RS4GC pass (for GC diagnostics)"),
    cl::value_desc("filename"),
    cl::init(""));

//===----------------------------------------------------------------------===//
// MLIR Loading
//===----------------------------------------------------------------------===//

/// The `-no-verify-parse` option: whether to load the input without running the verifier.
///
/// `main` verifies the loaded module whatever this says, so invalid IR is refused all the same. `-emit=jit` ignores the
/// option, and its loader verifies too.
static llvm::cl::opt<bool> noVerifyParse(
    "no-verify-parse",
    llvm::cl::desc("Parse the input without running the verifier (diagnostic "
                   "dumps of invalid IR, e.g. with --emit=mlir)"),
    llvm::cl::init(false));

/// The `-load-stats` option: whether to print to standard error how long loading the input took, and its size.
///
/// The time is split into parsing, merging and verifying for a bundle. For a single module the parse time includes any
/// verifying, and the other two are 0. `-emit=jit` ignores the option.
static llvm::cl::opt<bool> loadStats(
    "load-stats",
    llvm::cl::desc("Print the time of loading the input (parse, merge, verify)"),
    llvm::cl::init(false));

/// Loads the program in the main buffer of `sourceMgr` into `context`, and verifies it unless `-no-verify-parse` is
/// given. Prints the measurements that `-load-stats` asks for, also when the load fails.
///
/// The module must not outlive `context`. Returns null after printing a message if the input cannot be parsed, merged
/// or verified.
static OwningOpRef<ModuleOp> loadMLIR(MLIRContext &context,
                                       llvm::SourceMgr &sourceMgr) {
    ParserConfig config(&context, /*verifyAfterParse=*/!noVerifyParse);
    eco::ProgramLoadStats stats;
    auto t0 = std::chrono::steady_clock::now();
    auto module = eco::loadProgramModule(sourceMgr, config, &stats);
    if (loadStats) {
        double total = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        llvm::errs() << "load-stats: " << (stats.bundle ? "bundle" : "module")
                     << " bytes=" << stats.bytes << " fragments=" << stats.fragments
                     << " duplicates=" << stats.duplicates
                     << llvm::format(" parse=%.3fs merge=%.3fs verify=%.3fs total=%.3fs\n",
                                     stats.parseSeconds, stats.mergeSeconds,
                                     stats.verifySeconds, total);
    }
    if (!module) {
        llvm::errs() << "Error: Failed to parse MLIR file\n";
        return nullptr;
    }
    return module;
}

//===----------------------------------------------------------------------===//
// Pass Pipeline Construction
//===----------------------------------------------------------------------===//



/// Lowers `module` in place with the pipeline that `action` needs: `eco::buildEcoToEcoPipeline` for `DumpMLIREco`,
/// `eco::buildEcoToOptPipeline` for `DumpMLIROpt`, and the full lowering to the LLVM dialect for any other action.
///
/// The lowering is closed world for `DumpUnitPlan`. For any other action it is open world, except for what
/// `-exe-reachability` turns on. Returns 0 on success, and 1 if MLIR's pass-manager options cannot be applied or a pass
/// fails, which can leave `module` partly lowered.
static int runPipeline(ModuleOp module, Action action) {
    PassManager pm(module->getName());

    if (failed(applyPassManagerCLOptions(pm)))
        return 1;

    eco::EcoPipelineOptions pipeOpts;
    if (action == DumpUnitPlan) {
        // The plan must be cut from the module that the JIT would lower, which is closed world.
        pipeOpts = eco::closedWorldPipelineOptions();
    } else if (exeReachability) {
        pipeOpts.reachability = true;
        pipeOpts.capRoots = {"main", "__eco_init_globals"};
    }
    if (action == DumpMLIREco) {
        eco::buildEcoToEcoPipeline(pm, pipeOpts);
    } else if (action == DumpMLIROpt) {
        eco::buildEcoToOptPipeline(pm, pipeOpts);
    } else {
        eco::buildEcoToLLVMPipeline(pm, pipeOpts);
    }

    if (failed(pm.run(module)))
        return 1;

    return 0;
}

//===----------------------------------------------------------------------===//
// LLVM IR Emission
//===----------------------------------------------------------------------===//

/// Translates `module`, which must already be in the LLVM dialect, to LLVM IR, runs `eco::runEcoBackend` on it as a
/// `DumpLLVMText` job, and prints the result to standard output.
///
/// With `-opt` the module is optimized at O3 after the backend job and before it is printed. No frame-pointer
/// attributes are added, so the output lacks those that object code has. Returns 0 on success, and 1 after printing a
/// message if a step reports an error. An LLVM fatal error ends the process instead.
static int dumpLLVMIR(ModuleOp module) {
    registerBuiltinDialectTranslation(*module->getContext());
    registerLLVMDialectTranslation(*module->getContext());

    llvm::LLVMContext llvmContext;
    // Whether to skip LLVM's verifier on the translated module. Only validation builds run it.
#ifdef ECO_LOWERING_VALIDATION
    constexpr bool kDisableLLVMVerify = false;
#else
    constexpr bool kDisableLLVMVerify = true;
#endif
    auto llvmModule = translateModuleToLLVMIR(
        module, llvmContext, "LLVMDialectModule", kDisableLLVMVerify);
    if (!llvmModule) {
        llvm::errs() << "Failed to emit LLVM IR\n";
        return 1;
    }

    // The backend reads the module's data layout, so the target machine that supplies it is made first.
    llvm::InitializeNativeTarget();
    llvm::InitializeNativeTargetAsmPrinter();

    auto tmBuilderOrError = llvm::orc::JITTargetMachineBuilder::detectHost();
    if (!tmBuilderOrError) {
        llvm::errs() << "Could not create JITTargetMachineBuilder\n";
        return 1;
    }

    auto tmOrError = tmBuilderOrError->createTargetMachine();
    if (!tmOrError) {
        llvm::errs() << "Could not create TargetMachine\n";
        return 1;
    }

    std::unique_ptr<llvm::TargetMachine> tm = std::move(tmOrError.get());
    eco::EcoJIT::setupTargetTripleAndDataLayout(llvmModule.get(), tm.get());

    {
        eco::EcoBackendJob job;
        job.kind = eco::BackendKind::DumpLLVMText;
        job.tm = tm.get();
        job.optLevel = enableOpt ? llvm::CodeGenOptLevel::Aggressive
                                 : llvm::CodeGenOptLevel::None;
        job.needsFramePointerAttr = false;
        job.postRS4GCDumpPath = dumpRS4GCIR;
        if (auto err = eco::runEcoBackend(*llvmModule, job)) {
            llvm::errs() << "RS4GC failed: " << llvm::toString(std::move(err)) << "\n";
            return 1;
        }
    }

    if (enableOpt) {
        // `tm` tells the optimizer about the target, such as how wide its vector registers are.
        auto optPipeline = makeOptimizingTransformer(3, 0, tm.get());
        if (auto err = optPipeline(llvmModule.get())) {
            llvm::errs() << "Failed to optimize LLVM IR: " << llvm::toString(std::move(err)) << "\n";
            return 1;
        }
    }

    llvm::outs() << *llvmModule << "\n";
    return 0;
}

//===----------------------------------------------------------------------===//
// JIT Execution
//===----------------------------------------------------------------------===//

/// The `-jit-arg` option, which can be repeated: the arguments that the program run by `-emit=jit` sees after its own
/// name, in order.
static cl::list<std::string> jitArgs(
    "jit-arg",
    cl::desc("An argument for the program run by -emit=jit (repeatable)"),
    cl::value_desc("arg"));

/// The `-jit-load-only` option: whether `-emit=jit` stops once the program is loaded, without running it.
///
/// It then prints `units: <total> lowered: <count> slab: <bytes>`: the program's units, how many of them were lowered,
/// and the bytes used of the code slab, the memory that holds linked code.
static cl::opt<bool> jitLoadOnly(
    "jit-load-only",
    cl::desc("With -emit=jit: load the program (lowering what the engine lowers "
             "before main) and stop without running it"),
    cl::init(false));

/// Loads the program in the file `path` with `eco::jit::loadProgram` and runs it on the calling thread with
/// `eco::runProgram`.
///
/// The optimization level is 0, or 2 with `-opt`. The flags in the environment variable `ECO_RUNNER_FLAGS`, which
/// `eco::jit::applyLoadFlags` lists, are applied on top. The program sees `path` as its name, followed by the
/// `-jit-arg` values.
///
/// After `main` returns, prints `main() returned: ` with its 64-bit result, the number of stack map sections if there
/// are any, and a completion line, all to standard output. Returns 0 then, whatever exit code the program recorded, and
/// also after a load that `-jit-load-only` ends. Returns 1 after printing a message if the settings are invalid, the
/// file cannot be read, the load returns an error or the stack maps are incomplete.
///
/// It does not return if the program ends the process itself. Nor does it if, once the program is loaded, a unit that
/// the program is waiting for cannot be lowered or linked: the process then normally ends with status 125 and the line
/// `eco-run: cannot lower or link <function>: <error>`. An LLVM fatal error during the load also ends the process,
/// unless the handlers installed below let the run go on.
static int runJIT(const std::string &path) {
    // An LLVM fatal error may come on a compile thread, which must not call `exit`. These handlers end the process
    // without it. They let the run go on instead after an error in the backend stage of a speculative or tier job,
    // because the program can run without that job's result.
    eco::jit::installDefaultFatalHandlers("eco-run: ");
    eco::jit::LoadOptions lo;
    lo.optLevel = enableOpt ? 2 : 0;
    if (const char *flags = std::getenv("ECO_RUNNER_FLAGS")) {
        std::string error;
        if (!eco::jit::applyLoadFlags(flags, lo, error)) {
            llvm::errs() << "ECO_RUNNER_FLAGS: " << error << "\n";
            return 1;
        }
    }
#ifdef ECO_RUN_TIER_TESTING
    // The check that no tier work is still running when the process exits is installed before the load, because
    // `atexit` handlers run in reverse order and it has to run after those that are registered during the load.
    {
        std::string error;
        if (!eco::jit::applyTierTestEnvironment(lo, error)) {
            llvm::errs() << error << "\n";
            return 1;
        }
        eco::jit::installTierExitChecker("eco-run: ");
    }
#endif
    auto file = llvm::MemoryBuffer::getFile(path);
    if (!file) {
        llvm::errs() << "Error: cannot read " << path << "\n";
        return 1;
    }
    auto loaded = eco::jit::loadProgram(std::move(*file), lo);
    if (!loaded) {
        llvm::errs() << "Failed to create execution engine: "
                     << llvm::toString(loaded.takeError()) << "\n";
        return 1;
    }
    eco::jit::LinkedProgram linked = std::move(*loaded);
#ifdef ECO_RUN_TIER_TESTING
    // Runs `eco::jit::tierTestCheck`, which in sync mode or with a drain limit can check that tier-1 code was made or
    // used. As an exit handler it also runs when the program ends the process through `std::exit`. It must not use
    // `linked`, which is destroyed when this function returns, and reads a record kept for the whole process instead. A
    // failure ends the process with status 125.
    std::atexit([] {
        bool exempt = false;
        const std::string failed = eco::jit::tierTestCheck(&exempt);
        if (exempt)
            std::fprintf(stderr, "eco-run: tier test: no eligible unit\n");
        if (failed.empty())
            return;
        std::fflush(nullptr);
        std::fprintf(stderr, "eco-run: %s\n", failed.c_str());
        std::fflush(nullptr);
        std::_Exit(125);
    });
#endif
    if (jitLoadOnly) {
        eco::jit::LazyTotals t = linked.lazyTotals();
        llvm::outs() << "units: " << t.units << " lowered: " << t.unitsLowered
                     << " slab: " << linked.engine->jit().codeSlab().usedBytes() << "\n";
        linked.finishForExit();
        return 0;
    }

    std::vector<const char *> argv{path.c_str()};
    for (const std::string &a : jitArgs)
        argv.push_back(a.c_str());
    eco_set_guest_argv((int)argv.size(), argv.data());

    eco::ProgramHooks hooks;
    hooks.context = &linked;
    hooks.registerKernelGcRoots = &registerKernelRootsForEcoc;
    hooks.installStackMap = [](void *c) {
        return static_cast<eco::jit::LinkedProgram *>(c)->stackMapsComplete();
    };
    hooks.initGlobals = linked.initGlobals;
    hooks.registerEffectManagers = &eco_register_all_effect_managers;
    hooks.beforeMain = [](void *c) {
        static_cast<eco::jit::LinkedProgram *>(c)->engine->markMainStarted();
        return true;
    };
    hooks.callMain = [](void *c, int64_t *v) {
        *v = static_cast<eco::jit::LinkedProgram *>(c)->entry();
        return true;
    };
    hooks.newThread = false;
    hooks.honourExitMajorGc = false;

    const eco::ProgramResult pr = eco::runProgram(hooks);
    linked.finishForExit();
    if (pr.status != eco::ProgramStatus::Ran) {
        llvm::errs() << "JIT invocation failed: the JIT's stack maps are incomplete\n";
        return 1;
    }
    llvm::outs() << "main() returned: " << pr.mainValue << "\n";
    if (unsigned sections = linked.engine->jit().stackMapSectionCount())
        llvm::outs() << "Stack map: " << sections << " sections\n";
    llvm::outs() << "JIT execution completed successfully\n";
    return 0;
}

/// Prints the lazy JIT's unit plan of `module` to standard output. `module` must have been lowered closed world, as
/// `runPipeline` does for `DumpUnitPlan`. Its plain calls to functions that it only declares are rewritten, as
/// `eco::prepareSplitSource` describes.
///
/// There is one line `unit <number> ops <count>: <member> ...` per unit, and then `units: <total>`. The members are
/// given by their names in `module`, except that `main` is shown as `eco_main`. The unit's head, the function it is
/// built from, comes first. The environment variable `ECO_JIT_UNIT_MAX_OPS` caps the size of a unit of more than one
/// function.
///
/// Returns 0 on success, and 1 after printing a message if that variable is invalid or the plan cannot be made.
static int dumpUnitPlan(ModuleOp module) {
    auto maxOps = eco::unitMaxOpsFromEnvironment();
    if (!maxOps) {
        llvm::errs() << "Error: " << llvm::toString(maxOps.takeError()) << "\n";
        return 1;
    }
    eco::prepareSplitSource(module);
    auto plan = eco::buildUnitPlan(module, *maxOps);
    if (!plan) {
        llvm::errs() << "Error: " << llvm::toString(plan.takeError()) << "\n";
        return 1;
    }
    for (size_t k = 0; k < plan->units.size(); ++k) {
        const eco::Unit &u = plan->units[k];
        llvm::outs() << "unit " << k << " ops " << u.ops << ":";
        for (uint32_t m : u.members)
            llvm::outs() << " " << plan->index.functions[m].name;
        llvm::outs() << "\n";
    }
    llvm::outs() << "units: " << plan->units.size() << "\n";
    return 0;
}

//===----------------------------------------------------------------------===//
// Main
//===----------------------------------------------------------------------===//

/// Carries out the action that `-emit` names on the input file. Returns 0 on success, and 1 if a step reports an
/// error. Options that LLVM's command-line parser refuses, and `--help`, end the process before it returns. So can an
/// LLVM fatal error.
int main(int argc, char **argv) {
    llvm::InitLLVM initLLVM(argc, argv);
#if ECO_FORBID_PRIMITIVE_BOXES
    // Hand-written MLIR boxes Ints on purpose. The permission is set before any thread that could make a box starts.
    eco_primitive_boxes_permitted = true;
#endif

    registerAsmPrinterCLOptions();
    registerMLIRContextCLOptions();
    registerPassManagerCLOptions();

    cl::ParseCommandLineOptions(argc, argv, "Eco dialect compiler\n\n"
        "This tool compiles MLIR files containing the Eco dialect,\n"
        "lowering them to LLVM IR and optionally JIT-executing them.\n");
    if (!eco::applyTypeDescsFlag(typeDescsMode)) {
        llvm::errs() << "Error: --type-descs must be 'table' or 'native', not '" << typeDescsMode << "'\n";
        return 1;
    }
#if ECO_FORBID_PRIMITIVE_BOXES
    if (forbidPrimitiveBoxes) eco_primitive_boxes_permitted = false;
#endif

    // `runJIT` reads the file, and the JIT loader parses, verifies and lowers it.
    if (emitAction == RunJIT)
        return runJIT(inputFilename);

    DialectRegistry registry;
    eco::registerRequiredDialects(registry);

    MLIRContext context(registry);

    eco::loadRequiredDialects(context);

    // Lets the input hold ops of dialects that are not registered.
    context.allowUnregisteredDialects();

    std::string errorMessage;
    auto inputFile = openInputFile(inputFilename, &errorMessage);
    if (!inputFile) {
        llvm::errs() << "Error: " << errorMessage << "\n";
        return 1;
    }

    llvm::SourceMgr sourceMgr;
    sourceMgr.AddNewSourceBuffer(std::move(inputFile), llvm::SMLoc());

    auto module = loadMLIR(context, sourceMgr);
    if (!module)
        return 1;

    // Needed for `-no-verify-parse`. Otherwise the load has verified the module already.
    if (failed(verify(*module))) {
        llvm::errs() << "Error: Module verification failed\n";
        return 1;
    }

    if (emitAction == DumpMLIR) {
        module->dump();
        return 0;
    }

    if (runPipeline(*module, emitAction) != 0)
        return 1;

    if (emitAction == DumpMLIREco || emitAction == DumpMLIROpt ||
        emitAction == DumpMLIRLLVM) {
        module->dump();
        return 0;
    }

    if (emitAction == DumpLLVMIR)
        return dumpLLVMIR(*module);

    if (emitAction == DumpUnitPlan)
        return dumpUnitPlan(*module);

    llvm::errs() << "No action specified, use -emit=<action>\n";
    return 1;
}
