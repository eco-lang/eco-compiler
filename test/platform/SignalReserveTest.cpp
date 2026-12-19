// Unit tests for the reserved-signal table, `eco_signal_reserve` and its helpers
// (runtime/src/platform/SignalReserve.{hpp,cpp}; plans/eco-run-tiering-04-mutator-signals.md, T1).
//
// A reservation cannot be released, so each case runs in a spawned child (the PlatformServices
// isolated suite) and starts with nothing reserved. The cases run on Linux; elsewhere there are no
// real-time signals and the one case checks that the functions say so.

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

std::atomic<int> g_hits{0};
void countingHandler(int, siginfo_t *, void *) { g_hits.fetch_add(1); }

// Installs `countingHandler` for `signo` with the flags SYS_013 gives a reserved signal's handler.
void installCounting(int signo) {
    struct sigaction sa {};
    sa.sa_sigaction = &countingHandler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = eco::platform::kSampleSignalFlags;
    TEST_ASSERT(::sigaction(signo, &sa, nullptr) == 0);
}

struct sigaction actionOf(int signo) {
    struct sigaction sa {};
    TEST_ASSERT(::sigaction(signo, nullptr, &sa) == 0);
    return sa;
}

// SR-1: the sampler's signal can be reserved under this C library, once and again, and only a
// real-time signal can.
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
    // Reserving installs nothing.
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

// SR-2: a signal somebody handles is refused; an ignored one is reserved and stays ignored.
void testBusyAndIgnored() {
    const int handled = kSampleSignal + 1, ignored = kSampleSignal + 2;
    TEST_ASSERT(ignored <= SIGRTMAX);
    installCounting(handled);
    TEST_ASSERT(eco_signal_reserve(handled) == EBUSY);
    TEST_ASSERT(eco_signal_reserved(handled) == 0);
    // A plain handler (no SA_SIGINFO) is refused as well.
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

// SR-3: addReservedSignals adds exactly the reserved signals and keeps what the set held.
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

// SR-4: before an exec every reserved signal is set to be ignored, which discards an instance that
// is pending for the calling thread; after a failed exec the handlers are back.
void testIgnoreForExecAndRestore() {
    TEST_ASSERT(eco_signal_reserve(kSampleSignal) == 0);
    TEST_ASSERT(eco_signal_reserve(kSampleSignal + 2) == 0);
    installCounting(kSampleSignal);
    // kSampleSignal + 2 keeps its default action; kSampleSignal + 1 is handled but not reserved.
    installCounting(kSampleSignal + 1);

    sigset_t block, old, pending;
    sigemptyset(&block);
    sigaddset(&block, kSampleSignal);
    TEST_ASSERT(pthread_sigmask(SIG_BLOCK, &block, &old) == 0);
    g_hits.store(0);
    TEST_ASSERT(::raise(kSampleSignal) == 0);
    sigemptyset(&pending);
    TEST_ASSERT(sigpending(&pending) == 0);
    TEST_ASSERT(sigismember(&pending, kSampleSignal) == 1);   // the control: an instance is pending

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
    TEST_ASSERT(sigismember(&pending, kSampleSignal) == 0);   // discarded

    eco::platform::restoreReservedSignalsAfterFailedExec(saved);
    {
        const struct sigaction back = actionOf(kSampleSignal);
        TEST_ASSERT((back.sa_flags & SA_SIGINFO) && back.sa_sigaction == &countingHandler);
        TEST_ASSERT(back.sa_flags & SA_RESTART);
        TEST_ASSERT(back.sa_flags & SA_ONSTACK);
    }
    TEST_ASSERT(actionOf(kSampleSignal + 2).sa_handler == SIG_DFL);
    TEST_ASSERT(pthread_sigmask(SIG_SETMASK, &old, nullptr) == 0);
    TEST_ASSERT(g_hits.load() == 0);   // nothing was left to deliver
    TEST_ASSERT(::raise(kSampleSignal) == 0);
    TEST_ASSERT(g_hits.load() == 1);   // and the restored handler works

}

#else

// SR-0: without real-time signals nothing can be reserved.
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
