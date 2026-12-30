// The runtime can send a real-time signal, `eco::platform::kSampleSignal`, to the thread that runs the Elm program,
// and that thread may be in a blocking call at the time. Some of its calls have no retry of their own, because the
// library or the kernel is relied on to carry on after the handler returns. If that were not so, a program that was
// being signalled could sleep too briefly, lose output or misread the end of a child process, and nothing would point
// to the signal.
//
// The fixture is `Storm`. From its construction until it is stopped, a second thread sends the signal to the thread
// under test, aiming at 10,000 times a second. The handler only counts, and is installed with
// `eco::platform::kSampleSignalFlags`, which include `SA_RESTART`: the kernel then restarts some interrupted calls, but
// not all. The signal is directed at the thread under test alone, and the helper threads that the tests start block
// every signal that can be blocked.
//
// What the tests establish:
// - EA-1 is the control: the storm interrupts `nanosleep`, which `SA_RESTART` does not restart.
// - EA-2: `std::this_thread::sleep_for` lasts at least the time asked for.
// - EA-3: `wait_for` and `wait` of a condition variable, each with a predicate, return with the predicate true, and
//   `wait_for` reports that it is.
// - EA-4: `std::atomic::wait` returns with the value changed.
// - EA-5: 1 MiB written with `fwrite` to a pipe that is read slowly arrives complete and in order, and `fwrite`,
//   `fflush`, `ferror` and `fclose` report no error. This is done with an unbuffered stream and with a buffered one.
// - EA-6: 200 pairs of `posix_spawn` and `waitpid` succeed, and each child is seen to exit with status 0.
// - EA-7: 20 calls of `llvm::sys::ExecuteAndWait` each report the exit status of their child, and no error.
// EA-1 to EA-7 also check that at least one signal was sent and that as many were handled as were sent.
//
// Among what is not tested: the rate the storm reached, how long a call took beyond the time it needed, and, except in
// EA-1, that a signal arrived while the call was blocked. EA-5 does not check that any write was cut short. The
// runtime's own blocking calls are not made here. On systems other than Linux there are no tests.

#include "EintrAuditTest.hpp"

#include "../../runtime/src/platform/SignalReserve.hpp"
#include "../TestSuite.hpp"
#include "../allocator/TestHelpers.hpp"

#include <iostream>
#include <string>

#if defined(__linux__)

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Program.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#include <pthread.h>
#include <spawn.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

namespace {

/// The number of storm signals handled since the latest `Storm` was constructed.
std::atomic<uint64_t> g_handled{0};

/// Counts one signal in `g_handled`. This is the handler that `Storm` installs.
void stormHandler(int, siginfo_t *, void *) { g_handled.fetch_add(1, std::memory_order_relaxed); }

/// A stream of `eco::platform::kSampleSignal` sent to the thread that constructed it, from construction until `stop` or
/// destruction, whichever comes first.
///
/// It aims at one signal every 100 microseconds, and the first is sent at once. It cannot be copied or moved. Only one
/// may exist at a time, because the count of handled signals is shared by the whole process. The destructor stops the
/// stream and waits for the sending thread to end. The signal handler stays installed afterwards.
class Storm {
public:
    /// Installs the counting handler, sets the count of handled signals to 0 and starts the stream. The calling thread
    /// must not have the signal blocked. Throws if the handler cannot be installed.
    Storm() {
        struct sigaction sa {};
        sa.sa_sigaction = &stormHandler;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = eco::platform::kSampleSignalFlags;
        TEST_ASSERT(::sigaction(eco::platform::kSampleSignal, &sa, nullptr) == 0);
        g_handled.store(0);
        target_ = static_cast<pid_t>(::syscall(SYS_gettid));
        // A new thread inherits the signal mask, so the sender starts with every signal blocked.
        sigset_t all, old;
        sigfillset(&all);
        pthread_sigmask(SIG_SETMASK, &all, &old);
        sender_ = std::thread([this] { send(); });
        pthread_sigmask(SIG_SETMASK, &old, nullptr);
    }

    ~Storm() { stop(); }

    /// Ends the stream and returns how many signals were sent. Must be called on the thread that constructed the storm.
    /// Every signal sent has been handled when this returns. Another call returns the same number.
    uint64_t stop() {
        if (sender_.joinable()) {
            stop_.store(true);
            sender_.join();
            // A signal still pending for this thread is delivered before a system call it makes returns.
            (void)::syscall(SYS_gettid);
        }
        return sent_.load();
    }

    /// Returns how many of the signals have been handled so far. The number is final once `stop` has returned.
    uint64_t handled() const { return g_handled.load(); }

private:
    /// Sends the signals until `stop_` is set, and at least tries to send one. The sending thread runs this.
    void send() {
        const pid_t pid = ::getpid();
        struct timespec next {};
        clock_gettime(CLOCK_MONOTONIC, &next);
        do {
            // A signal that could not be sent is not counted. EAGAIN, for one, means that the kernel could not queue
            // the signal.
            if (::syscall(SYS_tgkill, pid, target_, eco::platform::kSampleSignal) == 0)
                sent_.fetch_add(1, std::memory_order_relaxed);
            next.tv_nsec += 100000;
            if (next.tv_nsec >= 1000000000) {
                next.tv_nsec -= 1000000000;
                ++next.tv_sec;
            }
            // A sender that fell behind does not send a burst to catch up.
            struct timespec now {};
            clock_gettime(CLOCK_MONOTONIC, &now);
            if (now.tv_sec > next.tv_sec || (now.tv_sec == next.tv_sec && now.tv_nsec > next.tv_nsec)) next = now;
            clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, nullptr);
        } while (!stop_.load());
    }

    pid_t target_ = 0; ///< The kernel's thread id of the thread to signal.
    std::thread sender_;
    std::atomic<bool> stop_{false};
    std::atomic<uint64_t> sent_{0}; ///< Counts only the signals that the kernel accepted.
};

/// Stops `storm`, prints its counts after the label `what`, and checks that at least one signal was sent and that as
/// many were handled as were sent. Throws if not. Must be called on the thread that constructed `storm`.
void finish(Storm &storm, const char *what) {
    const uint64_t sent = storm.stop();
    const uint64_t handled = storm.handled();
    std::cout << "  " << what << ": sent=" << sent << " handled=" << handled << std::endl;
    TEST_ASSERT(sent >= 1);
    if (handled != sent)
        TEST_FAIL(std::string(what) + ": sent " + std::to_string(sent) + ", handled " + std::to_string(handled));
}

/// The clock that measures how long a sleep lasted. It is never set back, so a change of the system time does not
/// matter.
using Clock = std::chrono::steady_clock;

/// Checks that the storm interrupts a blocking call: `nanosleep`, called again and again, at some point fails with
/// `EINTR`. If it never did, the test would not end by itself.
void testStormInterruptsNanosleep() {
    Storm storm;
    uint64_t tries = 0;
    for (;;) {
        ++tries;
        struct timespec ts {0, 50 * 1000 * 1000};
        if (::nanosleep(&ts, nullptr) == -1 && errno == EINTR) break;
    }
    std::cout << "  nanosleep interrupted at try " << tries << std::endl;
    finish(storm, "nanosleep");
}

/// Checks that `std::this_thread::sleep_for`, asked for 50 ms, does not return sooner.
void testSleepFor() {
    Storm storm;
    const auto t0 = Clock::now();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    const auto slept = Clock::now() - t0;
    if (slept < std::chrono::milliseconds(50))
        TEST_FAIL("sleep_for(50 ms) returned after " +
                  std::to_string(std::chrono::duration_cast<std::chrono::microseconds>(slept).count()) + " us");
    finish(storm, "sleep_for");
}

/// Checks that a condition variable wait with a predicate returns with the predicate true, first for `wait_for`, which
/// must also return true, and then for `wait`. Another thread makes the predicate true after 50 ms.
void testConditionVariable() {
    Storm storm;
    std::mutex m;
    std::condition_variable cv;
    bool ready = false;
    std::thread setter([&] {
        sigset_t all;
        sigfillset(&all);
        pthread_sigmask(SIG_SETMASK, &all, nullptr);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        { std::lock_guard<std::mutex> lk(m); ready = true; }
        cv.notify_one();
    });
    bool got = false, readyAtReturn = false;
    {
        std::unique_lock<std::mutex> lk(m);
        // The timeout is not what is tested, so it is far longer than even a loaded machine needs.
        got = cv.wait_for(lk, std::chrono::hours(1), [&] { return ready; });
        readyAtReturn = ready;
    }
    setter.join();
    TEST_ASSERT(got);
    TEST_ASSERT(readyAtReturn);
    // The same again, with the wait that has no timeout.
    ready = false;
    std::thread setter2([&] {
        sigset_t all;
        sigfillset(&all);
        pthread_sigmask(SIG_SETMASK, &all, nullptr);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        { std::lock_guard<std::mutex> lk(m); ready = true; }
        cv.notify_one();
    });
    {
        std::unique_lock<std::mutex> lk(m);
        cv.wait(lk, [&] { return ready; });
        readyAtReturn = ready;
    }
    setter2.join();
    TEST_ASSERT(readyAtReturn);
    finish(storm, "condition_variable");
}

/// Checks that `std::atomic::wait` returns with the value changed. Another thread changes it after 50 ms.
void testAtomicWait() {
    Storm storm;
    std::atomic<int> value{0};
    std::thread setter([&] {
        sigset_t all;
        sigfillset(&all);
        pthread_sigmask(SIG_SETMASK, &all, nullptr);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        value.store(1);
        value.notify_all();
    });
    value.wait(0);
    const int seen = value.load();
    setter.join();
    TEST_ASSERT(seen == 1);
    finish(storm, "atomic::wait");
}

/// Checks that 1 MiB written with `fwrite` under a storm reaches the other end of a pipe complete and in order, and
/// that `fwrite`, `fflush`, `ferror` and `fclose` report no error. The stream has no buffer if `unbuffered` is true,
/// and its default buffer otherwise.
///
/// The reader takes at most 4096 bytes at a time and pauses for 1 ms after each read, so that the pipe fills up and the
/// writer blocks. A `write` interrupted after part of its data was taken returns a short count even with `SA_RESTART`,
/// and stdio must then write the rest.
void stdioToSlowPipe(bool unbuffered) {
    int fds[2];
    TEST_ASSERT(::pipe(fds) == 0);
    constexpr size_t kTotal = 1 << 20;
    std::string got;
    got.reserve(kTotal);
    std::thread reader([&] {
        sigset_t all;
        sigfillset(&all);
        pthread_sigmask(SIG_SETMASK, &all, nullptr);
        char buf[4096];
        for (;;) {
            const ssize_t n = ::read(fds[0], buf, sizeof buf);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            got.append(buf, static_cast<size_t>(n));
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });
    std::string data(kTotal, '\0');
    for (size_t i = 0; i < kTotal; ++i) data[i] = static_cast<char>('a' + (i * 7 + i / 4096) % 26);
    size_t wrote = 0;
    int err = 0, flushRc = 0, closeRc = 0;
    uint64_t sent = 0, handled = 0;
    bool opened = false;
    {
        Storm storm;
        FILE *out = ::fdopen(fds[1], "w");
        opened = out != nullptr;
        if (opened) {
            if (unbuffered) std::setvbuf(out, nullptr, _IONBF, 0);
            // The largest piece is more than a pipe holds by default (64 KiB), so writing it has to block part way.
            const size_t sizes[] = {1, 7, 100, 4096, 65536, 200000};
            size_t at = 0, k = 0;
            while (at < kTotal) {
                const size_t n = std::min(sizes[k++ % 6], kTotal - at);
                wrote += std::fwrite(data.data() + at, 1, n, out);
                at += n;
            }
            flushRc = std::fflush(out);
            err = std::ferror(out);
            closeRc = std::fclose(out);
        } else {
            ::close(fds[1]);
        }
        sent = storm.stop();
        handled = storm.handled();
    }
    // The checks come after the join, because a failed check throws, and destroying a thread that has not been joined
    // would end the process.
    reader.join();
    ::close(fds[0]);
    std::cout << "  fwrite (" << (unbuffered ? "unbuffered" : "buffered") << "): sent=" << sent
              << " handled=" << handled << std::endl;
    TEST_ASSERT(opened);
    TEST_ASSERT(sent >= 1 && handled == sent);
    TEST_ASSERT(wrote == kTotal);
    TEST_ASSERT(flushRc == 0);
    TEST_ASSERT(err == 0);
    TEST_ASSERT(closeRc == 0);
    if (got.size() != kTotal)
        TEST_FAIL("the reader got " + std::to_string(got.size()) + " of " + std::to_string(kTotal) + " bytes");
    TEST_ASSERT(got == data);
}

/// Runs `stdioToSlowPipe` with an unbuffered stream, as `eco::initProgramProcess` makes stdout and stderr, and then
/// with a buffered one.
void testStdioSlowPipe() {
    stdioToSlowPipe(true);
    stdioToSlowPipe(false);
}

/// Checks that `posix_spawn` starts `/bin/true` 200 times, and that one `waitpid` for each child returns it with exit
/// status 0. There is deliberately no loop for `EINTR`: `SA_RESTART` is relied on to restart `waitpid`.
void testPosixSpawn() {
    Storm storm;
    for (int i = 0; i < 200; ++i) {
        char a0[] = "true";
        char *argv[] = {a0, nullptr};
        pid_t pid = -1;
        const int rc = ::posix_spawn(&pid, "/bin/true", nullptr, nullptr, argv, environ);
        if (rc != 0) TEST_FAIL("posix_spawn " + std::to_string(i) + ": " + std::strerror(rc));
        int status = -1;
        const pid_t w = ::waitpid(pid, &status, 0);
        if (w != pid) TEST_FAIL("waitpid " + std::to_string(i) + ": " + std::strerror(errno));
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
            TEST_FAIL("child " + std::to_string(i) + " ended with status " + std::to_string(status));
    }
    finish(storm, "posix_spawn");
}

/// Checks that `llvm::sys::ExecuteAndWait` with no timeout returns the exit status of its child, 7, and reports no
/// error, 20 times over. Each child sleeps for 0.3 s first, so that the wait blocks. The native compiler driver runs
/// clang and the linker with this function.
void testExecuteAndWait() {
    Storm storm;
    for (int i = 0; i < 20; ++i) {
        std::string err;
        bool failed = false;
        const llvm::StringRef args[] = {"sh", "-c", "sleep 0.3; exit 7"};
        const int rc = llvm::sys::ExecuteAndWait("/bin/sh", args, std::nullopt, {}, 0, 0, &err, &failed);
        if (rc != 7 || failed || !err.empty())
            TEST_FAIL("ExecuteAndWait " + std::to_string(i) + " returned " + std::to_string(rc) + " (" + err + ")");
    }
    finish(storm, "ExecuteAndWait");
}

}  // namespace

void registerEintrAuditTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite) {
    suite.add(Testing::TestCase("eintr-audit/EA-1 control: the storm interrupts nanosleep", testStormInterruptsNanosleep));
    suite.add(Testing::TestCase("eintr-audit/EA-2 sleep_for sleeps its whole time", testSleepFor));
    suite.add(Testing::TestCase("eintr-audit/EA-3 condition variable waits", testConditionVariable));
    suite.add(Testing::TestCase("eintr-audit/EA-4 atomic wait", testAtomicWait));
    suite.add(Testing::TestCase("eintr-audit/EA-5 stdio to a slow pipe loses nothing", testStdioSlowPipe));
    suite.add(Testing::TestCase("eintr-audit/EA-6 posix_spawn and waitpid", testPosixSpawn));
    suite.add(Testing::TestCase("eintr-audit/EA-7 llvm ExecuteAndWait", testExecuteAndWait));
}

#else  // !__linux__

void registerEintrAuditTests(IsolatedTestRunner::IsolatedTestCaseSuite&) {}

#endif
