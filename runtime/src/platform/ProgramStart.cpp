// How a program is run and what process setup does are described in the header. Most of this file is three pieces of
// machinery that the short start sequence, `runOnThisThread`, relies on or that surrounds it:
//
// - The exit handlers that print the GC statistics.
// - The walk floor, a stack address that tells the collector how far up the stack it has to look for compiled code.
// - The signal storm, which is compiled only with the test hooks and on Linux.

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
// The Windows C library has no SIGBUS, SIGQUIT or SIGPIPE. The statistics handlers use its `signal` for the six signals
// it has, and a console control handler for Ctrl+C, Ctrl+Break, console close, logoff and shutdown.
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
// The statistics are printed at most once per process, by whichever of the exit paths gets there first: the `atexit`
// handler, a signal handler, or on Windows the console control handler.
//
// The signal path is not async-signal-safe. Printing uses `std::cout`, and `Elm::Allocator::getCombinedStats` takes the
// allocator's mutex and reads live statistics. A signal that interrupted the allocator, the stream or the C library's
// memory allocation can therefore make the handler deadlock, crash or print inconsistent figures.
#if ENABLE_GC_STATS
/// Whether printing the statistics has begun in this process. It never goes back to false.
std::atomic<bool> g_stats_printed{false};

/// Prints the GC statistics of all heaps to stdout, after a line on stderr that names `reason`, unless printing them
/// has already begun in this process. `reason` must not be null.
///
/// The stderr line does not go through a stream, so it is out even if the process dies while the statistics are being
/// printed. The streams are flushed before returning, since the process may be about to end.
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
    // `std::cout` can hold output of its own, apart from `stdout`, if its synchronization with stdio was turned off.
    std::cout.flush();
    std::fflush(stdout);
    std::fflush(stderr);
}

/// Prints the GC statistics at an exit that runs `atexit` handlers, once the calling thread's figures are final.
///
/// It runs on the thread that called `exit` or returned from the process's `main`. If that thread still has a heap, as
/// when a program calls `exit`, and `ECO_GC_EXIT_MAJOR` starts with `1`, it runs a major collection first. It then
/// finishes the thread's last tenure job (the copying of survivors to the old generation, which can run beside the
/// program) and waits for the collector's helper jobs, so that their work is counted.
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

/// Restores the default action of `sig`, prints the GC statistics unless that has already begun, and raises `sig`
/// again, so that the process ends as that signal ends it by default. In a build with the survivor-write census
/// (`P1Census.hpp`) it also prints the census report, before it raises the signal.
///
/// Unlike `atexitPrintStats` it does nothing to make the figures final. It is not async-signal-safe, as described at
/// the head of this section.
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
/// Prints the GC statistics for console control event `ctrlType`, and returns `FALSE` so that the next handler decides
/// what happens to the process.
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

/// Installs the handlers that print the GC statistics when the process ends, as `installExitStatistics` describes. A
/// failure to install one is ignored.
void installStatsHandlers() {
    std::atexit(atexitPrintStats);

#if !defined(_WIN32)
    // SIGPIPE is left out, because `initProgramProcess` sets it to be ignored.
    struct sigaction sa{};
    sa.sa_handler = signalPrintStats;
    sigemptyset(&sa.sa_mask);
    // Without SA_NODEFER the signal would be blocked in its own handler, and the one it raises would have to wait.
    // SA_RESETHAND is not needed, because the handler restores the default action itself.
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
/// Does nothing, because this build has no GC statistics to print.
void installStatsHandlers() {}
#endif

/// Sets SIGPIPE to be ignored, so that a write to a pipe whose reader has gone fails with `EPIPE`, which the kernels
/// can report to the program, instead of ending the process. Does nothing on Windows, which has no SIGPIPE.
void installSigpipeIgnore() {
#if !defined(_WIN32)
    std::signal(SIGPIPE, SIG_IGN);
#endif
}

// ============================================================================
// The run
// ============================================================================

/// Returns whether the environment asks for a major collection after `main`: `ECO_GC_EXIT_MAJOR` starts with `1`.
bool exitMajorRequested() {
    const char *v = std::getenv("ECO_GC_EXIT_MAJOR");
    return v && v[0] == '1';
}

/// One run's hooks and its result, shared by `runProgram` and the thread that runs the program.
///
/// That thread writes the outcome to `result`, apart from `onNewThread`. `runProgram` keeps the state alive while
/// `runOnThisThread` runs, and reads what that wrote only after it has returned.
struct RunState {
    const eco::ProgramHooks *hooks;  ///< The caller's hooks, borrowed for the run. Not null.
    eco::ProgramResult result;
};

/// A period in which a heap has a stack walk floor, from construction to destruction.
///
/// `ThreadLocalHeap::setStackWalkFloor` says what a floor does. The destructor clears it, also when an exception
/// unwinds the stack, and does not restore a floor that was set before. A scope cannot be copied or moved.
struct StackWalkFloorScope {
    Elm::ThreadLocalHeap *heap;  ///< The heap whose floor is set. Not owned, not null, and must outlive the scope.
    /// Sets the floor of `h`, which must not be null, to the stack address `floor`.
    StackWalkFloorScope(Elm::ThreadLocalHeap *h, uintptr_t floor) : heap(h) { heap->setStackWalkFloor(floor); }
    ~StackWalkFloorScope() { heap->setStackWalkFloor(0); }
    StackWalkFloorScope(const StackWalkFloorScope &) = delete;
    StackWalkFloorScope &operator=(const StackWalkFloorScope &) = delete;
};

/// Calls `body(arg)` with the calling thread's stack walk floor set to this function's frame. The thread must have a
/// heap.
///
/// The frames above this one belong to the start sequence and the host. They hold no compiled Elm code, so the
/// collector's stack walk need not cover them. The floor lets a walk that is given it stop here. If such a walk ends
/// before it gets here, it may have missed compiled frames, and the process is aborted.
///
/// The function is kept from being inlined, so that `marker` lies in a frame below those of its callers. The call of
/// `body` cannot become a tail call, which would take that frame away, because the scope's destructor runs after it.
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

/// Calls `h.initGlobals`, which must not be null, under a walk floor. It is program code like `main`.
void initGlobalsWithWalkFloor(const eco::ProgramHooks &h) {
    runWithWalkFloor([](void *p) { static_cast<const eco::ProgramHooks *>(p)->initGlobals(); },
                     const_cast<eco::ProgramHooks *>(&h));
}

/// Calls `h.callMain` with `mainValue` under a walk floor, and returns what it returned.
bool callMainWithWalkFloor(const eco::ProgramHooks &h, int64_t *mainValue) {
    // What the captureless lambda below needs, passed through its one argument.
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

/// The signals handled since the last storm began.
std::atomic<uint64_t> g_stormHandled{0};
/// The signals sent since the last storm began. The sender counts one after sending it, so this can briefly be below
/// `g_stormHandled`.
std::atomic<uint64_t> g_stormSent{0};
/// Whether a storm has begun whose report has not been written. Whoever changes it to false writes the report.
std::atomic<bool> g_stormReportOwed{false};
/// The path of the report file as a NUL-terminated string, or an empty string for no report. Each run for which a
/// storm is asked sets it before its sender starts. A longer path is cut to fit.
char g_stormReportPath[4096];

/// Counts one signal. This is the storm's signal handler, and it does nothing else, so it is async-signal-safe and
/// leaves `errno` alone.
void stormHandler(int, siginfo_t *, void *) {
    g_stormHandled.fetch_add(1, std::memory_order_relaxed);
}

/// Appends one line for this process to the report file, if there is one. `counts` says whether the line gives the
/// counts, or says that the run was skipped.
///
/// The line is cut at 4 KiB, command line included, and written with a single appending `write`, so that processes that
/// share the file do not mix their lines. A failure loses the line and is not reported.
void writeStormReport(bool counts) {
    if (g_stormReportPath[0] == '\0') return;
    char line[4096];
    int n = counts ? std::snprintf(line, sizeof line, "%ld sent=%llu handled=%llu argv=", static_cast<long>(::getpid()),
                                   static_cast<unsigned long long>(g_stormSent.load()),
                                   static_cast<unsigned long long>(g_stormHandled.load()))
                   : std::snprintf(line, sizeof line, "%ld skipped argv=", static_cast<long>(::getpid()));
    if (n < 0) return;
    // Each argument in this file ends with a NUL.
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
    // If the process has a file size limit (RLIMIT_FSIZE), a write past it raises SIGXFSZ, whose default action ends
    // the process. The report must not do that to the program, so the signal is blocked during the write and the
    // instance it raised is then discarded. A caller that had it blocked already keeps the instance pending.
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

/// Writes the report of a storm that is still running when the process exits, as when a program calls `exit`. This is
/// an `atexit` handler.
void stormReportAtExit() {
    if (g_stormReportOwed.exchange(false)) writeStormReport(true);
}

/// The signal storm of one run, if the environment asks for one: a thread that keeps signalling the thread which
/// constructed the scope.
///
/// The storm begins at construction and ends at destruction, which must happen on the same thread. The destructor stops
/// the sending thread, waits for it to end, and writes the report. If no storm is asked for or it cannot be set up, the
/// scope holds nothing. A scope cannot be copied or moved. The signal's reservation and handler outlive it.
class SignalStormScope {
public:
    /// Begins the storm on the calling thread, as `arm` describes.
    SignalStormScope() { arm(); }

    // The sender is joined while the signalled thread still exists, so no signal can go to another thread that was
    // given its id. Once the sender has ended, the system call makes sure that the signals already sent are handled
    // before the report is written: an unblocked signal pending for this thread is delivered before a system call
    // returns.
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
    /// Starts the storm if `ECO_TEST_SIGNAL_STORM_HZ` asks for one. If it asks but the storm cannot be set up, writes a
    /// report line that says the run was skipped.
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

        // One process may run many programs, so the handler found may be the storm's own, from an earlier run. Any
        // other handler owns the signal, and then this run is left alone.
        const int sig = eco::platform::kSampleSignal;
        struct sigaction cur {};
        if (::sigaction(sig, nullptr, &cur) != 0) return writeStormReport(false);
        const bool own = (cur.sa_flags & SA_SIGINFO) && cur.sa_sigaction == &stormHandler;
        if (!own) {
            // `eco_signal_reserve` accepts a signal that is already reserved whatever its action, so a handler that
            // somebody installed since then has to be looked for here.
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
        // A new thread inherits the signal mask. The sender must not take signals meant for the rest of the process.
        sigset_t all, old;
        sigfillset(&all);
        pthread_sigmask(SIG_SETMASK, &all, &old);
        const int rc = pthread_create(&sender_, nullptr, &SignalStormScope::sendEntry, this);
        pthread_sigmask(SIG_SETMASK, &old, nullptr);
        if (rc != 0) return writeStormReport(false);
        running_ = true;
        g_stormReportOwed.store(true);
    }

    /// Runs `send` on the scope that `self` points to. This is the entry function of the sending thread.
    static void *sendEntry(void *self) {
        static_cast<SignalStormScope *>(self)->send();
        return nullptr;
    }

    /// Sends one signal at once, and then one each period until `stop_` is set. The times are absolute, so the time
    /// taken by a send does not add up. `stop_` is looked at once each period.
    void send() {
        const pid_t pid = ::getpid();
        struct timespec next {};
        clock_gettime(CLOCK_MONOTONIC, &next);
        do {
            // This fails with EAGAIN if the queue of pending real-time signals is full. That signal was not sent.
            if (::syscall(SYS_tgkill, pid, target_, eco::platform::kSampleSignal) == 0)
                g_stormSent.fetch_add(1, std::memory_order_relaxed);
            next.tv_nsec += periodNs_;
            while (next.tv_nsec >= 1000000000L) {
                next.tv_nsec -= 1000000000L;
                ++next.tv_sec;
            }
            // A sender that fell behind starts the schedule again from now, so that it sends no burst to catch up.
            struct timespec now {};
            clock_gettime(CLOCK_MONOTONIC, &now);
            if (now.tv_sec > next.tv_sec || (now.tv_sec == next.tv_sec && now.tv_nsec > next.tv_nsec)) next = now;
            clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, nullptr);
        } while (!stop_.load());
    }

    bool running_ = false;           ///< Whether `sender_` is a thread that has to be joined.
    long periodNs_ = 0;              ///< Nanoseconds from one signal to the next.
    pid_t target_ = 0;               ///< The kernel's thread id of the signalled thread.
    pthread_t sender_{};
    std::atomic<bool> stop_{false};  ///< Tells the sender to end.
};

#else

/// Stands in for the signal storm in a build without that hook, and does nothing.
struct SignalStormScope {};

#endif // ECO_SIGNAL_STORM_HOOK

/// Runs the steps that `eco::runProgram` lists on the calling thread, and writes the outcome to `st.result`, apart from
/// `onNewThread`. The required hooks must not be null.
///
/// Every return destroys the thread's heap. An exception that escapes does not.
void runOnThisThread(RunState &st) {
    const eco::ProgramHooks &h = *st.hooks;
    auto &alloc = Elm::Allocator::instance();
    alloc.initialize();
    alloc.initThread();
    // Declared here, so that a storm lasts until after the heap is destroyed.
    [[maybe_unused]] SignalStormScope storm;
    h.registerKernelGcRoots();
    // This must come before any compiled code runs, because a collection inside a compiled frame needs its map.
    if (!h.installStackMap(h.context)) {
        alloc.cleanupThread();
        st.result.status = eco::ProgramStatus::StackMapFailed;
        return;
    }
    if (h.initGlobals) initGlobalsWithWalkFloor(h);
    h.registerEffectManagers();
    // This comes after the preparation above, because another thread may poll the exit code and take the reset as the
    // sign that the program is about to start. The end-to-end tests that delay a program's input do so.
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
    // This is for the statistics, which gain one more major collection and show the memory still in use after it. It
    // changes nothing that the program computes.
    if (h.honourExitMajorGc && exitMajorRequested()) alloc.majorGC();
    alloc.cleanupThread();
    st.result.status = eco::ProgramStatus::Ran;
    st.result.mainValue = mainValue;
    st.result.exitCode = eco_get_exit_code();
}

/// Runs `runOnThisThread` for the `RunState` that `arg` points to, and returns null. This is the entry function of the
/// program's own thread.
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
        // Without buffers, output already written is not lost when the process is killed.
        std::setvbuf(stdout, nullptr, _IONBF, 0);
        std::setvbuf(stderr, nullptr, _IONBF, 0);
        installSigpipeIgnore();
#if !defined(_WIN32)
        // Recording is not synchronized with reading, so it is done before the program's thread starts.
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
    // Holds the entry function, because `_beginthreadex` needs another signature than `threadEntry` has.
    struct WinAdapter {
        /// Runs `threadEntry(a)` and returns 0.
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
