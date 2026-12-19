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

#if ECO_SIGNAL_STORM_HOOK
#include "SignalReserve.hpp"
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/syscall.h>
#include <time.h>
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

// ============================================================================
// The signal storm (test hook)
// ============================================================================

#if ECO_SIGNAL_STORM_HOOK

// Signals the current run's mutator has handled, and signals sent to it.
std::atomic<uint64_t> g_stormHandled{0};
std::atomic<uint64_t> g_stormSent{0};
// Whether a storm is running whose report line has not been written.
std::atomic<bool> g_stormReportOwed{false};
// `<dir>/storm.txt` of the current run, or empty for no report.
char g_stormReportPath[4096];

// The storm's handler: it counts, as the sampler's handler stores a sample, and touches nothing else.
void stormHandler(int, siginfo_t *, void *) {
    g_stormHandled.fetch_add(1, std::memory_order_relaxed);
}

// Appends one line for this process to the report file, with a single write so that lines of
// concurrent processes never mix. `counts` is false for a run that was not stormed. The line is
// cut at 4 KiB, command line included.
void writeStormReport(bool counts) {
    if (g_stormReportPath[0] == '\0') return;
    char line[4096];
    int n = counts ? std::snprintf(line, sizeof line, "%ld sent=%llu handled=%llu argv=", static_cast<long>(::getpid()),
                                   static_cast<unsigned long long>(g_stormSent.load()),
                                   static_cast<unsigned long long>(g_stormHandled.load()))
                   : std::snprintf(line, sizeof line, "%ld skipped argv=", static_cast<long>(::getpid()));
    if (n < 0) return;
    // The command line names the program: arguments are separated by a NUL in /proc.
    if (int fd = ::open("/proc/self/cmdline", O_RDONLY | O_CLOEXEC); fd >= 0) {
        ssize_t got;
        do {
            got = ::read(fd, line + n, sizeof line - static_cast<size_t>(n) - 1);
        } while (got < 0 && errno == EINTR);
        ::close(fd);
        for (ssize_t i = 0; i < got; ++i) {
            char &c = line[n + i];
            if (c == '\0' || c == '\n') c = ' ';
        }
        if (got > 0) n += static_cast<int>(got);
        while (n > 0 && line[n - 1] == ' ') --n;
    }
    line[n++] = '\n';
    const int fd = ::open(g_stormReportPath, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return;
    // Under RLIMIT_FSIZE (a test of the host's own handling of it) a write past the limit raises
    // SIGXFSZ, whose default action ends the process. The report is not the program's write, so
    // that instance is taken here and the line is lost instead.
    sigset_t xfsz, old;
    sigemptyset(&xfsz);
    sigaddset(&xfsz, SIGXFSZ);
    pthread_sigmask(SIG_BLOCK, &xfsz, &old);
    ssize_t w;
    do {
        w = ::write(fd, line, static_cast<size_t>(n));
    } while (w < 0 && errno == EINTR);
    if (w < 0 && errno == EFBIG && !sigismember(&old, SIGXFSZ)) {
        const struct timespec zero {0, 0};
        (void)sigtimedwait(&xfsz, nullptr, &zero);   // a zero timeout never sleeps, so never EINTR
    }
    pthread_sigmask(SIG_SETMASK, &old, nullptr);
    ::close(fd);
}

// Writes the report of a storm that is still running when the process exits (a program that calls exit).
void stormReportAtExit() {
    if (g_stormReportOwed.exchange(false)) writeStormReport(true);
}

/**
 * One run's storm: armed on the mutator thread when it is constructed, ended when it is destroyed.
 * Does nothing unless `ECO_TEST_SIGNAL_STORM_HZ` asks for a storm.
 */
class SignalStormScope {
public:
    SignalStormScope() { arm(); }

    // Ends the storm before the mutator thread can end, so no signal is sent to a thread id that
    // has been given to another thread. Every signal sent has been handled when the line is
    // written: the sender has ended, and a signal pending for this thread is delivered before a
    // system call it makes returns.
    ~SignalStormScope() {
        if (!running_) return;
        stop_.store(true);
        pthread_join(sender_, nullptr);
        (void)::syscall(SYS_gettid);
        if (g_stormReportOwed.exchange(false)) writeStormReport(true);
    }

    SignalStormScope(const SignalStormScope &) = delete;
    SignalStormScope &operator=(const SignalStormScope &) = delete;

private:
    // Starts the storm when the environment asks for one; a run that cannot be stormed says so in the report.
    void arm() {
        const char *hzText = std::getenv("ECO_TEST_SIGNAL_STORM_HZ");
        if (!hzText || !*hzText) return;
        char *end = nullptr;
        const long hz = std::strtol(hzText, &end, 10);
        if (*end != '\0' || hz < 1 || hz > 100000) return;
        periodNs_ = 1000000000L / hz;

        g_stormReportPath[0] = '\0';
        if (const char *dir = std::getenv("ECO_TEST_SIGNAL_STORM_REPORT"); dir && *dir)
            std::snprintf(g_stormReportPath, sizeof g_stormReportPath, "%s/storm.txt", dir);

        // An in-process host runs many programs: the handler found may be the storm's own, from an
        // earlier run. Any other handler owns the signal, and this run is left alone.
        const int sig = eco::platform::kSampleSignal;
        struct sigaction cur {};
        if (::sigaction(sig, nullptr, &cur) != 0) return writeStormReport(false);
        const bool own = (cur.sa_flags & SA_SIGINFO) && cur.sa_sigaction == &stormHandler;
        if (!own) {
            // eco_signal_reserve accepts a signal that is already reserved whatever its action is,
            // so a handler somebody else installed since then is looked for here.
            if (cur.sa_handler != SIG_DFL && cur.sa_handler != SIG_IGN) return writeStormReport(false);
            if (eco_signal_reserve(sig) != 0) return writeStormReport(false);
            struct sigaction sa {};
            sa.sa_sigaction = &stormHandler;
            sigemptyset(&sa.sa_mask);
            sa.sa_flags = eco::platform::kSampleSignalFlags;
            if (::sigaction(sig, &sa, nullptr) != 0) return writeStormReport(false);
        }
        static std::once_flag atExitOnce;
        std::call_once(atExitOnce, [] { std::atexit(stormReportAtExit); });

        g_stormHandled.store(0);
        g_stormSent.store(0);
        stop_.store(false);
        target_ = static_cast<pid_t>(::syscall(SYS_gettid));
        // The sender starts with every signal blocked, so it takes no asynchronous signal itself.
        sigset_t all, old;
        sigfillset(&all);
        pthread_sigmask(SIG_SETMASK, &all, &old);
        const int rc = pthread_create(&sender_, nullptr, &SignalStormScope::sendEntry, this);
        pthread_sigmask(SIG_SETMASK, &old, nullptr);
        if (rc != 0) return writeStormReport(false);
        running_ = true;
        g_stormReportOwed.store(true);
    }

    static void *sendEntry(void *self) {
        static_cast<SignalStormScope *>(self)->send();
        return nullptr;
    }

    // Sends at least one signal, then one each period on an absolute schedule until told to stop.
    void send() {
        const pid_t pid = ::getpid();
        struct timespec next {};
        clock_gettime(CLOCK_MONOTONIC, &next);
        do {
            // EAGAIN means the queue of pending real-time signals is full: that instance is not counted.
            if (::syscall(SYS_tgkill, pid, target_, eco::platform::kSampleSignal) == 0)
                g_stormSent.fetch_add(1, std::memory_order_relaxed);
            next.tv_nsec += periodNs_;
            while (next.tv_nsec >= 1000000000L) {
                next.tv_nsec -= 1000000000L;
                ++next.tv_sec;
            }
            // A sender that fell behind does not send a burst to catch up.
            struct timespec now {};
            clock_gettime(CLOCK_MONOTONIC, &now);
            if (now.tv_sec > next.tv_sec || (now.tv_sec == next.tv_sec && now.tv_nsec > next.tv_nsec)) next = now;
            clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, nullptr);
        } while (!stop_.load());
    }

    bool running_ = false;
    long periodNs_ = 0;
    pid_t target_ = 0;
    pthread_t sender_{};
    std::atomic<bool> stop_{false};
};

#else

// Builds without the hook have no storm.
struct SignalStormScope {};

#endif // ECO_SIGNAL_STORM_HOOK

// Runs the sequence of `runProgram` on the calling thread, which becomes the mutator for the run, and records the
// outcome in `st.result`. Every path after `initThread` ends with `cleanupThread`. `callMain` is called exactly
// once, and the call is followed by more work, so it is never a tail call.
void runOnThisThread(RunState &st) {
    const eco::ProgramHooks &h = *st.hooks;
    auto &alloc = Elm::Allocator::instance();
    alloc.initialize();
    alloc.initThread();
    // Test hook: signals this thread from here until the function returns (ECO_TEST_SIGNAL_STORM_HZ).
    [[maybe_unused]] SignalStormScope storm;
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

#if ECO_SIGNAL_STORM_HOOK
uint64_t testSignalStormHandled() { return g_stormHandled.load(std::memory_order_relaxed); }
#endif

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
