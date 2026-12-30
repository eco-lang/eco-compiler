//===- EcoRunner.cpp - In-process execution engine for Eco MLIR -----------===//
//===----------------------------------------------------------------------===//

#include "EcoRunner.hpp"
#ifdef ECO_RUN_TIER_TESTING
#include "EcoTierTesting.h"
#endif

#include <cassert>

#include "llvm/Support/MemoryBuffer.h"

// The kernels' hooks for registering their garbage collector roots. Outside Windows they are weak, so that a binary
// without the kernel that defines one still links, and the address is then null.
//
// On Windows clang-cl turns a weak function declaration into a COMDAT weak external, and /WHOLEARCHIVE then reports
// a duplicate for every translation unit that declares it, so these are plain declarations there. Each then needs a
// definition. For `Eco_Kernel_Order_register_gc_roots`, eco_order_weak_stub_win32.cpp has a fallback. The other has
// none, so something linked in must define it.
#if defined(_WIN32)
extern "C" void Eco_Kernel_register_all_gc_roots();
extern "C" void Eco_Kernel_Order_register_gc_roots();
#else
extern "C" __attribute__((weak)) void Eco_Kernel_register_all_gc_roots();
extern "C" __attribute__((weak)) void Eco_Kernel_Order_register_gc_roots();
#endif

/// Registers the kernels' garbage collector roots, by calling those of the two hooks that are linked in.
///
/// The hook for all roots calls the Order hook itself, so with both linked the Order hook runs twice. That is harmless,
/// because it does nothing at present. The call here covers a binary that has only the Order hook.
static void registerKernelRootsForRunner() {
    if (Eco_Kernel_register_all_gc_roots)   // always true on Windows, where the declaration is not weak
        Eco_Kernel_register_all_gc_roots();
    if (Eco_Kernel_Order_register_gc_roots)
        Eco_Kernel_Order_register_gc_roots();
}

#include "EcoProgramLoader.h"

namespace eco { void linkEcoGCStrategy(); }
/// An object that exists only for its constructor's call to `eco::linkEcoGCStrategy`. The reference makes the linker
/// include the file that registers Eco's garbage collection strategy with LLVM, even from a static library.
static struct EcoGCStrategyLinker {
    /// Calls `eco::linkEcoGCStrategy`.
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

/// The thread's captured text. It is the thread's print destination while it captures.
thread_local std::ostringstream tl_capture_buffer;
/// Whether the thread has called `startOutputCapture` and not yet `stopOutputCapture`.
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

/// The part of an `EcoRunner` that needs MLIR and LLVM, kept out of the header so that its users need not include them.
///
/// It keeps the flags that `ECO_RUNNER_FLAGS` held when it was made. The runner's options are passed to each run.
class EcoRunner::Impl {
public:
    /// Reads and checks `ECO_RUNNER_FLAGS`, and except on Windows sets SIGPIPE to be ignored.
    ///
    /// An error in the flags is kept for `run` to report.
    Impl() {
        if (const char *f = std::getenv("ECO_RUNNER_FLAGS"))
            flags_ = f;
        eco::jit::LoadOptions probe;
        std::string error;
        if (!eco::jit::applyLoadFlags(flags_, probe, error))
            flagsError_ = "ECO_RUNNER_FLAGS: " + error;
#if !defined(_WIN32)
        // A write to a closed pipe must fail with EPIPE, for the code that made it to handle, not end the process.
        std::signal(SIGPIPE, SIG_IGN);
#endif
    }

    ~Impl() = default;

    /// Does the work of `EcoRunner::run` with `options`.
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
        // An LLVM fatal error on a compile thread must not call `exit`, which would run the exit handlers there. These
        // handlers end the process without it, or, for some work that the program is not waiting for, stop only the
        // thread.
        eco::jit::installDefaultFatalHandlers("EcoRunner: ");
        std::string error;
        eco::jit::applyLoadFlags(flags_, lo, error);   // cannot fail: the constructor checked the flags
#ifdef ECO_RUN_TIER_TESTING
        // Test variables control which units tier and when, so that a test can be sure that tier-1 code ran.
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

        /// What the hooks below share. The pointers refer to objects that last until `runProgram` has returned.
        struct Ctx {
            eco::jit::LinkedProgram *linked;
            bool capture;
            bool programThread;
            void *callerStream;     ///< The calling thread's print destination; null for stderr.
            std::string *output;
        } ctx{&linked, options.captureOutput, options.programThread, eco_get_output_stream(), &result.output};

        eco::ProgramHooks hooks;
        hooks.context = &ctx;
        hooks.registerKernelGcRoots = &registerKernelRootsForRunner;
        // Nothing is installed here. The engine adds the stack maps of each object as it links it, and this checks
        // them.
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
        hooks.honourExitMajorGc = false;   // so `ECO_GC_EXIT_MAJOR` adds no major collection to a run

        const eco::ProgramResult pr = eco::runProgram(hooks);
        // The engine's background work ends here, so the totals are final. The engine itself is destroyed with
        // `linked`, after the heap, which can refer to the program's code and data.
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

    /// Does the work of `EcoRunner::runFile` with `options`.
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
    std::string flags_;        ///< The value of `ECO_RUNNER_FLAGS`, or empty.
    std::string flagsError_;   ///< The message for an invalid `flags_`, or empty.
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
    // Without a configuration the allocator would keep its current one.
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
