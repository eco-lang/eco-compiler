// The start sequence of an Elm program, `eco::runProgram`, and the two parts of process setup. The header says
// what each host passes and in which order the steps run; invariant HEAP_104 (`ProgramStartOrder`) states the
// order as a rule.
//
// The GC-statistics handlers and the SIGPIPE setting came here unchanged from `codegen/eco_entry.cpp`, which used
// to be the only host that installed them.

#include "ProgramStart.hpp"

#include "../allocator/Allocator.hpp"
#include "../allocator/GCStats.hpp"
#include "../allocator/P1Census.hpp"
#include "../allocator/RuntimeExports.h"

#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <mutex>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <process.h>   // _beginthreadex
#include <io.h>        // _write, _fileno
// Windows has no SIGBUS, SIGQUIT or SIGPIPE. The statistics handlers use the
// CRT's `signal` for the six signals it has, and a console control handler for
// Ctrl+C, Ctrl+Break, console close, logoff and shutdown.
#else
#include <pthread.h>
#include <unistd.h>
#endif

namespace {

// ============================================================================
// GC statistics at exit
// ============================================================================
//
// The statistics are printed once per process, by whichever of the exit paths
// gets there first: the `atexit` handler, a signal handler, or on Windows the
// console control handler.
//
// The signal path is not async-signal-safe. Printing writes to `std::cout` and
// `Elm::Allocator::getCombinedStats` takes the allocator's mutex, so a signal
// raised while the interrupted thread holds that mutex or is inside the stream
// can deadlock or crash in the handler.
#if ENABLE_GC_STATS
// Whether the statistics have been printed, or are being printed, already.
std::atomic<bool> g_stats_printed{false};

// Prints the combined GC statistics to stdout, headed by a line on stderr that
// names `reason`, unless they have already been printed in this process.
//
// The stderr line is written with a single `write` call, so it appears even if
// the process dies while the statistics are printed. The C++ and C stream
// buffers are flushed afterwards, since a caller may terminate the process
// next.
void printGCStatsOnce(const char *reason) {
    if (g_stats_printed.exchange(true)) return;
    {
        char buf[128];
        int n = std::snprintf(buf, sizeof(buf),
                              "\n[gc-stats] %s — printing GC statistics\n",
                              reason);
        if (n > 0) {
#if defined(_WIN32)
            ::_write(::_fileno(stderr), buf, static_cast<unsigned int>(n));
#else
            ::write(STDERR_FILENO, buf, static_cast<size_t>(n));
#endif
        }
    }
    Elm::Allocator::instance().getCombinedStats().print();
    // `std::cout` buffers separately from `stdout`, even with `stdout`
    // unbuffered, and a re-raised signal would discard what it holds.
    std::cout.flush();
    std::fflush(stdout);
    std::fflush(stderr);
}

// Prints the GC statistics at a normal process exit, after making the
// figures final.
//
// It runs on the thread that called `exit`, or that returned from `main`.
// When that thread still has a heap (a program that called `exit` from Elm
// code) and `ECO_GC_EXIT_MAJOR` starts with `1`, it first runs a major
// collection, as `runProgram` does when `main` returns. It then finishes the
// calling thread's last tenure job and waits for posted GC helper jobs, so
// that their work is counted. The signal handler does none of this.
void atexitPrintStats() {
    if (const char *exit_major = std::getenv("ECO_GC_EXIT_MAJOR");
        exit_major && exit_major[0] == '1' &&
        Elm::Allocator::instance().getCurrentThreadHeap() != nullptr) {
        Elm::Allocator::instance().majorGC();
    }
    Elm::Allocator::instance().finishTenureForExit();
    Elm::Allocator::instance().drainHelperWork();
    printGCStatsOnce("normal exit");
}

// Prints the GC statistics, and in census builds the P1 census report, then
// restores the default action for `sig` and raises it again, so that the
// process ends as it would have without this handler.
//
// It is not async-signal-safe; see the section comment above.
void signalPrintStats(int sig) {
    std::signal(sig, SIG_DFL);
    const char *name = "signal";
    switch (sig) {
        case SIGABRT: name = "SIGABRT"; break;
        case SIGSEGV: name = "SIGSEGV"; break;
        case SIGFPE:  name = "SIGFPE";  break;
        case SIGILL:  name = "SIGILL";  break;
        case SIGINT:  name = "SIGINT";  break;
        case SIGTERM: name = "SIGTERM"; break;
#if !defined(_WIN32)
        case SIGBUS:  name = "SIGBUS";  break;
        case SIGQUIT: name = "SIGQUIT"; break;
        case SIGPIPE: name = "SIGPIPE"; break;
#endif
    }
    printGCStatsOnce(name);
#if P1_CENSUS_COMPILED
    Elm::p1::reportNow();
#endif
    std::raise(sig);
}

#if defined(_WIN32)
// Prints the GC statistics for a console control event (Ctrl+C, Ctrl+Break,
// console close, logoff or shutdown), naming the event, and returns `FALSE`
// so that the next handler in the chain decides what happens next.
BOOL WINAPI consoleCtrlHandler(DWORD ctrlType) {
    const char* name = "console-ctrl";
    switch (ctrlType) {
        case CTRL_C_EVENT:        name = "CTRL_C_EVENT";        break;
        case CTRL_BREAK_EVENT:    name = "CTRL_BREAK_EVENT";    break;
        case CTRL_CLOSE_EVENT:    name = "CTRL_CLOSE_EVENT";    break;
        case CTRL_LOGOFF_EVENT:   name = "CTRL_LOGOFF_EVENT";   break;
        case CTRL_SHUTDOWN_EVENT: name = "CTRL_SHUTDOWN_EVENT"; break;
    }
    printGCStatsOnce(name);
    return FALSE;
}
#endif

// Installs the handlers that print the GC statistics: `atexitPrintStats` for a
// normal exit, and `signalPrintStats` for SIGABRT, SIGSEGV, SIGFPE, SIGILL,
// SIGINT and SIGTERM, plus SIGBUS and SIGQUIT outside Windows. On Windows it
// also installs `consoleCtrlHandler`. Does nothing without `ENABLE_GC_STATS`.
void installStatsHandlers() {
    std::atexit(atexitPrintStats);

#if !defined(_WIN32)
    // SIGPIPE is left out: `installSigpipeIgnore` ignores it.
    struct sigaction sa{};
    sa.sa_handler = signalPrintStats;
    sigemptyset(&sa.sa_mask);
    // No SA_RESETHAND: the handler restores SIG_DFL itself.
    sa.sa_flags = SA_NODEFER;
    int signals[] = {
        SIGABRT, SIGSEGV, SIGBUS, SIGFPE, SIGILL,
        SIGINT, SIGTERM, SIGQUIT
    };
    for (int s : signals) {
        sigaction(s, &sa, nullptr);
    }
#else
    int signals[] = { SIGABRT, SIGSEGV, SIGFPE, SIGILL, SIGINT, SIGTERM };
    for (int s : signals) {
        std::signal(s, signalPrintStats);
    }
    SetConsoleCtrlHandler(consoleCtrlHandler, TRUE);
#endif
}
#else
// Does nothing: this build has no GC statistics to print.
void installStatsHandlers() {}
#endif

// Sets SIGPIPE to be ignored, outside Windows, so that a write to a pipe whose
// reader has gone fails with `EPIPE`, which the kernel's IO functions report
// as an error to the program, instead of killing the process. Windows has no
// SIGPIPE, so there it does nothing.
void installSigpipeIgnore() {
#if !defined(_WIN32)
    std::signal(SIGPIPE, SIG_IGN);
#endif
}

// ============================================================================
// The run
// ============================================================================

// Whether `ECO_GC_EXIT_MAJOR` asks for a major collection after `main`.
bool exitMajorRequested() {
    const char *v = std::getenv("ECO_GC_EXIT_MAJOR");
    return v && v[0] == '1';
}

/**
 * One run's hooks and its result, shared with the program thread. The thread is joined before `result` is read.
 */
struct RunState {
    const eco::ProgramHooks *hooks;
    eco::ProgramResult result;
};

// Sets the calling thread's GC stack walk floor (HEAP_101) for its lifetime and clears it on every way out, a C++
// exception from the program included.
struct StackWalkFloorScope {
    Elm::ThreadLocalHeap *heap;
    StackWalkFloorScope(Elm::ThreadLocalHeap *h, uintptr_t floor) : heap(h) { heap->setStackWalkFloor(floor); }
    ~StackWalkFloorScope() { heap->setStackWalkFloor(0); }
    StackWalkFloorScope(const StackWalkFloorScope &) = delete;
    StackWalkFloorScope &operator=(const StackWalkFloorScope &) = delete;
};

// Calls `body(arg)` with the walk floor set (HEAP_101). The frames above this one are runOnThisThread, runProgram
// or the program thread's entry, and their callers: host code with no stack-map records. A frame-record walk stops
// at the first frame whose sp is above the marker; a walk that ends below it ended early, which is fatal. Both
// pieces of compiled code the start sequence calls run under it: `initGlobals` (which can make first calls into
// lazy units and so collect) and `main`. noinline keeps the marker in a frame of its own below the callers'; the
// guard's destructor runs after `body`, so the call is never a tail call.
#if defined(_MSC_VER)
__declspec(noinline)
#else
__attribute__((noinline))
#endif
void runWithWalkFloor(void (*body)(void *), void *arg) {
    volatile char marker = 0;
    StackWalkFloorScope floor(Elm::Allocator::instance().getCurrentThreadHeap(),
                              reinterpret_cast<uintptr_t>(&marker));
    body(arg);
    (void)marker;
}

// Runs the program's `initGlobals` hook under the walk floor.
void initGlobalsWithWalkFloor(const eco::ProgramHooks &h) {
    runWithWalkFloor([](void *p) { static_cast<const eco::ProgramHooks *>(p)->initGlobals(); },
                     const_cast<eco::ProgramHooks *>(&h));
}

// Calls the program's main under the walk floor and returns whether it was called (`callMain`'s result).
bool callMainWithWalkFloor(const eco::ProgramHooks &h, int64_t *mainValue) {
    struct Call {
        const eco::ProgramHooks *hooks;
        int64_t *mainValue;
        bool called;
    } call{&h, mainValue, false};
    runWithWalkFloor(
        [](void *p) {
            auto *c = static_cast<Call *>(p);
            c->called = c->hooks->callMain(c->hooks->context, c->mainValue);
        },
        &call);
    return call.called;
}

// Runs the sequence of `runProgram` on the calling thread, which becomes the mutator for the run, and records the
// outcome in `st.result`. Every path after `initThread` ends with `cleanupThread`. `callMain` is called exactly
// once, and the call is followed by more work, so it is never a tail call.
void runOnThisThread(RunState &st) {
    const eco::ProgramHooks &h = *st.hooks;
    auto &alloc = Elm::Allocator::instance();
    alloc.initialize();
    alloc.initThread();
    h.registerKernelGcRoots();
    // Before any compiled code runs, so no collection inside a compiled frame can see a missing map.
    if (!h.installStackMap(h.context)) {
        alloc.cleanupThread();
        st.result.status = eco::ProgramStatus::StackMapFailed;
        return;
    }
    if (h.initGlobals) initGlobalsWithWalkFloor(h);
    h.registerEffectManagers();
    // After everything that compiles or starts the runtime, just before main: the stdin-delay harness reads the
    // reset as "the program starts".
    eco_set_exit_code(0);
    if (h.beforeMain && !h.beforeMain(h.context)) {
        alloc.cleanupThread();
        st.result.status = eco::ProgramStatus::BeforeMainFailed;
        return;
    }
    int64_t mainValue = 0;
    const bool called = callMainWithWalkFloor(h, &mainValue);
    if (h.afterMain) h.afterMain(h.context);
    if (!called) {
        alloc.cleanupThread();
        st.result.status = eco::ProgramStatus::MainFailed;
        return;
    }
    // Changes the exit statistics (one more major collection, its pause and the residency it leaves), and
    // nothing the program computes.
    if (h.honourExitMajorGc && exitMajorRequested()) alloc.majorGC();
    alloc.cleanupThread();
    st.result.status = eco::ProgramStatus::Ran;
    st.result.mainValue = mainValue;
    // Read after the heap is destroyed, as the code the program recorded with eco_set_exit_code.
    st.result.exitCode = eco_get_exit_code();
}

// Runs `runOnThisThread` for the `RunState` that `arg` points to; the entry of the program thread.
void *threadEntry(void *arg) {
    runOnThisThread(*static_cast<RunState *>(arg));
    return nullptr;
}

} // namespace

namespace eco {

void initProgramProcess() {
    static std::once_flag once;
    std::call_once(once, [] {
        // Unbuffered, so output written before the process is killed, including statistics printed by a signal
        // handler, is not lost. setvbuf must precede any other operation on the stream.
        std::setvbuf(stdout, nullptr, _IONBF, 0);
        std::setvbuf(stderr, nullptr, _IONBF, 0);
        installSigpipeIgnore();
#if !defined(_WIN32)
        // Recorded before the program's thread starts, so no reader can race it.
        eco_set_process_main_thread(pthread_self());
#endif
    });
}

void installExitStatistics() {
    static std::once_flag once;
    std::call_once(once, [] { installStatsHandlers(); });
}

ProgramResult runProgram(const ProgramHooks &hooks) {
    RunState st{&hooks, {}};
    if (!hooks.registerKernelGcRoots || !hooks.installStackMap || !hooks.registerEffectManagers ||
        !hooks.callMain) {
        st.result.status = ProgramStatus::BadHooks;
        return st.result;
    }
    if (!hooks.newThread) {
        runOnThisThread(st);
        return st.result;
    }
#if defined(_WIN32)
    /**
     * Adapts `threadEntry` to the thread entry type `_beginthreadex` takes.
     */
    struct WinAdapter {
        // Runs `threadEntry(a)` with the entry signature `_beginthreadex` requires.
        static unsigned __stdcall run(void *a) {
            threadEntry(a);
            return 0;
        }
    };
    uintptr_t th = ::_beginthreadex(nullptr, static_cast<unsigned>(kProgramStackSize), &WinAdapter::run, &st, 0,
                                    nullptr);
    if (th == 0) {
        runOnThisThread(st);
    } else {
        ::WaitForSingleObject(reinterpret_cast<HANDLE>(th), INFINITE);
        ::CloseHandle(reinterpret_cast<HANDLE>(th));
        st.result.onNewThread = true;
    }
#else
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, kProgramStackSize);
    pthread_t thread;
    if (pthread_create(&thread, &attr, threadEntry, &st) != 0) {
        runOnThisThread(st);
    } else {
        pthread_join(thread, nullptr);
        st.result.onNewThread = true;
    }
    pthread_attr_destroy(&attr);
#endif
    return st.result;
}

} // namespace eco
