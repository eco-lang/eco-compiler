// Three ways in which `SignalService` could mishandle a process signal without an ordinary use of it showing the fault:
// a subscription that is never given back, a signal that goes to the wrong handler, and a program that takes a signal
// the runtime keeps for itself. The basic behaviour of the service is tested in EcoSystemCoreTest.cpp.
//
// These are the checks of the "signal" area of `eco-system-core-test`. A *subscription* installs the service's handler
// for a signal, and giving back the last one normally restores the disposition the handler replaced. A *listener* is a
// callback that holds one subscription. The listener used here does nothing.
//
// Two of the tests run their steps in a child scenario, a fresh process that prints one line of results for the
// parent to check: one lowers its own address space limit, and the other makes a reservation that lasts for the life
// of the process. The third runs in the test process.
//
// What the tests establish:
//   * When `addListener` throws `std::bad_alloc` because its listener list cannot grow, no subscription is left
//     behind: once every listener is removed, SIGUSR2 is ignored again, as it was at the start. The scenario reads
//     /proc/self/statm, so the test fails where that file does not exist.
//   * When `chainToPrevious` calls a previous handler that raises the same signal again, that handler runs once and
//     the second instance reaches the service's queue. Removing the listener puts the previous handler back.
//   * On Linux, a signal reserved with `eco_signal_reserve` is refused by `subscribe` and `addListener` and keeps its
//     default action, while SIGUSR1 and an unreserved real-time signal can still be subscribed to. Elsewhere this
//     test prints "skipped" and checks nothing.
//
// Among what is not tested: `addListener` when the pipe or the reader thread cannot be set up; and `chainToPrevious`
// with a `SA_SIGINFO` or `SA_RESETHAND` handler or with the default action.

#include "EcoSystemCoreTest.hpp"

#include "eco-system/ChildProcess/ChildProcess.hpp"
#include "eco-system/ChildProcess/ChildProcessManager.hpp"
#include "eco-system/Core/Core.hpp"
#include "eco-system/Core/SignalService.hpp"
#include "platform/SignalReserve.hpp"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <new>
#include <string>
#include <thread>
#include <vector>

#include <dirent.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace Eco::System;

namespace {

/// Returns the handler now installed for `signo`, or `SIG_DFL` or `SIG_IGN`. If the action cannot be read, returns a
/// null pointer.
void (*currentHandler(int signo))(int) {
    struct sigaction sa {};
    ::sigaction(signo, nullptr, &sa);
    return sa.sa_handler;
}

/// Returns whether `needle` occurs in `hay`.
bool contains(const std::string& hay, const std::string& needle) {
    return hay.find(needle) != std::string::npos;
}

// ---------------------------------------------------------------------------
// Running out of memory in addListener
// ---------------------------------------------------------------------------

/// Does nothing. It is the listener the tests add.
void noopListener(int, void*) {}

/// Returns the size of this process's address space in pages, from the first field of /proc/self/statm, or -1 if it
/// cannot be read.
long mappedPages() {
    FILE* f = std::fopen("/proc/self/statm", "r");
    if (!f) return -1;
    long pages = -1;
    if (std::fscanf(f, "%ld", &pages) != 1) pages = -1;
    std::fclose(f);
    return pages;
}

/// Makes `addListener` run out of memory while its listener list grows, then removes every listener and prints what is
/// left.
///
/// SIGUSR2 is ignored at the start. The printed line says whether `addListener` threw (`threw`), how many listeners
/// were added under the memory limit first (`extra`), the subscriptions and listeners held after that, whether SIGUSR2
/// is ignored again at the end (`restored`), and the subscriptions still held then (`left`). Returns 0 once that line
/// is printed, whatever it says, and 1 if the scenario could not be set up.
int scenarioAddListenerPushBackOom() {
    initCoreRuntime();
    auto& svc = SignalService::instance();
    struct sigaction ign {};
    ign.sa_handler = SIG_IGN;
    sigemptyset(&ign.sa_mask);
    ::sigaction(SIGUSR2, &ign, nullptr);

    // `addListener` doubles the list's capacity from 4, and this fresh process has no other listeners, so after this
    // many the list is full. The next one needs room for 65536 records of 32 bytes, which is 2 MiB.
    constexpr size_t kFill = 32768;
    std::vector<SignalService::ListenerId> ids;
    ids.reserve(kFill + 100000);   // so that `push_back` below does not allocate under the limit
    for (size_t i = 0; i < kFill; ++i) {
        auto id = svc.addListener(SIGUSR2, &noopListener, nullptr);
        if (id == 0) {
            std::printf("SIG-03 precondition: addListener %zu returned 0\n", i);
            return 1;
        }
        ids.push_back(id);
    }

    // Leaves 512 KiB of address space to map, too little for a new 2 MiB block. The limit is on the process itself, so
    // no replacement `operator new`, which would affect the whole test binary, is needed.
    struct rlimit saved {};
    if (::getrlimit(RLIMIT_AS, &saved) != 0) return 1;
    const long pages = mappedPages();
    if (pages <= 0) {
        std::printf("SIG-03 precondition: cannot read /proc/self/statm\n");
        return 1;
    }
    struct rlimit tight = saved;
    tight.rlim_cur = static_cast<rlim_t>(pages) * static_cast<rlim_t>(::sysconf(_SC_PAGESIZE)) + 512 * 1024;
    if (saved.rlim_max != RLIM_INFINITY && tight.rlim_cur > saved.rlim_max) tight.rlim_cur = saved.rlim_max;
    if (::setrlimit(RLIMIT_AS, &tight) != 0) {
        std::printf("SIG-03 precondition: setrlimit failed: %s\n", std::strerror(errno));
        return 1;
    }
    // The first call is expected to throw. The others are for an allocator that still had room for that growth.
    bool threw = false;
    size_t extra = 0;
    for (size_t i = 0; i < 100000; ++i) {
        try {
            auto id = svc.addListener(SIGUSR2, &noopListener, nullptr);
            if (id == 0) break;
            ids.push_back(id);
            ++extra;
        } catch (const std::bad_alloc&) {
            threw = true;
            break;
        }
    }
    ::setrlimit(RLIMIT_AS, &saved);

    const int subs = svc.subscribers(SIGUSR2);
    const int listeners = svc.listenerCount(SIGUSR2);
    // Newest first, so that each removal erases the last element and moves none.
    for (size_t i = ids.size(); i-- > 0;) svc.removeListener(ids[i]);
    const bool restored = currentHandler(SIGUSR2) == SIG_IGN;
    std::printf("SIG-03 threw=%d extra=%zu subscribers=%d listeners=%d restored=%d left=%d\n", threw ? 1 : 0,
                extra, subs, listeners, restored ? 1 : 0, svc.subscribers(SIGUSR2));
    std::fflush(stdout);
    return 0;
}

/// Checks that the out-of-memory scenario exits with 0, that `addListener` threw in it, and that SIGUSR2 was ignored
/// again after the last listener was removed.
///
/// A subscription taken before the failed growth and not given back would keep the service's handler installed. The
/// counts the scenario prints are not checked, only shown when a check fails.
void testAddListenerPushBackOom() {
    std::printf("signal/add-listener-push-back-throw-leaks-no-subscription\n");
    auto r = ChildScenario::runChildScenario("signal/add-listener-push-back-oom", {}, 60000);
    CHECK_MSG(r.ok(), r.describe() + "; stdout: " + r.out + "; stderr: " + r.err);
    if (!r.ok()) return;
    const size_t at = r.out.find("SIG-03 threw=");
    CHECK_MSG(at != std::string::npos, "stdout: " + r.out);
    if (at == std::string::npos) return;
    std::string line = r.out.substr(at, r.out.find('\n', at) - at);
    // Precondition: without the exception, the check below would say nothing about a failed `addListener`.
    CHECK_MSG(contains(line, "threw=1 "), line);
    if (!contains(line, "threw=1 ")) return;
    CHECK_MSG(contains(line, "restored=1"),
              "SIG-03 " + line + " (subscribers > listeners and SIG_IGN not restored = the subscription leaked)");
}

// ---------------------------------------------------------------------------
// A second instance of a signal while the previous handler runs
// ---------------------------------------------------------------------------

/// How many times `prevHandlerReraise` has run since the test last set it to 0.
std::atomic<int> g_reraiseHits{0};
/// Counts its calls, and on the first one raises SIGUSR2 again. This is the handler the service finds installed.
///
/// `chainToPrevious` calls it with SIGUSR2 blocked, so the second instance stays pending until the signal mask is
/// restored after the call, and then goes to whichever handler is installed.
extern "C" void prevHandlerReraise(int) {
    if (g_reraiseHits.fetch_add(1) == 0) ::raise(SIGUSR2);
}

/// Checks that a signal raised while `chainToPrevious` runs the previous handler goes to the service's queue: the
/// previous handler runs once and something is queued 20 ms later. Also checks that removing the listener puts the
/// previous handler back.
///
/// If the previous handler were installed again for the call, it would get the second instance too: it would run twice
/// and nothing would be queued.
///
/// The number of queued signals is only shown in the message, not checked. SIGUSR2 has its default action afterwards,
/// whatever it had before, unless the listener could not be added.
void testChainToPreviousSecondInstance() {
    std::printf("signal/chain-to-previous-queues-a-signal-arriving-in-the-window\n");
    auto& svc = SignalService::instance();
    int stray;
    while (svc.tryPop(stray)) {}

    struct sigaction prev {};
    prev.sa_handler = &prevHandlerReraise;
    sigemptyset(&prev.sa_mask);
    ::sigaction(SIGUSR2, &prev, nullptr);
    g_reraiseHits.store(0);
    auto lid = svc.addListener(SIGUSR2, &noopListener, nullptr);
    CHECK(lid != 0);
    if (lid == 0) return;

    svc.chainToPrevious(SIGUSR2);
    // `hasReady` does not read the pipe itself, so the service's reader thread needs time to queue the signal.
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const int hits = g_reraiseHits.load();
    const bool queued = svc.hasReady();
    int popped = 0;
    while (svc.tryPop(stray)) ++popped;
    svc.removeListener(lid);
    CHECK(currentHandler(SIGUSR2) == &prevHandlerReraise);

    struct sigaction dfl {};
    dfl.sa_handler = SIG_DFL;
    sigemptyset(&dfl.sa_mask);
    ::sigaction(SIGUSR2, &dfl, nullptr);

    const std::string how = "previous handler ran " + std::to_string(hits) + "x, Eco queue got " +
                            std::to_string(popped) + " (the second instance should go to Eco)";
    CHECK_MSG(hits >= 1, how);   // precondition: chaining ran the previous handler
    CHECK_MSG(hits == 1 && queued, "SIG-04 " + how);
}

// ---------------------------------------------------------------------------
// A reserved signal is refused
// ---------------------------------------------------------------------------

/// Reserves the sample signal, tries to subscribe and listen to it, then subscribes to two signals that are not
/// reserved, and prints the results on one line. Returns 0 whatever they are.
///
/// This must run in a child, because a reservation lasts for the life of the process.
int scenarioReservedRefused() {
    initCoreRuntime();
    auto& svc = SignalService::instance();
    const int sig = eco::platform::kSampleSignal;
    const int rc = eco_signal_reserve(sig);
    const bool subscribed = svc.subscribe(sig);
    const int subs = svc.subscribers(sig);
    const auto lid = svc.addListener(sig, &noopListener, nullptr);
    const bool stillDefault = currentHandler(sig) == SIG_DFL;
    // An ordinary signal, and a real-time one next to the reserved one.
    const bool usr1 = svc.subscribe(SIGUSR1);
    if (usr1) svc.unsubscribe(SIGUSR1);
    const bool other = svc.subscribe(sig - 1);
    if (other) svc.unsubscribe(sig - 1);
    std::printf("SIG-05 reserve=%d subscribed=%d subscribers=%d listener=%llu default=%d usr1=%d other=%d\n", rc,
                subscribed ? 1 : 0, subs, static_cast<unsigned long long>(lid), stillDefault ? 1 : 0,
                usr1 ? 1 : 0, other ? 1 : 0);
    std::fflush(stdout);
    return 0;
}

/// Checks the line the reserved-signal scenario prints: the reservation succeeded, `subscribe` and `addListener` both
/// refused the signal, no subscription is counted, its action is still the default one, and the other two signals were
/// accepted. On a platform other than Linux it prints that it is skipped.
void testReservedRefused() {
    std::printf("signal/reserved-refused\n");
#if defined(__linux__)
    auto r = ChildScenario::runChildScenario("signal/reserved-refused", {}, 60000);
    CHECK_MSG(r.ok(), "scenario: " + r.describe() + " " + r.err);
    CHECK_MSG(contains(r.out, "SIG-05 reserve=0 subscribed=0 subscribers=0 listener=0 default=1 usr1=1 other=1\n"),
              "SIG-05 " + r.out);
#else
    std::printf("  (skipped: no real-time signals on this platform)\n");
#endif
}

}  // namespace

void runSignalTests() {
    testAddListenerPushBackOom();
    testChainToPreviousSecondInstance();
    testReservedRefused();
}

void registerSignalScenarios() {
    ChildScenario::add("signal/add-listener-push-back-oom", scenarioAddListenerPushBackOom);
    ChildScenario::add("signal/reserved-refused", scenarioReservedRefused);
}
