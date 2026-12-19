// Pins of the C and C++ library behaviour that the audit of the mutator's blocking calls relies on
// (plans/eco-run-tiering-04-mutator-signals.md, tests T6 and T7; invariant SYS_013).
//
// The tiering sampler signals the program thread with a real-time signal whose handler is installed
// with SA_SIGINFO | SA_RESTART | SA_ONSTACK. The audit classes some of the calls that thread makes
// as safe because a library loops for it: `sleep_for`, condition variables, `atomic::wait`, stdio
// output after a short write, `posix_spawn` and `waitpid`, and LLVM's `ExecuteAndWait` (clang and
// the linker of `eco make`). Each case here makes such a call while a second thread sends the
// signal to the calling thread 10,000 times a second, with the handler installed as the sampler's
// is, and checks that the call did all of its work.
//
// The storm is the subject, not a measurement: no case asserts a rate or an upper bound on time.
// EA-1 is the control that shows the storm interrupts a call that nothing restarts.
// Each case runs in a spawned child (the PlatformServices isolated suite). Linux only.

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

std::atomic<uint64_t> g_handled{0};
void stormHandler(int, siginfo_t *, void *) { g_handled.fetch_add(1, std::memory_order_relaxed); }

/**
 * Signals the thread that constructs it with the sampler's signal, 10,000 times a second, from
 * construction to destruction. The handler only counts.
 */
class Storm {
public:
    Storm() {
        struct sigaction sa {};
        sa.sa_sigaction = &stormHandler;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = eco::platform::kSampleSignalFlags;
        TEST_ASSERT(::sigaction(eco::platform::kSampleSignal, &sa, nullptr) == 0);
        g_handled.store(0);
        target_ = static_cast<pid_t>(::syscall(SYS_gettid));
        // The sender takes no asynchronous signal itself: it starts with every signal blocked.
        sigset_t all, old;
        sigfillset(&all);
        pthread_sigmask(SIG_SETMASK, &all, &old);
        sender_ = std::thread([this] { send(); });
        pthread_sigmask(SIG_SETMASK, &old, nullptr);
    }

    ~Storm() { stop(); }

    // Ends the storm and returns how many signals were sent. Every one of them has been handled
    // when this returns: the sender has ended, and a signal pending for this thread is delivered
    // before a system call it makes returns.
    uint64_t stop() {
        if (sender_.joinable()) {
            stop_.store(true);
            sender_.join();
            (void)::syscall(SYS_gettid);
        }
        return sent_.load();
    }

    uint64_t handled() const { return g_handled.load(); }

private:
    void send() {
        const pid_t pid = ::getpid();
        struct timespec next {};
        clock_gettime(CLOCK_MONOTONIC, &next);
        do {
            // EAGAIN (the queue of pending real-time signals is full) only means the target is
            // behind; that instance is not counted.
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

    pid_t target_ = 0;
    std::thread sender_;
    std::atomic<bool> stop_{false};
    std::atomic<uint64_t> sent_{0};
};

// Ends `storm` and checks that it reached the thread: every signal sent was handled.
void finish(Storm &storm, const char *what) {
    const uint64_t sent = storm.stop();
    const uint64_t handled = storm.handled();
    std::cout << "  " << what << ": sent=" << sent << " handled=" << handled << std::endl;
    TEST_ASSERT(sent >= 1);
    if (handled != sent)
        TEST_FAIL(std::string(what) + ": sent " + std::to_string(sent) + ", handled " + std::to_string(handled));
}

using Clock = std::chrono::steady_clock;

// EA-1 (control): the storm reaches a blocking call. `nanosleep` is never restarted, so under the
// storm it returns EINTR; the loop ends at the first one, however long that takes.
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

// EA-2: `std::this_thread::sleep_for` sleeps its whole time (rows M3 and M4 of the audit).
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

// EA-3: a condition variable wait with a predicate returns once, when the predicate holds (M1, M2).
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
        // The timeout is far beyond anything a loaded machine needs: it is not what is tested.
        got = cv.wait_for(lk, std::chrono::hours(1), [&] { return ready; });
        readyAtReturn = ready;
    }
    setter.join();
    TEST_ASSERT(got);
    TEST_ASSERT(readyAtReturn);
    // And the untimed form.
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

// EA-4: `std::atomic::wait` returns only after the value changed (M3).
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

// EA-5: stdio delivers every byte to a pipe whose reader is slow, in order, with no error
// (M18, M26). The stream is unbuffered, as `initProgramProcess` makes stdout and stderr, and then
// buffered: a write interrupted after part of it was taken returns a short count even with
// SA_RESTART, and stdio must go on with the rest.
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
            // In pieces of several sizes, as a program's prints are; the large ones exceed the pipe's buffer.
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
    // The checks come after the join: a failed check throws.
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

void testStdioSlowPipe() {
    stdioToSlowPipe(true);
    stdioToSlowPipe(false);
}

// EA-6: `posix_spawn` and a plain `waitpid` (no EINTR loop: SA_RESTART restarts it) succeed (M12).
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

// EA-7: `llvm::sys::ExecuteAndWait` with no timeout waits for its child and reports its exit
// code (M17: `eco make` runs clang and the linker this way on the program thread).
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
