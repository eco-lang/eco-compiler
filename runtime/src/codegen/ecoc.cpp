//===- ecoc.cpp - Eco dialect compiler driver -----------------------------===//
//
// A command-line tool for looking at the Eco lowering partway through, or
// running its result, one `.mlir` file at a time. Tests compare its output
// against expected text.
//
// Usage: ecoc <input.mlir> [-emit=<action>] [options]
//
// The tool parses and verifies the input, then lowers it with the pass
// pipelines of `EcoPipeline.h`. Those pipelines are nested, each a strict
// prefix of the next, so stopping after a shorter one shows the module exactly
// as the full lowering has it at that point. `-emit` chooses where to stop and
// what to do with the result:
//
//   mlir       the verified input, with no passes run.
//   mlir-eco   the module after `eco::buildEcoToEcoPipeline`.
//   mlir-opt   the module after `eco::buildEcoToOptPipeline`.
//   mlir-llvm  the module after `eco::buildEcoToLLVMPipeline` (the default).
//   llvm       LLVM IR after the full lowering, translation and RS4GC, on
//              standard output.
//   jit        the program loaded by the lazy JIT (`eco::jit::loadProgram`)
//              and `main` run.
//   unit-plan  the lazy JIT's unit plan, closed world.
//
// The four MLIR actions print with `Operation::dump`, which writes to standard
// error. `-o`, `-verify-diagnostics` and `-dump-rs4gc-ir` with any action but
// `llvm` are accepted and have no effect.
//
// LLVM work goes through `eco::runEcoBackend`, as in the other drivers, but
// the target machine is the host's, not the one `eco::createEcoTargetMachine`
// pins for ahead-of-time output. Running `main` needs the runtime, so this
// executable also contains the allocator and the platform code.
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

// Does nothing; calling it keeps the "eco-gc" GC strategy registration from
// being dropped when it comes from a static library.
namespace eco { void linkEcoGCStrategy(); }
// A static object whose constructor calls `eco::linkEcoGCStrategy`, so that
// the object file holding the "eco-gc" strategy registration is linked in.
static struct EcoGCStrategyLinker {
    EcoGCStrategyLinker() { eco::linkEcoGCStrategy(); }
} ecoGCStrategyLinker;
#include "../allocator/StackMap.hpp"

#include "../allocator/Allocator.hpp"
#include "../platform/ProgramStart.hpp"
#include "KernelExports.h"

// Registers the eco/kernel GC roots (MVar, then the Order hook). Defined in EcoKernel_MVar,
// which the JIT symbol table links in (plans/eco-run-jit-03-symbol-table.md).
extern "C" void Eco_Kernel_register_all_gc_roots();
// Registers the GC roots of the Elm kernel's `Order` singletons, defined in the
// `ElmKernel` library this tool links. The declaration is weak except on
// Windows, where it is an ordinary declaration that the definition in
// `ElmKernel` satisfies.
#if defined(_WIN32)
extern "C" void Eco_Kernel_Order_register_gc_roots();
#else
extern "C" __attribute__((weak)) void Eco_Kernel_Order_register_gc_roots();
#endif

// ecoc's kernel roots: the eco/kernel aggregate hook and the Order hook, as runJIT always did.
static void registerKernelRootsForEcoc() {
    Eco_Kernel_register_all_gc_roots();
    if (Eco_Kernel_Order_register_gc_roots)   // the address test is always true on Windows
        Eco_Kernel_Order_register_gc_roots();
}

using namespace mlir;

namespace cl = llvm::cl;

//===----------------------------------------------------------------------===//
// Command Line Options
//===----------------------------------------------------------------------===//

// The `--type-descs=<mode>` option (CGEN_110): `table` lowers type descriptors through the
// compile-time-ranks table form (`EcoTypeDescsToTable` first), the diagnosis fallback; `native`, the
// default, lowers each descriptor to its own global. Applied as `ECO_TYPE_DESCS` (eco::applyTypeDescsFlag).
static cl::opt<std::string> typeDescsMode(
    "type-descs",
    cl::desc("Lowering of eco.type_desc: native (default) or table (compile-time ranks)"),
    cl::value_desc("native|table"),
    cl::init(""));

// The input file, which must hold one MLIR module.
static cl::opt<std::string> inputFilename(
    cl::Positional,
    cl::desc("<input .mlir file>"),
    cl::Required);

// The `-o` option. It is parsed and never read: output goes to standard
// output or standard error as the file comment says.
static cl::opt<std::string> outputFilename(
    "o",
    cl::desc("Output filename (default: stdout)"),
    cl::value_desc("filename"),
    cl::init("-"));

namespace {
/**
 * What `-emit` asks for: where the lowering stops and what is done with the
 * result. The file comment lists what each value produces.
 */
enum Action {
    None, // Not a value `-emit` accepts.
    DumpMLIR,
    DumpMLIREco,
    DumpMLIROpt,
    DumpMLIRLLVM,
    DumpLLVMIR,
    RunJIT,
    DumpUnitPlan
};
} // namespace

// The `-emit` option, defaulting to `DumpMLIRLLVM`.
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

// The `-opt` option. For `llvm` and `jit` it raises the backend job to
// `llvm::CodeGenOptLevel::Aggressive`, which also enables the `$cap` inline
// prepass, and for `llvm` it then runs LLVM's O3 optimization pipeline
// (`makeOptimizingTransformer`) on the module before printing.
static cl::opt<bool> enableOpt(
    "opt",
    cl::desc("Enable LLVM optimizations"),
    cl::init(false));

// The `-exe-reachability` option. It sets `EcoPipelineOptions::reachability`
// with the roots an executable has, `main` and `__eco_init_globals`, so the
// full lowering erases and internalizes as for an executable, unless
// `ECO_REACH_MLIR` is `0`. `capClosedWorld` stays false, as the backend here
// expects. `-emit=jit` and `-emit=unit-plan` are closed world whether or not
// it is given (CGEN_081).
static cl::opt<bool> exeReachability(
    "exe-reachability",
    cl::desc("Erase what main/__eco_init_globals cannot reach and "
             "internalize the rest, as for an executable"),
    cl::init(false));

// The `-forbid-primitive-boxes` option. ecoc runs hand-written MLIR that boxes Ints on purpose, so it permits boxes
// (REP_BOX_002); this option withdraws that permission, so that a test can check the box assert fires. It has an
// effect only in a build with ECO_FORBID_PRIMITIVE_BOXES at 1 (allocator/BoxPolicy.hpp).
static cl::opt<bool> forbidPrimitiveBoxes(
    "forbid-primitive-boxes",
    cl::desc("Abort on a boxed Int, Float or Char, as a program does (needs ECO_FORBID_PRIMITIVE_BOXES)"),
    cl::init(false));

// The `-verify-diagnostics` option. It is parsed and never read.
static cl::opt<bool> verifyDiagnostics(
    "verify-diagnostics",
    cl::desc("Check that emitted diagnostics match expected"),
    cl::init(false));

// The `-dump-rs4gc-ir` option: a file to which `-emit=llvm` writes the
// module as text IR right after RS4GC. Empty for none.
static cl::opt<std::string> dumpRS4GCIR(
    "dump-rs4gc-ir",
    cl::desc("Dump LLVM IR to file after RS4GC pass (for GC diagnostics)"),
    cl::value_desc("filename"),
    cl::init(""));

//===----------------------------------------------------------------------===//
// MLIR Loading
//===----------------------------------------------------------------------===//

// The `-no-verify-parse` option: parse without the verifier. `main` verifies
// the module straight after parsing whatever this says, so invalid IR is
// still refused.
static llvm::cl::opt<bool> noVerifyParse(
    "no-verify-parse",
    llvm::cl::desc("Parse the input without running the verifier (diagnostic "
                   "dumps of invalid IR, e.g. with --emit=mlir)"),
    llvm::cl::init(false));

// Parses the module in `sourceMgr` into `context`, verifying it unless
// `-no-verify-parse` is given. Returns null after printing a message if
// parsing fails.
// The `-load-stats` option: print to stderr how long loading the input took,
// split into parse, merge and verify for a bundle of fragments
// (eco::loadProgramModule, plans/incremental-front-end-04-mlir-fragment-cache.md C2).
static llvm::cl::opt<bool> loadStats(
    "load-stats",
    llvm::cl::desc("Print the time of loading the input (parse, merge, verify)"),
    llvm::cl::init(false));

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



// Lowers `module` in place with the pipeline `action` stops after: the
// eco-to-eco stage (`eco::buildEcoToEcoPipeline`) for `DumpMLIREco`, through
// the M4 slot for `DumpMLIROpt`, and the full lowering to the LLVM dialect
// for every other action.
//
// Returns 0 on success and 1 if the pass manager options or a pass fail.
static int runPipeline(ModuleOp module, Action action) {
    PassManager pm(module->getName());

    if (failed(applyPassManagerCLOptions(pm)))
        return 1;

    eco::EcoPipelineOptions pipeOpts;
    if (action == DumpUnitPlan) {
        // The plan is cut from the module the JIT lowers: closed world.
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

// Translates `module`, which must already be in the LLVM dialect, to LLVM
// IR, runs `eco::runEcoBackend` on it as a `DumpLLVMText` job, and prints the
// result to standard output.
//
// The target machine is detected from the host. The job adds no
// frame-pointer attributes, and writes the post-RS4GC dump `-dump-rs4gc-ir`
// names. With `-opt`, the module is optimized at O3 after the backend and
// before printing. Returns 0 on success, or 1 after printing a message.
static int dumpLLVMIR(ModuleOp module) {
    registerBuiltinDialectTranslation(*module->getContext());
    registerLLVMDialectTranslation(*module->getContext());

    // The LLVM verifier on the translation output runs only in
    // ECO_LOWERING_VALIDATION builds.
    llvm::LLVMContext llvmContext;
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

    // The target machine is made before the backend runs, because RS4GC
    // needs the module's data layout.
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
        // With the host target machine, so that the vectorizer sees the host's
        // vector registers, as the real backend's optimization does.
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

// The `-jit-arg` option, repeatable: the guest's argv after the program name
// (`eco_set_guest_argv`), so a program that reads its arguments can run here.
static cl::list<std::string> jitArgs(
    "jit-arg",
    cl::desc("An argument for the program run by -emit=jit (repeatable)"),
    cl::value_desc("arg"));

// The `-jit-load-only` option: load the program into the JIT and stop,
// printing `units: <total> lowered: <k> slab: <bytes>`.
static cl::opt<bool> jitLoadOnly(
    "jit-load-only",
    cl::desc("With -emit=jit: load the program (lowering what the engine lowers "
             "before main) and stop without running it"),
    cl::init(false));

// Loads the file `path` with the lazy JIT's loader (`eco::jit::loadProgram`,
// plans/eco-run-jit-05-lazy-engine.md): the closed-world pipeline, then the
// data, start-up and pinned units (every unit with --eager), each lowered by
// the AOT backend. Then starts the runtime with `eco::runProgram` on the
// calling thread and calls `main`; every other unit is lowered on its first
// call. The level is -O0, or -O2 with `-opt`; `ECO_RUNNER_FLAGS` (-O0..-O3,
// --eager, --jit-threads=<n>, --speculate=off|plan|refs, --tier=off|on)
// applies on top. `-jit-arg` gives the guest's arguments.
//
// Prints `main() returned: ` and the 64-bit result, the number of stack map
// sections when there are any, and a completion line, all to standard
// output, and returns 0. Returns 1 after printing a message if the flags are
// invalid or the program cannot be loaded. A unit that fails after `main`
// started ends the process with status 125 and one line
// `eco-run: cannot lower or link <function>: <error>`.
static int runJIT(const std::string &path) {
    // No compile thread may call exit on an LLVM fatal error; a speculative
    // one is absorbed (plans/eco-run-jit-06-speculative-lowering.md).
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
    // ecoc is a test host of tiering (plans/eco-run-tiering-06-tier-scheduler.md): the test
    // variables, and the check at exit that no tier work is in flight. Registered before the load.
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
    // The per-program check, also on the `System.exit` path: it reads the engine's process-wide
    // record, never `linked`, which is gone by then.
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

// Prints the lazy JIT's unit plan of `module` (already lowered closed world):
// one line `unit <k> ops <n>: <member> ...` per unit, members by LLVM name in
// member order, then `units: <total>`. The cap is ECO_JIT_UNIT_MAX_OPS's.
// Returns 0, or 1 after printing a message.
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

// Parses the options, then loads, verifies and lowers the input as `-emit`
// asks. Returns 0 on success and 1 on any failure, after printing a message
// for most of them.
int main(int argc, char **argv) {
    llvm::InitLLVM initLLVM(argc, argv);
#if ECO_FORBID_PRIMITIVE_BOXES
    // ecoc runs hand-written MLIR (test/codegen), which boxes Ints on purpose; a compiled Elm program runs under
    // the eco driver or a host, never here, so the box assert does not apply (REP_BOX_002).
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

    // The JIT loads the file itself (parse, verify, the closed-world pipeline).
    if (emitAction == RunJIT)
        return runJIT(inputFilename);

    DialectRegistry registry;
    eco::registerRequiredDialects(registry);

    MLIRContext context(registry);

    eco::loadRequiredDialects(context);

    // Ops of dialects that are not loaded are parsed and kept, not refused.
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

    // Runs even with -no-verify-parse.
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
