//===- EcoRunner.cpp - In-process execution engine for Eco MLIR -----------===//
//===----------------------------------------------------------------------===//

#include "EcoRunner.hpp"
#ifdef ECO_RUN_TIER_TESTING
#include "EcoTierTesting.h"
#endif

#include <cassert>

#include "llvm/Support/MemoryBuffer.h"

// The kernels' GC-root registration hooks, which a run calls if they are defined. Outside Windows they are weak, so
// a binary without the kernel that defines one links, and the address tested before the call is null.
//
// On Windows clang-cl turns a weak function declaration into a COMDAT weak external, and /WHOLEARCHIVE then reports
// a duplicate for every translation unit that declares it, so these are plain declarations there. Only
// `Eco_Kernel_Order_register_gc_roots` has a fallback, the /alternatename default in eco_order_weak_stub_win32.cpp;
// `Eco_Kernel_register_all_gc_roots` must be defined by something linked in.
#if defined(_WIN32)
extern "C" void Eco_Kernel_register_all_gc_roots();
extern "C" void Eco_Kernel_Order_register_gc_roots();
#else
extern "C" __attribute__((weak)) void Eco_Kernel_register_all_gc_roots();
extern "C" __attribute__((weak)) void Eco_Kernel_Order_register_gc_roots();
#endif

// The kernels' GC roots, as EcoRunner has always registered them: the aggregate hook and, again, the Order hook (a
// no-op today, elm-kernel/src/core/Utils.cpp:31). The Order hook is separate so that its roots are registered even
// when the aggregate hook is absent; when both are linked it runs twice.
static void registerKernelRootsForRunner() {
    if (Eco_Kernel_register_all_gc_roots)   // always true on Windows, where the declaration is not weak
        Eco_Kernel_register_all_gc_roots();
    if (Eco_Kernel_Order_register_gc_roots)
        Eco_Kernel_Order_register_gc_roots();
}

#include "EcoProgramLoader.h"

namespace eco { void linkEcoGCStrategy(); }
// A static object whose constructor calls `eco::linkEcoGCStrategy`, so that the file registering Eco's GC strategy
// with LLVM is linked into any binary that contains this one, even from a static library.
static struct EcoGCStrategyLinker {
    EcoGCStrategyLinker() { eco::linkEcoGCStrategy(); }
} ecoGCStrategyLinker;
#include "../allocator/StackMap.hpp"

#include "../allocator/RuntimeExports.h"
#include "KernelExports.h"
#include "../allocator/Allocator.hpp"
#include "../platform/ProgramStart.hpp"

#include <csignal>
#include <cstdlib>
#include <mutex>
#include <sstream>

using namespace mlir;

namespace eco {

//===----------------------------------------------------------------------===//
// Output Capture using RuntimeExports API
//===----------------------------------------------------------------------===//

namespace {

// The calling thread's capture buffer, which is that thread's print destination while it captures.
thread_local std::ostringstream tl_capture_buffer;
// Whether the calling thread is between `startOutputCapture` and `stopOutputCapture`.
thread_local bool tl_capturing = false;

} // namespace

void startOutputCapture() {
    tl_capture_buffer.str("");
    tl_capture_buffer.clear();
    tl_capturing = true;
    eco_set_output_stream(&tl_capture_buffer);
}

std::string stopOutputCapture() {
    eco_set_output_stream(nullptr);
    tl_capturing = false;
    std::string result = tl_capture_buffer.str();
    tl_capture_buffer.str("");
    tl_capture_buffer.clear();
    return result;
}

bool isCapturingOutput() {
    return tl_capturing;
}

//===----------------------------------------------------------------------===//
// EcoRunner Implementation
//===----------------------------------------------------------------------===//

/**
 * The work of an `EcoRunner`, kept out of the header so that it need not include MLIR or LLVM. It holds the engine
 * flags `ECO_RUNNER_FLAGS` gave when it was made; each run takes the runner's options as an argument.
 */
class EcoRunner::Impl {
public:
    // Reads ECO_RUNNER_FLAGS, and outside Windows sets `SIGPIPE` to be ignored.
    Impl() {
        if (const char *f = std::getenv("ECO_RUNNER_FLAGS"))
            flags_ = f;
        eco::jit::LoadOptions probe;
        std::string error;
        if (!eco::jit::applyLoadFlags(flags_, probe, error))
            flagsError_ = "ECO_RUNNER_FLAGS: " + error;
#if !defined(_WIN32)
        // A write to a closed pipe must fail with EPIPE in the kernel's write path, not kill the process.
        std::signal(SIGPIPE, SIG_IGN);
#endif
    }

    ~Impl() = default;

    // Does `EcoRunner::run` for `source` with `options`.
    RunResult run(const std::string& source, const Options& options) {
        RunResult result;
        if (!flagsError_.empty()) {
            result.errorMessage = flagsError_;
            return result;
        }
        eco::jit::LoadOptions lo;
        lo.optLevel = options.optLevel;
        lo.jitThreads = options.jitThreads;
        lo.eager = options.eager;
        lo.speculate = options.speculate;
        lo.tier = options.tier;
        lo.engine.linker = options.linker;
        lo.fatalPrefix = "EcoRunner: ";
        // No compile thread may call exit on an LLVM fatal error; a speculative one is absorbed.
        eco::jit::installDefaultFatalHandlers("EcoRunner: ");
        std::string error;
        eco::jit::applyLoadFlags(flags_, lo, error);   // checked in the constructor
#ifdef ECO_RUN_TIER_TESTING
        // The forced tiering legs (plans/eco-run-tiering-06-tier-scheduler.md): this host is a test host.
        if (!eco::jit::applyTierTestEnvironment(lo, error)) {
            result.errorMessage = error;
            return result;
        }
        eco::jit::installTierExitChecker("EcoRunner: ");
#endif

        auto loaded = eco::jit::loadProgram(llvm::MemoryBuffer::getMemBufferCopy(source, "eco_runner_input"), lo);
        if (!loaded) {
            result.errorMessage = "Failed to create execution engine: " + llvm::toString(loaded.takeError());
            return result;
        }
        eco::jit::LinkedProgram linked = std::move(*loaded);

        /**
         * What the hooks below share: the program, the options they apply, and where they put what they produce.
         */
        struct Ctx {
            eco::jit::LinkedProgram *linked;
            bool capture;
            bool programThread;
            void *callerStream;     // the calling thread's print destination
            std::string *output;
        } ctx{&linked, options.captureOutput, options.programThread, eco_get_output_stream(), &result.output};

        eco::ProgramHooks hooks;
        hooks.context = &ctx;
        hooks.registerKernelGcRoots = &registerKernelRootsForRunner;
        // The ready check on the mutator: every unit linked so far added its stack map section.
        hooks.installStackMap = [](void *c) { return static_cast<Ctx *>(c)->linked->stackMapsComplete(); };
        hooks.initGlobals = linked.initGlobals;
        hooks.registerEffectManagers = &eco_register_all_effect_managers;
        hooks.beforeMain = [](void *c) {
            auto &x = *static_cast<Ctx *>(c);
            if (x.programThread) eco_set_output_stream(x.callerStream);
            if (x.capture) startOutputCapture();
            x.linked->engine->markMainStarted();
            return true;
        };
        hooks.callMain = [](void *c, int64_t *v) {
            *v = static_cast<Ctx *>(c)->linked->entry();
            return true;
        };
        hooks.afterMain = [](void *c) {
            auto &x = *static_cast<Ctx *>(c);
            if (x.capture) *x.output = stopOutputCapture();
            if (x.programThread) eco_set_output_stream(nullptr);
        };
        hooks.newThread = options.programThread;
        hooks.honourExitMajorGc = false;   // as before: ECO_GC_EXIT_MAJOR is for executables

        const eco::ProgramResult pr = eco::runProgram(hooks);
        // No compile thread works after this; the engine is destroyed with `linked`, after the heap is gone.
        linked.finishForExit();
        {
            const eco::jit::LazyTotals totals = linked.lazyTotals();
            result.tierOn = totals.tierPolicy != 0;
            result.tierPublished = totals.tierPublished;
        }
        if (pr.status != eco::ProgramStatus::Ran) {
            result.errorMessage = pr.status == eco::ProgramStatus::StackMapFailed
                                      ? "the JIT's stack maps are incomplete"
                                      : "JIT invocation failed";
            return result;
        }
#ifdef ECO_RUN_TIER_TESTING
        // Every program run to main with tiering forced must have run tier-1 code.
        {
            bool exempt = false;
            const std::string failed = eco::jit::tierTestCheck(&exempt);
            if (exempt)
                std::fprintf(stderr, "EcoRunner: tier test: no eligible unit\n");
            if (!failed.empty()) {
                result.errorMessage = failed;
                return result;
            }
        }
#endif
        result.success = true;
        result.returnValue = pr.mainValue;
        result.exitCode = pr.exitCode;
        return result;
    }

    // Does `EcoRunner::runFile` for `filePath` with `options`.
    RunResult runFile(const std::string& filePath, const Options& options) {
        auto fileOrErr = llvm::MemoryBuffer::getFile(filePath);
        if (!fileOrErr) {
            RunResult result;
            result.errorMessage = "Cannot open file: " + filePath;
            return result;
        }

        return run((*fileOrErr)->getBuffer().str(), options);
    }

private:
    std::string flags_;        // ECO_RUNNER_FLAGS, read once
    std::string flagsError_;   // its error, or empty
};



//===----------------------------------------------------------------------===//
// EcoRunner Public Interface
//===----------------------------------------------------------------------===//

EcoRunner::EcoRunner() : impl_(std::make_unique<Impl>()) {}

EcoRunner::EcoRunner(const Options& options)
    : impl_(std::make_unique<Impl>()), options_(options) {}

EcoRunner::~EcoRunner() = default;

EcoRunner::EcoRunner(EcoRunner&&) noexcept = default;
EcoRunner& EcoRunner::operator=(EcoRunner&&) noexcept = default;

void EcoRunner::reset() {
    // Pass a configuration: without one the allocator keeps the current one. The helper jitter is not used here.
    uint32_t jitter = 0;
    const Elm::HeapConfig cfg = Elm::Allocator::environmentConfig(Elm::HeapConfig(), jitter);
    Elm::AllocatorTestAccess::reset(Elm::Allocator::instance(), &cfg);
}

RunResult EcoRunner::run(const std::string& source) {
    return impl_->run(source, options_);
}

RunResult EcoRunner::runFile(const std::string& filePath) {
    return impl_->runFile(filePath, options_);
}

} // namespace eco
