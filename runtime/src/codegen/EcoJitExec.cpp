//===- EcoJitExec.cpp - In-process EcoJIT execution for `eco run` ---------===//
//
// Executes an eco-dialect MLIR file directly in memory via `EcoJIT` and
// `runEcoBackend`, skipping `.o` emission and external linking. Called from
// `eco_entry.cpp` when `eco` is spawned with `--jit-exec <mlirPath> [opt]`,
// so the JIT'd program runs on a fresh single-mutator Elm heap (respecting
// THEORY.md's one-mutator, one-heap rule).
//
//===----------------------------------------------------------------------===//

#include "EcoBackend.h"
#include "EcoDialect.h"
#include "EcoNativeDriver.h"
#include "EcoPipeline.h"
#include "LoweringStats.h"
#include "RuntimeSymbols.h"

#include "../allocator/Allocator.hpp"
#include "../allocator/RuntimeExports.h"
#include "../allocator/StackMap.hpp"
#include "../jit/EcoJIT.h"

#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/OwningOpRef.h"
#include "mlir/IR/SymbolTable.h"
#include "mlir/Parser/Parser.h"
#include "mlir/Pass/PassManager.h"
#include "mlir/Support/FileUtilities.h"
#include "mlir/Target/LLVMIR/Dialect/Builtin/BuiltinToLLVMIRTranslation.h"
#include "mlir/Target/LLVMIR/Dialect/LLVMIR/LLVMToLLVMIRTranslation.h"

#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

extern "C" {
void eco_register_all_effect_managers();
void Eco_Kernel_register_all_gc_roots();
#if !defined(_WIN32)
__attribute__((weak)) void Eco_Kernel_Order_register_gc_roots();
#else
void Eco_Kernel_Order_register_gc_roots();
#endif
}

namespace {
/** Prints observational timings on every returning path, after all timed scopes have ended. */
struct JitReport {
    std::unique_ptr<eco::LoweringStats> stats; // Absent unless diagnostic reporting is enabled.

    JitReport() {
        const char *report = std::getenv("ECO_REPORT_LOWERING");
        if (report && std::strcmp(report, "1") == 0)
            stats = std::make_unique<eco::LoweringStats>();
    }
    ~JitReport() {
        if (stats)
            stats->print(llvm::errs());
    }
    // Starts a phase only when reporting was requested.
    std::unique_ptr<eco::LoweringStats::Scope> phase(llvm::StringRef name) {
        if (!stats)
            return {};
        return std::make_unique<eco::LoweringStats::Scope>(*stats, name);
    }
};
} // namespace

// Strong definition overriding the weak stub in eco_native_stub.cpp so only
// the unified `eco` binary intercepts `--jit-exec`, never user AOT binaries.
extern "C" int eco_native_has_jit_runner() { return 1; }

extern "C" int eco_native_run_jit_file(const char *mlirPath, int optLevel,
                                         const char *statusPath) {
    JitReport report;
    if (!mlirPath || !*mlirPath) {
        llvm::errs() << "Error: --jit-exec requires an MLIR file path\n";
        return -1;
    }

    auto phase = report.phase("JIT target + dialect setup");
    eco::initializeLLVMNativeTarget();
    eco::setDefaultCodegenOptions();

    mlir::DialectRegistry registry;
    eco::registerRequiredDialects(registry);
    mlir::MLIRContext context(registry);
    eco::loadRequiredDialects(context);

    phase.reset();
    phase = report.phase("JIT MLIR parse + load");
    std::string errMsg;
    auto file = mlir::openInputFile(mlirPath, &errMsg);
    if (!file) {
        llvm::errs() << "Error: Could not open MLIR file " << mlirPath << ": "
                     << errMsg << "\n";
        return -1;
    }

    llvm::SourceMgr sourceMgr;
    sourceMgr.AddNewSourceBuffer(std::move(file), llvm::SMLoc());
    auto module = mlir::parseSourceFile<mlir::ModuleOp>(sourceMgr, &context);
    if (!module) {
        llvm::errs() << "Error: Failed to parse MLIR for JIT execution\n";
        return -1;
    }

    phase.reset();
    unsigned opt = optLevel > 0 ? static_cast<unsigned>(std::min(optLevel, 3))
                                : 0u;

    mlir::PassManager pm((*module)->getName());
    if (report.stats)
        pm.addInstrumentation(report.stats->makePassInstrumentation());
#ifndef ECO_LOWERING_VALIDATION
    pm.enableVerifier(false);
#endif
    // Match AOT executable closed-world reachability so dead elm/core
    // functions are pruned before JIT compilation.
    eco::EcoPipelineOptions pipeOpts;
    pipeOpts.capClosedWorld = true;
    pipeOpts.capRoots = {"main", "__eco_init_globals"};
    pipeOpts.reachability = true;
    pipeOpts.optLevel = opt;
    eco::buildEcoToLLVMPipeline(pm, pipeOpts);
    phase = report.phase("JIT MLIR lowering pipeline");
    if (mlir::failed(pm.run(*module))) {
        llvm::errs() << "Error: MLIR lowering failed for JIT execution\n";
        return -1;
    }

    phase.reset();
    mlir::registerBuiltinDialectTranslation(context);
    mlir::registerLLVMDialectTranslation(context);

    auto cgOpt = opt > 0 ? static_cast<llvm::CodeGenOptLevel>(opt)
                         : llvm::CodeGenOptLevel::None;

    eco::EcoJITOptions jitOptions;
    jitOptions.transformer = [cgOpt, stats = report.stats.get()](llvm::Module *m) -> llvm::Error {
        eco::EcoBackendJob job;
        job.kind = eco::BackendKind::JITInvokePacked;
        job.tm = nullptr;
        job.optLevel = cgOpt;
        job.capClosedWorld = true;
        job.needsFramePointerAttr = true;
        job.stats = stats;
        return eco::runEcoBackend(*m, job);
    };
    jitOptions.jitCodeGenOptLevel = cgOpt;

    phase = report.phase("JIT engine creation + translation + backend");
    auto maybeEngine = eco::EcoJIT::create(*module, jitOptions);
    if (!maybeEngine) {
        llvm::errs() << "Error: EcoJIT creation failed: "
                     << llvm::toString(maybeEngine.takeError()) << "\n";
        return -1;
    }
    auto &engine = maybeEngine.get();
    bool hasInitGlobals = mlir::SymbolTable::lookupSymbolIn(*module, "__eco_init_globals") != nullptr;

    phase.reset();
    phase = report.phase("JIT runtime symbol registration");
    if (llvm::Error err = eco::registerRuntimeSymbols(*engine)) {
        llvm::errs() << "Error: Runtime symbol registration failed: "
                     << llvm::toString(std::move(err)) << "\n";
        return -1;
    }

    // The runner owns process exit status. These runtime entry points are not process exports.
    if (llvm::Error err = engine->registerSymbols([](llvm::orc::MangleAndInterner interner) {
            llvm::orc::SymbolMap symbols;
            symbols[interner("eco_set_exit_code")] = llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_set_exit_code), llvm::JITSymbolFlags::Exported);
            symbols[interner("eco_get_exit_code")] = llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(&eco_get_exit_code), llvm::JITSymbolFlags::Exported);
            return symbols;
        })) {
        llvm::errs() << "Error: JIT exit symbol registration failed: "
                     << llvm::toString(std::move(err)) << "\n";
        return -1;
    }

    phase.reset();
    phase = report.phase("JIT main lookup + materialization");
    // Trigger JIT compilation and parse the stack map BEFORE running any Elm
    // code (including __eco_init_globals), so GC roots are visible if global
    // initialization triggers a collection.
    auto mainLookup = engine->lookupPacked("main");
    if (!mainLookup) {
        llvm::errs() << "Error: Could not find `main` in JIT module: "
                     << llvm::toString(mainLookup.takeError()) << "\n";
        return -1;
    }
    phase.reset();
    phase = report.phase("JIT stack map parsing");
    const auto &smData = engine->getStackMapData();
    if (!smData.empty()) {
        if (!Elm::globalStackMap().parse(smData.data(), smData.size())) {
            llvm::errs() << "Error: Failed to parse JIT stack map\n";
            return -1;
        }
    }

    phase.reset();
    phase = report.phase("JIT allocator + globals startup");
    Elm::Allocator::instance().initialize();
    Elm::Allocator::instance().initThread();

    Eco_Kernel_register_all_gc_roots();
    if (Eco_Kernel_Order_register_gc_roots)
        Eco_Kernel_Order_register_gc_roots();

    eco_set_exit_code(0);
    if (llvm::Error err = engine->initialize()) {
        llvm::errs() << "Error: JIT initialization failed: "
                     << llvm::toString(std::move(err)) << "\n";
        Elm::Allocator::instance().cleanupThread();
        return -1;
    }

    auto initGlobalsSym = engine->lookup("__eco_init_globals");
    if (initGlobalsSym) {
        reinterpret_cast<void (*)()>(initGlobalsSym.get())();
    } else {
        if (hasInitGlobals) {
            llvm::errs() << "Error: JIT globals lookup failed: "
                         << llvm::toString(initGlobalsSym.takeError()) << "\n";
            Elm::Allocator::instance().cleanupThread();
            return -1;
        }
        llvm::consumeError(initGlobalsSym.takeError());
    }

    eco_register_all_effect_managers();

    // The private marker separates compiler/startup failures from all guest exit statuses.
    if (statusPath) {
        FILE *status = std::fopen(statusPath, "wb");
        bool written = false;
        if (status) {
            written = std::fputs("ready\n", status) >= 0;
            written = std::fclose(status) == 0 && written;
        }
        if (!written) {
            llvm::errs() << "Error: Could not write JIT ready status\n";
            Elm::Allocator::instance().cleanupThread();
            return -1;
        }
    }

    phase.reset();
    phase = report.phase("JIT guest invocation");
    // Generated `main` returns `!eco.value`; the packed wrapper writes the
    // return value through args[0] (matching EcoRunner.cpp).
    int64_t returnValue = 0;
    void *packedArgs[] = {&returnValue};
    // The wrapper was materialized before stack map parsing, and initialization already succeeded.
    (*mainLookup)(packedArgs);

    phase.reset();
    int rc = eco_get_exit_code();
    phase = report.phase("JIT heap cleanup");
    Elm::Allocator::instance().cleanupThread();
    return rc;
}
