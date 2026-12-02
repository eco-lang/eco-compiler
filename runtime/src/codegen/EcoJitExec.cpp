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
#include "RuntimeSymbols.h"

#include "../allocator/Allocator.hpp"
#include "../allocator/RuntimeExports.h"
#include "../allocator/StackMap.hpp"
#include "../jit/EcoJIT.h"

#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/OwningOpRef.h"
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
#include <cstdlib>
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

// Strong definition overriding the weak stub in eco_native_stub.cpp so only
// the unified `eco` binary intercepts `--jit-exec`, never user AOT binaries.
extern "C" int eco_native_has_jit_runner() { return 1; }

extern "C" int eco_native_run_jit_file(const char *mlirPath, int optLevel) {
    if (!mlirPath || !*mlirPath) {
        llvm::errs() << "Error: --jit-exec requires an MLIR file path\n";
        return 1;
    }

    eco::initializeLLVMNativeTarget();
    eco::setDefaultCodegenOptions();

    mlir::DialectRegistry registry;
    eco::registerRequiredDialects(registry);
    mlir::MLIRContext context(registry);
    eco::loadRequiredDialects(context);

    std::string errMsg;
    auto file = mlir::openInputFile(mlirPath, &errMsg);
    if (!file) {
        llvm::errs() << "Error: Could not open MLIR file " << mlirPath << ": "
                     << errMsg << "\n";
        return 1;
    }

    llvm::SourceMgr sourceMgr;
    sourceMgr.AddNewSourceBuffer(std::move(file), llvm::SMLoc());
    auto module = mlir::parseSourceFile<mlir::ModuleOp>(sourceMgr, &context);
    if (!module) {
        llvm::errs() << "Error: Failed to parse MLIR for JIT execution\n";
        return 1;
    }

    unsigned opt = optLevel > 0 ? static_cast<unsigned>(std::min(optLevel, 3))
                                : 0u;

    mlir::PassManager pm((*module)->getName());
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
    if (mlir::failed(pm.run(*module))) {
        llvm::errs() << "Error: MLIR lowering failed for JIT execution\n";
        return 1;
    }

    mlir::registerBuiltinDialectTranslation(context);
    mlir::registerLLVMDialectTranslation(context);

    auto cgOpt = opt > 0 ? static_cast<llvm::CodeGenOptLevel>(opt)
                         : llvm::CodeGenOptLevel::None;

    eco::EcoJITOptions jitOptions;
    jitOptions.transformer = [cgOpt](llvm::Module *m) -> llvm::Error {
        eco::EcoBackendJob job;
        job.kind = eco::BackendKind::JITInvokePacked;
        job.tm = nullptr;
        job.optLevel = cgOpt;
        job.capClosedWorld = true;
        job.needsFramePointerAttr = true;
        return eco::runEcoBackend(*m, job);
    };
    jitOptions.jitCodeGenOptLevel = cgOpt;

    auto maybeEngine = eco::EcoJIT::create(*module, jitOptions);
    if (!maybeEngine) {
        llvm::errs() << "Error: EcoJIT creation failed: "
                     << llvm::toString(maybeEngine.takeError()) << "\n";
        return 1;
    }
    auto &engine = maybeEngine.get();

    if (llvm::Error err = eco::registerRuntimeSymbols(*engine)) {
        llvm::errs() << "Error: Runtime symbol registration failed: "
                     << llvm::toString(std::move(err)) << "\n";
        return 1;
    }

    // Trigger JIT compilation and parse the stack map BEFORE running any Elm
    // code (including __eco_init_globals), so GC roots are visible if global
    // initialization triggers a collection.
    auto mainLookup = engine->lookup("main");
    if (!mainLookup) {
        llvm::errs() << "Error: Could not find `main` in JIT module: "
                     << llvm::toString(mainLookup.takeError()) << "\n";
        return 1;
    }
    const auto &smData = engine->getStackMapData();
    if (!smData.empty()) {
        if (!Elm::globalStackMap().parse(smData.data(), smData.size())) {
            llvm::errs() << "Error: Failed to parse JIT stack map\n";
            return 1;
        }
    }

    Elm::Allocator::instance().initialize();
    Elm::Allocator::instance().initThread();

    Eco_Kernel_register_all_gc_roots();
    if (Eco_Kernel_Order_register_gc_roots)
        Eco_Kernel_Order_register_gc_roots();

    auto initGlobalsSym = engine->lookup("__eco_init_globals");
    if (initGlobalsSym) {
        reinterpret_cast<void (*)()>(initGlobalsSym.get())();
    } else {
        llvm::consumeError(initGlobalsSym.takeError());
    }

    eco_register_all_effect_managers();

    eco_set_exit_code(0);
    // Generated `main` returns `!eco.value`; the packed wrapper writes the
    // return value through args[0] (matching EcoRunner.cpp).
    int64_t returnValue = 0;
    void *packedArgs[] = {&returnValue};
    if (llvm::Error err = engine->invokePacked("main", packedArgs)) {
        llvm::errs() << "Error: JIT execution failed: "
                     << llvm::toString(std::move(err)) << "\n";
        Elm::Allocator::instance().cleanupThread();
        return 1;
    }

    int rc = eco_get_exit_code();
    Elm::Allocator::instance().cleanupThread();
    return rc;
}
