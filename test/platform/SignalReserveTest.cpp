// The runtime reserves some real-time signals for itself. An Elm program must not be able to take one over, and
// one that arrives during an exec must not end the new image. Both depend on the record of reserved signals, and
// the second also on the functions that ignore those signals for an `exec`. A fault in either could go unnoticed
// until a signal arrived at the wrong moment or a program asked for a reserved one. These tests check the functions
// of `SignalReserve.hpp` directly.
//
// A reservation cannot be released, and some cases change signal actions, so each case runs in a process of its own
// and starts with nothing reserved. The signals reserved are `kSampleSignal`, the one two above it, and the two ends
// of the range `SIGRTMIN` to `SIGRTMAX`.
//
// What the cases establish, by the number in their names:
// - SR-1: `kSampleSignal` is 61, lies in the C library's real-time range, and can be reserved twice, after
//   which it still has its default action. The numbers tried outside that range, `SIGUSR1` and `SIGPROF` among
//   them, give `EINVAL`.
// - SR-2: a signal with a handler gives `EBUSY`, whether or not the handler was installed with `SA_SIGINFO`. An
//   ignored signal is reserved and stays ignored.
// - SR-3: `addReservedSignals` adds the reserved signals and no others, and keeps what the set held.
// - SR-4: `ignoreReservedSignalsForExec` ignores two reserved signals, leaves a third, unreserved one alone, and
//   discards a pending instance. `restoreReservedSignalsAfterFailedExec` puts the old actions back.
// - SR-0: built only where the target is not Linux, in place of the others. Reserving gives `ENOSYS`, and the
//   signal is not reported as reserved.
//
// Among what is not tested: a real `exec`, signals sent from another thread or process, an instance pending for
// the process or for another thread, calls made from several threads at once, and more reserved signals than one
// `ReservedExecState` holds.

#include "SignalReserveTest.hpp"

#include "../../runtime/src/platform/SignalReserve.hpp"
#include "../TestSuite.hpp"
#include "../allocator/TestHelpers.hpp"

#include <atomic>
#include <cerrno>
#include <csignal>
#include <iostream>
#include <string>

#if !defined(_WIN32)
#include <pthread.h>
#include <unistd.h>
#endif

namespace {

#if defined(__linux__)

using eco::platform::kSampleSignal;

/// The number of times `countingHandler` has run.
std::atomic<int> g_hits{0};

/// Counts one delivery in `g_hits`.
void countingHandler(int, siginfo_t *, void *) { g_hits.fetch_add(1); }

/// Installs `countingHandler` for `signo` with `kSampleSignalFlags`, the flags meant for the handler of a reserved
/// signal. Fails the test if the action cannot be set.
void installCounting(int signo) {
    struct sigaction sa {};
    sa.sa_sigaction = &countingHandler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = eco::platform::kSampleSignalFlags;
    TEST_ASSERT(::sigaction(signo, &sa, nullptr) == 0);
}

/// Returns the current action of `signo` without changing it. Fails the test if it cannot be read.
struct sigaction actionOf(int signo) {
    struct sigaction sa {};
    TEST_ASSERT(::sigaction(signo, nullptr, &sa) == 0);
    return sa;
}

/// Checks that `kSampleSignal` is in the C library's real-time range, that reserving it succeeds a first and a
/// second time, and that the signal below it stays unreserved. Also checks that ordinary signals, the numbers just
/// outside the range, and 0, -1 and 1000 are refused with `EINVAL`, and that four of these are reported as not
/// reserved.
void testReserveAndQuery() {
    std::cout << "  SIGRTMIN=" << SIGRTMIN << " SIGRTMAX=" << SIGRTMAX << " kSampleSignal=" << kSampleSignal
              << std::endl;
    TEST_ASSERT(kSampleSignal == 61);
    TEST_ASSERT(kSampleSignal >= SIGRTMIN && kSampleSignal <= SIGRTMAX);
    TEST_ASSERT(eco_signal_reserved(kSampleSignal) == 0);
    TEST_ASSERT(eco_signal_reserve(kSampleSignal) == 0);
    TEST_ASSERT(eco_signal_reserved(kSampleSignal) == 1);
    TEST_ASSERT(eco_signal_reserved(kSampleSignal - 1) == 0);
    TEST_ASSERT(eco_signal_reserve(kSampleSignal) == 0);
    TEST_ASSERT(eco_signal_reserved(kSampleSignal) == 1);
    // Reserving installs no handler.
    TEST_ASSERT(actionOf(kSampleSignal).sa_handler == SIG_DFL);

    TEST_ASSERT(eco_signal_reserve(SIGUSR1) == EINVAL);
    TEST_ASSERT(eco_signal_reserve(SIGPROF) == EINVAL);
    TEST_ASSERT(eco_signal_reserve(SIGRTMIN - 1) == EINVAL);
    TEST_ASSERT(eco_signal_reserve(SIGRTMAX + 1) == EINVAL);
    TEST_ASSERT(eco_signal_reserve(0) == EINVAL);
    TEST_ASSERT(eco_signal_reserve(-1) == EINVAL);
    TEST_ASSERT(eco_signal_reserve(1000) == EINVAL);
    TEST_ASSERT(eco_signal_reserved(SIGUSR1) == 0);
    TEST_ASSERT(eco_signal_reserved(0) == 0);
    TEST_ASSERT(eco_signal_reserved(-1) == 0);
    TEST_ASSERT(eco_signal_reserved(1000) == 0);
}

/// Checks that a signal with a handler is refused with `EBUSY` and stays unreserved, that a handler
/// installed without `SA_SIGINFO` is refused too, and that an ignored signal is reserved and stays ignored.
void testBusyAndIgnored() {
    const int handled = kSampleSignal + 1, ignored = kSampleSignal + 2;
    TEST_ASSERT(ignored <= SIGRTMAX);
    installCounting(handled);
    TEST_ASSERT(eco_signal_reserve(handled) == EBUSY);
    TEST_ASSERT(eco_signal_reserved(handled) == 0);
    // A handler installed without `SA_SIGINFO` is set through the other member, `sa_handler`.
    struct sigaction plain {};
    plain.sa_handler = [](int) {};
    sigemptyset(&plain.sa_mask);
    TEST_ASSERT(::sigaction(handled, &plain, nullptr) == 0);
    TEST_ASSERT(eco_signal_reserve(handled) == EBUSY);

    struct sigaction ign {};
    ign.sa_handler = SIG_IGN;
    sigemptyset(&ign.sa_mask);
    TEST_ASSERT(::sigaction(ignored, &ign, nullptr) == 0);
    TEST_ASSERT(eco_signal_reserve(ignored) == 0);
    TEST_ASSERT(eco_signal_reserved(ignored) == 1);
    TEST_ASSERT(actionOf(ignored).sa_handler == SIG_IGN);
}

/// Checks every signal number from 1 to `SIGRTMAX` in a set that holds `SIGPIPE`, after `addReservedSignals` has run
/// with nothing reserved and again with four signals reserved, the two ends of the range among them.
void testAddReservedSignals() {
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGPIPE);
    eco::platform::addReservedSignals(set);
    for (int s = 1; s <= SIGRTMAX; ++s)
        TEST_ASSERT(sigismember(&set, s) == (s == SIGPIPE ? 1 : 0));

    TEST_ASSERT(eco_signal_reserve(kSampleSignal) == 0);
    TEST_ASSERT(eco_signal_reserve(kSampleSignal + 2) == 0);
    TEST_ASSERT(eco_signal_reserve(SIGRTMIN) == 0);
    TEST_ASSERT(eco_signal_reserve(SIGRTMAX) == 0);
    eco::platform::addReservedSignals(set);
    for (int s = 1; s <= SIGRTMAX; ++s) {
        const bool want = s == SIGPIPE || s == kSampleSignal || s == kSampleSignal + 2 || s == SIGRTMIN ||
                          s == SIGRTMAX;
        if (sigismember(&set, s) != (want ? 1 : 0))
            TEST_FAIL("signal " + std::to_string(s) + (want ? " is missing from" : " is wrongly in") + " the set");
    }
}

/// Checks that `ignoreReservedSignalsForExec` sets two reserved signals to be ignored, one with a handler and one
/// with its default action, leaves an unreserved signal's handler alone, and discards an instance pending for the
/// calling thread. Then checks that `restoreReservedSignalsAfterFailedExec` puts back both actions, with the
/// handler's flags, that unblocking the signal delivers nothing, and that the handler runs once for a signal raised
/// after that. No `exec` is made.
void testIgnoreForExecAndRestore() {
    TEST_ASSERT(eco_signal_reserve(kSampleSignal) == 0);
    TEST_ASSERT(eco_signal_reserve(kSampleSignal + 2) == 0);
    installCounting(kSampleSignal);
    // `kSampleSignal + 2` keeps its default action. `kSampleSignal + 1` has a handler but is not reserved.
    installCounting(kSampleSignal + 1);

    sigset_t block, old, pending;
    sigemptyset(&block);
    sigaddset(&block, kSampleSignal);
    TEST_ASSERT(pthread_sigmask(SIG_BLOCK, &block, &old) == 0);
    g_hits.store(0);
    TEST_ASSERT(::raise(kSampleSignal) == 0);
    sigemptyset(&pending);
    TEST_ASSERT(sigpending(&pending) == 0);
    TEST_ASSERT(sigismember(&pending, kSampleSignal) == 1);   // Else the check for a discard below proves nothing.

    eco::platform::ReservedExecState saved;
    eco::platform::ignoreReservedSignalsForExec(saved);
    TEST_ASSERT(saved.count == 2);
    TEST_ASSERT(actionOf(kSampleSignal).sa_handler == SIG_IGN);
    TEST_ASSERT(actionOf(kSampleSignal + 2).sa_handler == SIG_IGN);
    {
        const struct sigaction other = actionOf(kSampleSignal + 1);
        TEST_ASSERT((other.sa_flags & SA_SIGINFO) && other.sa_sigaction == &countingHandler);
    }
    sigemptyset(&pending);
    TEST_ASSERT(sigpending(&pending) == 0);
    TEST_ASSERT(sigismember(&pending, kSampleSignal) == 0);

    eco::platform::restoreReservedSignalsAfterFailedExec(saved);
    {
        const struct sigaction back = actionOf(kSampleSignal);
        TEST_ASSERT((back.sa_flags & SA_SIGINFO) && back.sa_sigaction == &countingHandler);
        TEST_ASSERT(back.sa_flags & SA_RESTART);
        TEST_ASSERT(back.sa_flags & SA_ONSTACK);
    }
    TEST_ASSERT(actionOf(kSampleSignal + 2).sa_handler == SIG_DFL);
    TEST_ASSERT(pthread_sigmask(SIG_SETMASK, &old, nullptr) == 0);
    TEST_ASSERT(g_hits.load() == 0);   // Unblocking the signal delivered nothing.
    TEST_ASSERT(::raise(kSampleSignal) == 0);
    TEST_ASSERT(g_hits.load() == 1);

}

#else

/// Checks that reserving `kSampleSignal` gives `ENOSYS` and that it is then reported as not reserved.
void testNoRealTimeSignals() {
    TEST_ASSERT(eco_signal_reserve(eco::platform::kSampleSignal) == ENOSYS);
    TEST_ASSERT(eco_signal_reserved(eco::platform::kSampleSignal) == 0);
}

#endif

}  // namespace

void registerSignalReserveTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite) {
#if defined(__linux__)
    suite.add(Testing::TestCase("signal-reserve/SR-1 reserve and query", testReserveAndQuery));
    suite.add(Testing::TestCase("signal-reserve/SR-2 a handled signal is busy, an ignored one is not",
                                testBusyAndIgnored));
    suite.add(Testing::TestCase("signal-reserve/SR-3 addReservedSignals", testAddReservedSignals));
    suite.add(Testing::TestCase("signal-reserve/SR-4 ignored for an exec, restored after a failed one",
                                testIgnoreForExecAndRestore));
#else
    suite.add(Testing::TestCase("signal-reserve/SR-0 no real-time signals here", testNoRealTimeSignals));
#endif
}
