// The collector hands page work to helper threads: it gives released old-generation memory back to the operating
// system late, and maps memory ahead of need. A race there would show only as rare corruption, and a decision that
// depended on how far a helper had got would make two runs of the same program collect differently. These tests look
// for both.
//
// Terms. An *extent* is a run of old-generation pages. One that was released and whose pages are not yet discarded is
// *Pending*; once a job to discard it has been posted it is *Posted*. A *sync point* is a call to
// `PageWork::syncPoint`, which posts jobs; the allocator makes one at the end of a GC pause. The *commit-ahead window*
// is the range above the old-generation bump pointer that is already mapped. The *mode* is `gc_thread_mode`: in mode 0
// there is no `PageWork` and released pages are discarded at once, in mode 1 (Sync) jobs run inline on the caller, and
// in mode 2 (Concurrent) on a worker thread.
//
// Fixture. The pool and the allocator are process-wide. `freshPool` and `closePool` first put the allocator in mode 0,
// so that it has no page work of its own (the default is mode 2), and then stop the pool. The `PageWork` tests run
// over `FakeOps`, which logs page operations on addresses that are never dereferenced. The allocator tests use the
// real heap, and most of them run `runModeWorkload` on it. Heap configurations are built in code: `initAllocator`
// installs the one it is given and applies neither `ECO_HEAP_CONFIG` nor the `ECO_GC_*` overrides to it, though
// `ECO_TEST_MINOR_THREADS` still changes the minor workers.
//
// What the tests establish:
//
// - Configuration: which helper settings `validate` refuses, what `applyGcThreadEnv` accepts, and that six JSON keys
//   reach their fields.
// - `GCHelperPool`: the thread a job runs on in each mode; FIFO order with one worker, with and without jitter; that
//   `drain` waits for every job; the stall counters; that a child process ends abnormally after posting a Done job or
//   configuring the pool twice with different values; and that a forked child can run jobs.
// - `PageWork`: cancelling a discard, ageing by sync points and by majors, the Pending cap, the three waits (for a
//   posted discard, an overlapping populate and a free job slot), `drainAll(true)`, the arithmetic of the window, and
//   that no window opens when the probe populate fails.
// - Allocator: the same workload gives the same counters in modes 1 and 2, and in mode 0 those counters or, if
//   `ModeRun::nowait` is not 0 for mode 1, a subset of them, with and without explicit releases; an explicit release
//   lowers the resident set; in one mode 1 run no two of the old-generation ranges committed overlap; and a child
//   process in which a heap owns a Pending extent ends abnormally.
// - Statistics: one minimum-mutator-utilisation figure computed by hand, with and without a helper stall.
//
// Tests that read GC statistics are empty unless `ENABLE_GC_STATS` is set, and each test that also needs Linux, a
// POSIX system or `ECO_HEAP_VALIDATE` says so. An empty test counts as passed.
//
// Among what is not tested: pinning a worker to a CPU, a commit of the window that fails, a discard that fails, the
// `PageWorkHooks`, and calling `noteNoWait` directly.

#include "GCHelperTest.hpp"

#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <algorithm>
#include <functional>
#include <cstring>
#include <deque>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <sys/mman.h>
#include <sys/wait.h>
#include <csignal>
#include <unistd.h>
#endif

#include "Allocator.hpp"
#include "GCHelperPool.hpp"
#include "HeapConfigJson.hpp"
#include "HeapHelpers.hpp"
#include "PageWork.hpp"
#include "TestHelpers.hpp"
#include "ThreadLocalHeap.hpp"

using namespace Elm;
using namespace Elm::TestHelpers;
using Elm::gc::GCHelperPool;
using Elm::gc::HelperClient;
using Elm::gc::HelperJob;
using Elm::gc::HelperMode;
using Elm::gc::PageWork;

namespace {

/// Returns a valid configuration for a small heap in `gc_thread_mode` `mode`, with `ahead` bytes of commit-ahead (0
/// turns it off).
///
/// In modes 1 and 2 a released extent is posted for discard once more than two sync points, or more than the default
/// number of majors, have passed.
HeapConfig modeConfig(uint32_t mode, size_t ahead = 0);

/// Resets the allocator to a mode 0 heap, which drains and destroys its page work, so that the pool can be stopped.
void quiesceAllocator() {
    initAllocator(modeConfig(0));
}

/// Stops the process's pool if it is configured, and configures it again with the given values and no CPU pinning.
///
/// The allocator is left in mode 0. The returned reference is to `GCHelperPool::instance()`, which is never destroyed.
/// The pool's statistics start at zero.
GCHelperPool& freshPool(HelperMode mode, unsigned threads = 1, unsigned jitter = 0) {
    quiesceAllocator();
    auto& pool = GCHelperPool::instance();
    if (pool.configured()) pool.shutdownForTesting();
    pool.configure(mode, threads, -1, jitter);
    return pool;
}

/// Puts the allocator in mode 0, waits for every job in the pool, and leaves the pool unconfigured.
void closePool() {
    quiesceAllocator();
    auto& pool = GCHelperPool::instance();
    if (pool.configured()) {
        pool.drain();
        pool.shutdownForTesting();
    }
}

/// A helper job that calls a function, counted in the statistics under `HelperClient::Test`.
///
/// As for any `HelperJob`, it must stay alive and unmoved from `post` until it is Done.
struct FnJob : HelperJob {
    std::function<void()> fn;
    /// Calls the function of `j`, which must be an `FnJob`.
    static void call(HelperJob* j) { static_cast<FnJob*>(j)->fn(); }
    /// Creates an Idle job that will call `f`.
    explicit FnJob(std::function<void()> f) : fn(std::move(f)) {
        run = &FnJob::call;
        client = HelperClient::Test;
    }
};

#if !defined(_WIN32)
/// Runs `body` in a forked child and returns whether the child was ended by a signal or exited with a non-zero status.
///
/// It does not show what ended the child: the child's stderr is discarded, so the message is not checked. `body` must
/// not throw, because nothing here catches the exception in the child. Waits for the child with no time limit.
bool childAborts(const std::function<void()>& body) {
    std::fflush(stdout);
    std::fflush(stderr);
    pid_t pid = fork();
    if (pid == 0) {
        FILE* devnull = std::freopen("/dev/null", "w", stderr);
        (void)devnull;
        body();
        _exit(0);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    return !(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}
#endif

/// Page operations that touch no memory: each call is logged, and discards or populates can be held at a gate.
///
/// `ops` returns the `PageOps` that call into this object, which must outlive every `PageWork` built from them.
/// Operations may run on a helper thread while the test's thread calls `open` or `count`.
struct FakeOps {
    /// The kind of a page operation.
    enum Op { Discard, Populate, Commit };
    /// One logged operation on the range `[p, p+n)`.
    struct Entry { Op op; char* p; size_t n; };
    /// Guards `log`. Also held to read the gate, and to change it once a job may be running.
    std::mutex m;
    std::vector<Entry> log;   ///< The operations logged so far; one held at the gate is not yet in it.
    std::condition_variable gate_cv;
    bool block_discard = false, block_populate = false;   ///< Whether such an operation waits at a shut gate.
    bool gate_open = true;
    bool populate_ok = true;       ///< What `populate` returns.
    std::atomic<int> entered{0};   ///< Operations begun, including those held at the gate.

    /// Counts an operation of kind `op` as begun, and if that kind is blocked waits until the gate is open.
    void hold(Op op) {
        std::unique_lock<std::mutex> lk(m);
        const bool blocked = (op == Discard && block_discard) ||
                             (op == Populate && block_populate);
        entered.fetch_add(1);
        if (blocked) gate_cv.wait(lk, [&] { return gate_open; });
    }
    /// Opens the gate and releases every operation held at it.
    void open() {
        std::lock_guard<std::mutex> lk(m);
        gate_open = true;
        gate_cv.notify_all();
    }
    /// Logs the operation `op` on `[p, p+n)`, after waiting at the gate if it must.
    void record(Op op, char* p, size_t n) {
        hold(op);
        std::lock_guard<std::mutex> lk(m);
        log.push_back({op, p, n});
    }
    /// Returns how many operations of kind `op` are logged: those starting at `p`, or all of them if `p` is null.
    size_t count(Op op, char* p = nullptr) {
        std::lock_guard<std::mutex> lk(m);
        size_t c = 0;
        for (auto& e : log) if (e.op == op && (p == nullptr || e.p == p)) ++c;
        return c;
    }
    /// Logs a discard on the `FakeOps` that `ctx` points to, and returns true.
    static bool discard(void* ctx, char* p, size_t n) {
        static_cast<FakeOps*>(ctx)->record(Discard, p, n);
        return true;
    }
    /// Logs a populate on the `FakeOps` that `ctx` points to, and returns its `populate_ok`.
    static bool populate(void* ctx, char* p, size_t n) {
        auto* f = static_cast<FakeOps*>(ctx);
        f->record(Populate, p, n);
        return f->populate_ok;
    }
    /// Logs a commit on the `FakeOps` that `ctx` points to, and returns true.
    static bool commit(void* ctx, char* p, size_t n) {
        static_cast<FakeOps*>(ctx)->record(Commit, p, n);
        return true;
    }
    /// Returns page operations that act on this object, and keep a pointer to it.
    gc::PageOps ops() {
        gc::PageOps o;
        o.discard = &discard;
        o.populate = &populate;
        o.commit = &commit;
        o.ctx = this;
        return o;
    }
};

/// Returns the start of the `k`th fake extent, `kExt` bytes after the one before it. The address is never dereferenced.
/// `X(0)` is a multiple of 2 MiB, and so is `X(k)` when `k` is a multiple of 4.
char* X(size_t k) { return reinterpret_cast<char*>(uintptr_t{0x100000000000ull} + k * (512 * 1024)); }
/// The size in bytes of one fake extent: 512 KiB, the distance between `X(k)` and `X(k + 1)`.
constexpr size_t kExt = 512 * 1024;

/// Returns a `PageWork` configuration with decommit on and no ageing by majors.
///
/// `delay` is in sync points, with `UINT32_MAX` for no ageing. `cap` limits the Pending bytes, and `ahead` is the size
/// of the commit-ahead window in bytes; 0 turns either off.
gc::PageWorkConfig pwConfig(uint32_t delay, size_t cap = 0, size_t ahead = 0) {
    gc::PageWorkConfig c;
    c.decommit = true;
    c.delay = delay;
    c.pending_cap = cap;
    c.ahead_bytes = ahead;
    return c;
}

/// Calls `f(pool, mode)` twice, with a fresh one-worker pool in Sync mode and then in Concurrent mode, closing the pool
/// after each call. If `f` throws, the pool is left as it is.
template <typename F>
void inBothModes(F&& f) {
    for (HelperMode m : {HelperMode::Sync, HelperMode::Concurrent}) {
        auto& pool = freshPool(m);
        f(pool, m);
        closePool();
    }
}

}  // namespace

// ============================================================================
// Configuration
// ============================================================================

/// Checks that `validate` accepts the default configuration and refuses five bad helper settings.
///
/// The settings are mode 3, 0 and 65 threads, CPU -2, and a commit-ahead size that is not a multiple of the page size.
/// Also checks that `applyGcThreadEnv` takes a mode and a jitter given as text, that a null mode leaves the mode alone
/// while a null jitter sets it to 0, and that five malformed or out-of-range values throw. Except on Windows, also
/// checks that six keys of a JSON file reach their fields. `decommit_delay_majors` is not among them.
Testing::TestCase testHelperConfigValidation(
    "threaded-gc-03: HeapConfig helper keys parse, validate, and ECO_GC_THREAD overrides",
    []() { G1SyntheticHeapScope g1Synthetic;
        HeapConfig cfg;
        TEST_ASSERT(cfg.gc_thread_mode == GC_THREAD_MODE);
        cfg.validate();
        auto bad = [](auto mutate) {
            HeapConfig c;
            mutate(c);
            try { c.validate(); } catch (const std::invalid_argument&) { return true; }
            return false;
        };
        TEST_ASSERT(bad([](HeapConfig& c) { c.gc_thread_mode = 3; }));
        TEST_ASSERT(bad([](HeapConfig& c) { c.gc_helper_threads = 0; }));
        TEST_ASSERT(bad([](HeapConfig& c) { c.gc_helper_threads = 65; }));
        TEST_ASSERT(bad([](HeapConfig& c) { c.gc_helper_cpu = -2; }));
        TEST_ASSERT(bad([](HeapConfig& c) { c.commit_ahead_bytes = 1000; }));

        uint32_t jitter = 99;
        HeapConfig e;
        applyGcThreadEnv(e, jitter, "2", "0500");
        TEST_ASSERT(e.gc_thread_mode == 2);
        TEST_ASSERT(jitter == 500);
        applyGcThreadEnv(e, jitter, nullptr, nullptr);
        TEST_ASSERT(e.gc_thread_mode == 2);
        TEST_ASSERT(jitter == 0);
        auto envBad = [](const char* m, const char* j) {
            HeapConfig c;
            uint32_t jj = 0;
            try { applyGcThreadEnv(c, jj, m, j); } catch (const std::invalid_argument&) { return true; }
            return false;
        };
        TEST_ASSERT(envBad("3", nullptr));
        TEST_ASSERT(envBad("conc", nullptr));
        TEST_ASSERT(envBad("11", nullptr));
        TEST_ASSERT(envBad(nullptr, "12x"));
        TEST_ASSERT(envBad(nullptr, "100001"));

#if !defined(_WIN32)
        char path[] = "/tmp/eco-gc03-cfg-XXXXXX";
        int fd = mkstemp(path);
        TEST_ASSERT(fd >= 0);
        const char* json =
            "{\"gc_thread_mode\": 1, \"gc_helper_threads\": 3, \"gc_helper_cpu\": 5,"
            " \"decommit_delay_syncs\": 7, \"decommit_pending_max_bytes\": \"64M\","
            " \"commit_ahead_bytes\": \"2M\"}";
        TEST_ASSERT(write(fd, json, std::strlen(json)) == static_cast<ssize_t>(std::strlen(json)));
        close(fd);
        HeapConfig j;
        applyHeapConfigJsonFile(j, path);
        unlink(path);
        TEST_ASSERT(j.gc_thread_mode == 1);
        TEST_ASSERT(j.gc_helper_threads == 3);
        TEST_ASSERT(j.gc_helper_cpu == 5);
        TEST_ASSERT(j.decommit_delay_syncs == 7);
        TEST_ASSERT(j.decommit_pending_max_bytes == 64ull * 1024 * 1024);
        TEST_ASSERT(j.commit_ahead_bytes == 2ull * 1024 * 1024);
        j.validate();
#endif
    });

// ============================================================================
// GCHelperPool
// ============================================================================

/// Checks that in Sync mode a job is Done when `post` returns, ran on the posting thread, and is waited for without a
/// stall. Also checks that it is counted once.
Testing::TestCase testHelperPoolSyncRunsInline(
    "threaded-gc-03: Sync mode runs a posted job inline on the caller",
    []() { G1SyntheticHeapScope g1Synthetic;
        freshPool(HelperMode::Sync);
        std::thread::id ran_on;
        FnJob j([&] { ran_on = std::this_thread::get_id(); });
        GCHelperPool::instance().post(j);
        TEST_ASSERT(j.isDone());
        TEST_ASSERT(ran_on == std::this_thread::get_id());
        auto r = GCHelperPool::instance().wait(j, true);
        TEST_ASSERT(!r.stalled);
        TEST_ASSERT(GCHelperPool::instance().stats().client[2].jobs.load() == 1);
        closePool();
    });

/// Checks that in Concurrent mode a job runs on another thread, and that after `resetForReuse` it can be posted again.
/// Each run is counted.
Testing::TestCase testHelperPoolConcurrentRunsOnWorker(
    "threaded-gc-03: Concurrent mode runs a posted job on a worker",
    []() { G1SyntheticHeapScope g1Synthetic;
        auto& pool = freshPool(HelperMode::Concurrent);
        std::thread::id ran_on;
        FnJob j([&] { ran_on = std::this_thread::get_id(); });
        pool.post(j);
        pool.wait(j, true);
        TEST_ASSERT(j.isDone());
        TEST_ASSERT(ran_on != std::this_thread::get_id());
        TEST_ASSERT(pool.stats().client[2].jobs.load() == 1);
        j.resetForReuse();
        pool.post(j);
        pool.wait(j, true);
        TEST_ASSERT(pool.stats().client[2].jobs.load() == 2);
        closePool();
    });

/// Checks that `drain` returns only after all of 1000 posted jobs are Done, each having run once, with 1 and with 4
/// workers. Order is checked only with 1 worker, where it must be the order of posting.
Testing::TestCase testHelperPoolFifoAndDrain(
    "threaded-gc-03: jobs run FIFO on one worker; drain waits for all (1 and 4 workers)",
    []() { G1SyntheticHeapScope g1Synthetic;
        for (unsigned threads : {1u, 4u}) {
            auto& pool = freshPool(HelperMode::Concurrent, threads);
            std::mutex m;
            std::vector<int> order;
            std::deque<FnJob> jobs;
            for (int i = 0; i < 1000; ++i) {
                jobs.emplace_back([&, i] { std::lock_guard<std::mutex> lk(m); order.push_back(i); });
            }
            for (auto& j : jobs) pool.post(j);
            pool.drain();
            for (auto& j : jobs) TEST_ASSERT(j.isDone());
            TEST_ASSERT(order.size() == 1000);
            std::vector<int> sorted = order;
            std::sort(sorted.begin(), sorted.end());
            for (int i = 0; i < 1000; ++i) TEST_ASSERT(sorted[i] == i);
            if (threads == 1) {
                for (int i = 0; i < 1000; ++i) TEST_ASSERT(order[i] == i);
            }
            closePool();
        }
    });

/// Checks that waiting for a running 20 ms job is counted as one stall, at least 10 ms long and outside a pause, and
/// that waiting for it again, once Done, is not counted.
///
/// The figures depend on timing: the wait must begin within about 10 ms of the job's start.
Testing::TestCase testHelperPoolStallAccounting(
    "threaded-gc-03: a wait that blocks is a stall; a wait on a Done job is not",
    []() { G1SyntheticHeapScope g1Synthetic;
        auto& pool = freshPool(HelperMode::Concurrent);
        FnJob slow([] { std::this_thread::sleep_for(std::chrono::milliseconds(20)); });
        pool.post(slow);
        auto r = pool.wait(slow, /*in_pause=*/false);
        TEST_ASSERT(r.stalled);
        TEST_ASSERT(r.dur_ns >= 10ull * 1000 * 1000);
        TEST_ASSERT(pool.stats().stall_count.load() == 1);
        TEST_ASSERT(pool.stats().stall_outside_pause.load() == 1);
        TEST_ASSERT(pool.stats().stall_ns.load() >= 10ull * 1000 * 1000);
        auto r2 = pool.wait(slow, true);
        TEST_ASSERT(!r2.stalled);
        TEST_ASSERT(pool.stats().stall_count.load() == 1);
        closePool();
    });

/// Checks that one worker runs 200 jobs in the order of posting when each is delayed by a pseudo-random time below 500
/// us.
Testing::TestCase testHelperPoolJitterKeepsFifo(
    "threaded-gc-03: jitter delays jobs but one worker still runs them FIFO",
    []() { G1SyntheticHeapScope g1Synthetic;
        auto& pool = freshPool(HelperMode::Concurrent, 1, 500);
        std::vector<int> order;
        std::deque<FnJob> jobs;
        for (int i = 0; i < 200; ++i) jobs.emplace_back([&, i] { order.push_back(i); });
        for (auto& j : jobs) pool.post(j);
        pool.drain();
        TEST_ASSERT(order.size() == 200);
        for (int i = 0; i < 200; ++i) TEST_ASSERT(order[i] == i);
        closePool();
    });

/// Checks that a child process ends abnormally when it posts a job that is already Done, and when it configures the
/// pool a second time with different values.
///
/// Which check ended the child is not known (see `childAborts`). The test is empty on Windows.
Testing::TestCase testHelperPoolStateMachineAsserts(
    "threaded-gc-03: posting a job that is not Idle aborts",
    []() { G1SyntheticHeapScope g1Synthetic;
#if !defined(_WIN32)
        TEST_ASSERT(childAborts([] {
            freshPool(HelperMode::Sync);
            FnJob j([] {});
            GCHelperPool::instance().post(j);
            GCHelperPool::instance().post(j);   // Done, not Idle
        }));
        TEST_ASSERT(childAborts([] {
            freshPool(HelperMode::Sync);
            GCHelperPool::instance().configure(HelperMode::Concurrent, 1, -1, 0);
        }));
#endif
    });

// ============================================================================
// PageWork over fake page operations
// ============================================================================

/// Checks that reusing a Pending extent cancels its discard: it is no longer tracked, it is never discarded, and its
/// bytes are counted as cancelled. A second extent, not reused, is discarded once, and a later reuse of it reports
/// `AfterDiscard`.
Testing::TestCase testPageWorkReleaseThenCancel(
    "HEAP_059: a reuse before the discard is posted cancels it (no discard, pages resident)",
    []() { G1SyntheticHeapScope g1Synthetic;
        inBothModes([](GCHelperPool& pool, HelperMode) {
            FakeOps f;
            PageWork pw(f.ops(), pwConfig(1), pool);
            pw.onRelease(X(0), kExt, true);
            pw.onRelease(X(1), kExt, true);
            TEST_ASSERT(pw.onReuse(X(0), kExt, true) == PageWork::Reuse::Cancelled);
            TEST_ASSERT(!pw.isPendingOrPosted(X(0)));
            TEST_ASSERT(pw.isPendingOrPosted(X(1)));
            for (uint64_t e = 1; e <= 4; ++e) pw.syncPoint(e, X(100), X(1000), true);
            pw.drainAll(false);
            TEST_ASSERT(f.count(FakeOps::Discard, X(0)) == 0);
            TEST_ASSERT(f.count(FakeOps::Discard, X(1)) == 1);
            TEST_ASSERT(pw.counters().cancelled_bytes == kExt);
            TEST_ASSERT(pw.onReuse(X(1), kExt, true) == PageWork::Reuse::AfterDiscard);
        });
    });

/// Checks, for delays D of 0, 1 and 4, that an extent released after sync point e is posted at sync point e + D + 1,
/// not before, and is discarded exactly once. In Sync mode the discard has run by the time that sync point returns.
Testing::TestCase testPageWorkDelaySemantics(
    "HEAP_059: an extent released at epoch e is posted at sync point e + D + 1",
    []() { G1SyntheticHeapScope g1Synthetic;
        inBothModes([](GCHelperPool& pool, HelperMode m) {
            for (uint32_t d : {0u, 1u, 4u}) {
                FakeOps f;
                PageWork pw(f.ops(), pwConfig(d), pool);
                const uint64_t e = 10;
                pw.syncPoint(e, X(100), X(1000), true);
                pw.onRelease(X(3), kExt, true);
                for (uint64_t s = e + 1; s <= e + 6; ++s) {
                    pw.syncPoint(s, X(100), X(1000), true);
                    const bool posted = !pw.isPendingOrPosted(X(3)) ||
                                        pw.counters().discard_posted_extents == 1;
                    if (s < e + d + 1) {
                        TEST_ASSERT(pw.counters().discard_posted_extents == 0);
                    } else {
                        TEST_ASSERT(posted);
                        TEST_ASSERT(pw.counters().discard_posted_extents == 1);
                    }
                    if (m == HelperMode::Sync && s == e + d + 1) {
                        TEST_ASSERT(f.count(FakeOps::Discard, X(3)) == 1);
                    }
                }
                pw.drainAll(false);
                TEST_ASSERT(f.count(FakeOps::Discard, X(3)) == 1);
            }
        });
    });

/// Checks ageing by majors alone, with a delay of 1. An extent released before the first major is counted stays Pending
/// through 37 more sync points with no new major, and is discarded after the second major. One reused in between is not
/// discarded.
Testing::TestCase testPageWorkDelayMajors(
    "HEAP_059: with decommit_delay_majors = 1 an extent survives one major cycle unused, then is posted",
    []() { G1SyntheticHeapScope g1Synthetic;
        inBothModes([](GCHelperPool& pool, HelperMode) {
            FakeOps f;
            gc::PageWorkConfig c = pwConfig(UINT32_MAX);
            c.delay_majors = 1;
            PageWork pw(f.ops(), c, pool);
            pw.syncPoint(1, /*majors*/ 0, X(100), X(1000), true);
            pw.onRelease(X(7), kExt, true);                  // before the sync point that ends major 1's pause
            pw.onRelease(X(8), kExt, true);
            pw.syncPoint(2, 1, X(100), X(1000), true);
            for (uint64_t e = 3; e < 40; ++e) pw.syncPoint(e, 1, X(100), X(1000), true);
            TEST_ASSERT(pw.counters().discard_posted_extents == 0);
            pw.onReuse(X(8), kExt, true);
            pw.syncPoint(40, 2, X(100), X(1000), true);
            pw.drainAll(false);
            TEST_ASSERT(f.count(FakeOps::Discard, X(7)) == 1);
            TEST_ASSERT(f.count(FakeOps::Discard, X(8)) == 0);
        });
    });

/// Checks that reusing an extent whose discard is running blocks until the discard ends, then reports `AfterDiscard`
/// and leaves the extent untracked. The wait is counted once by `PageWork` and once by the pool.
///
/// The discard is held at the gate. That the reuse blocks is judged from its not having returned after 50 ms, and the
/// counts hold only if the reusing thread starts to wait before the discard job is Done.
Testing::TestCase testPageWorkReuseWaitsForPostedDiscard(
    "HEAP_059: reusing an extent whose discard is in flight waits for the job",
    []() { G1SyntheticHeapScope g1Synthetic;
        auto& pool = freshPool(HelperMode::Concurrent);
        FakeOps f;
        f.block_discard = true;
        f.gate_open = false;
        {
            PageWork pw(f.ops(), pwConfig(0), pool);
            pw.onRelease(X(5), kExt, true);
            pw.syncPoint(1, X(100), X(1000), true);
            while (f.entered.load() == 0) std::this_thread::yield();
            std::atomic<bool> returned{false};
            PageWork::Reuse got = PageWork::Reuse::Cancelled;
            std::thread t([&] {
                got = pw.onReuse(X(5), kExt, /*in_pause=*/false);
                returned = true;
            });
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            TEST_ASSERT(!returned.load());
            f.open();
            t.join();
            TEST_ASSERT(returned.load());
            TEST_ASSERT(got == PageWork::Reuse::AfterDiscard);
            TEST_ASSERT(f.count(FakeOps::Discard, X(5)) == 1);
            TEST_ASSERT(pw.counters().reuse_waits == 1);
            TEST_ASSERT(pool.stats().stall_count.load() == 1);
            TEST_ASSERT(!pw.isPendingOrPosted(X(5)));
            pw.drainAll(false);
        }
        closePool();
    });

/// Checks that three Pending extents, 512 KiB over the cap in all, are brought back to the cap by discarding only the
/// one released first, and that with ageing off no later sync point discards another.
Testing::TestCase testPageWorkPendingCap(
    "HEAP_059: pending bytes over the cap are posted oldest-first regardless of age",
    []() { G1SyntheticHeapScope g1Synthetic;
        inBothModes([](GCHelperPool& pool, HelperMode) {
            FakeOps f;
            PageWork pw(f.ops(), pwConfig(UINT32_MAX, 1024 * 1024), pool);
            pw.onRelease(X(0), kExt, true);
            pw.onRelease(X(1), kExt, true);
            pw.onRelease(X(2), kExt, true);
            TEST_ASSERT(pw.counters().pending_bytes == 3 * kExt);
            pw.syncPoint(1, X(100), X(1000), true);
            pw.drainAll(false);
            TEST_ASSERT(f.count(FakeOps::Discard, X(0)) == 1);
            TEST_ASSERT(f.count(FakeOps::Discard, X(1)) == 0);
            TEST_ASSERT(pw.counters().pending_bytes == 2 * kExt);
            for (uint64_t e = 2; e < 50; ++e) pw.syncPoint(e, X(100), X(1000), true);
            pw.drainAll(false);
            TEST_ASSERT(f.count(FakeOps::Discard) == 1);
        });
    });

/// Checks that releasing an extent inside the window blocks while the window is still being populated, and that
/// releasing one outside it does not wait.
///
/// The populate is held at the gate. As in the test of reuse, blocking is judged after 50 ms, and the count of waits
/// holds only if the releasing thread starts to wait before the populate job is Done.
Testing::TestCase testPageWorkReleaseWaitsForOverlappingPopulate(
    "HEAP_060: a release overlapping an in-flight populate waits; others do not",
    []() { G1SyntheticHeapScope g1Synthetic;
        auto& pool = freshPool(HelperMode::Concurrent);
        FakeOps f;
        f.block_populate = true;
        {
            PageWork pw(f.ops(), pwConfig(4, 0, 4 * 1024 * 1024), pool);
            TEST_ASSERT(pw.counters().populate_supported);   // the constructor's probe ran with the gate open
            {
                std::lock_guard<std::mutex> lk(f.m);
                f.gate_open = false;
            }
            const int before = f.entered.load();
            char* bump = X(64);   // a multiple of 2 MiB, so the window's end needs no rounding
            pw.syncPoint(1, bump, X(4096), true);     // commit + populate [bump, bump+4M)
            while (f.entered.load() < before + 2) std::this_thread::yield();
            TEST_ASSERT(pw.windowEnd() == bump + 4 * 1024 * 1024);
            pw.onRelease(X(10), kExt, true);
            TEST_ASSERT(pw.counters().release_waits == 0);
            std::atomic<bool> returned{false};
            std::thread t([&] { pw.onRelease(bump + kExt, kExt, true); returned = true; });
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            TEST_ASSERT(!returned.load());
            f.open();
            t.join();
            TEST_ASSERT(pw.counters().release_waits == 1);
            pw.drainAll(false);
        }
        closePool();
    });

/// Checks how much `onFreshBump` leaves to commit: nothing for a range inside the window, the part past its end for a
/// range that crosses it, and all of a range above it.
///
/// Also checks that the first sync point commits and populates once from the bump pointer, and that the next one, with
/// the bump pointer inside the window, commits once more, starting at the old end. The sizes of the commits are not
/// checked.
Testing::TestCase testPageWorkFreshBumpWindow(
    "HEAP_060: bumps inside the commit-ahead window commit nothing; a straddle commits the rest",
    []() { G1SyntheticHeapScope g1Synthetic;
        inBothModes([](GCHelperPool& pool, HelperMode) {
            FakeOps f;
            const size_t ahead = 2 * 1024 * 1024;
            PageWork pw(f.ops(), pwConfig(4, 0, ahead), pool);
            char* bump = X(64);
            pw.syncPoint(1, bump, X(4096), true);
            pw.drainAll(false);
            TEST_ASSERT(f.count(FakeOps::Commit, bump) == 1);
            TEST_ASSERT(f.count(FakeOps::Populate, bump) == 1);
            TEST_ASSERT(pw.windowEnd() == bump + ahead);
            char* from = nullptr;
            TEST_ASSERT(pw.onFreshBump(bump, kExt, &from) == 0);
            TEST_ASSERT(pw.onFreshBump(bump + ahead - kExt, kExt, &from) == 0);
            const size_t n = pw.onFreshBump(bump + ahead - kExt, 2 * kExt, &from);
            TEST_ASSERT(n == kExt);
            TEST_ASSERT(from == bump + ahead);
            TEST_ASSERT(pw.onFreshBump(bump + 2 * ahead, kExt, &from) == kExt);
            TEST_ASSERT(from == bump + 2 * ahead);
            pw.syncPoint(2, bump + kExt, X(4096), true);
            pw.drainAll(false);
            TEST_ASSERT(f.count(FakeOps::Commit, bump + ahead) == 1);
            TEST_ASSERT(f.count(FakeOps::Commit) == 2);
        });
    });

/// Checks that a sync point with a discard to post blocks while all `kJobSlots` jobs are in flight, and that once the
/// gate is open and the jobs are drained, `kJobSlots + 1` discards have run, as many as extents were released.
///
/// One discard is held at the gate and the other jobs are queued behind it. Blocking is judged after 50 ms, and the
/// count of waits holds only if the sync point starts to wait for a slot before the first job is Done. Which slot it
/// waits for is not checked.
Testing::TestCase testPageWorkSlotFullWaits(
    "threaded-gc-03: a ninth in-flight job waits for the oldest slot",
    []() { G1SyntheticHeapScope g1Synthetic;
        auto& pool = freshPool(HelperMode::Concurrent);
        FakeOps f;
        f.block_discard = true;
        f.gate_open = false;
        {
            PageWork pw(f.ops(), pwConfig(0), pool);
            for (size_t k = 0; k < PageWork::kJobSlots; ++k) {
                pw.onRelease(X(k), kExt, true);
                pw.syncPoint(k + 1, X(100), X(1000), true);
            }
            TEST_ASSERT(pw.counters().discard_jobs == PageWork::kJobSlots);
            pw.onRelease(X(50), kExt, true);
            std::atomic<bool> returned{false};
            std::thread t([&] { pw.syncPoint(100, X(100), X(1000), true); returned = true; });
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            TEST_ASSERT(!returned.load());
            f.open();
            t.join();
            TEST_ASSERT(pw.counters().slot_full_waits == 1);
            pw.drainAll(false);
            TEST_ASSERT(f.count(FakeOps::Discard) == PageWork::kJobSlots + 1);
        }
        closePool();
    });

/// Checks that with four extents still Pending `drainAll(true)` makes four discards, none of them starting at the
/// extent that was reused, and leaves nothing tracked, no Pending bytes and every job slot Idle.
Testing::TestCase testPageWorkDrainAllDiscardsPending(
    "HEAP_059: drainAll(true) discards every pending extent and leaves nothing tracked",
    []() { G1SyntheticHeapScope g1Synthetic;
        inBothModes([](GCHelperPool& pool, HelperMode) {
            FakeOps f;
            PageWork pw(f.ops(), pwConfig(UINT32_MAX), pool);
            for (size_t k = 0; k < 5; ++k) pw.onRelease(X(k), kExt, true);
            pw.onReuse(X(2), kExt, true);
            pw.drainAll(true);
            TEST_ASSERT(pw.trackedCount() == 0);
            TEST_ASSERT(pw.allSlotsIdle());
            TEST_ASSERT(f.count(FakeOps::Discard) == 4);
            TEST_ASSERT(f.count(FakeOps::Discard, X(2)) == 0);
            TEST_ASSERT(pw.counters().pending_bytes == 0);
        });
    });

/// Checks that when the constructor's probe populate fails, a sync point commits nothing and opens no window, and
/// `onFreshBump` leaves the whole range to the caller.
Testing::TestCase testPageWorkPopulateUnsupported(
    "HEAP_060: without MADV_POPULATE_WRITE no window is ever opened",
    []() { G1SyntheticHeapScope g1Synthetic;
        inBothModes([](GCHelperPool& pool, HelperMode) {
            FakeOps f;
            f.populate_ok = false;
            PageWork pw(f.ops(), pwConfig(4, 0, 2 * 1024 * 1024), pool);
            TEST_ASSERT(!pw.counters().populate_supported);
            pw.syncPoint(1, X(64), X(4096), true);
            pw.drainAll(false);
            TEST_ASSERT(f.count(FakeOps::Commit) == 0);
            TEST_ASSERT(pw.windowEnd() == nullptr);
            char* from = nullptr;
            TEST_ASSERT(pw.onFreshBump(X(64), kExt, &from) == kExt);
        });
    });

// ============================================================================
// The allocator on the real heap
// ============================================================================

namespace {

HeapConfig modeConfig(uint32_t mode, size_t ahead) {
    HeapConfig cfg;
    cfg.alloc_buffer_size       = 32 * 1024;
    cfg.nursery_block_count     = 8;
    cfg.nursery_max_block_count = cfg.nursery_block_count;   // keeps a region nursery's slot small enough for this heap
    cfg.initial_old_gen_size    = 64 * 1024;
    cfg.max_heap_size           = 256ULL * 1024 * 1024;
    cfg.large_object_threshold  = 8 * 1024;
    cfg.decommit_on_oldgen_release = true;
    cfg.gc_thread_mode          = mode;
    cfg.decommit_delay_syncs    = 2;
    cfg.commit_ahead_bytes      = ahead;
    cfg.validate();
    return cfg;
}

#if ENABLE_GC_STATS  // every caller reads the GC counters
/// What one `runModeWorkload` run did: the counters that the mode tests compare.
///
/// Neither comparison looks at `cancelled`, `nowait` or `x_pending_nonzero`.
struct ModeRun {
    uint64_t minors, majors, promoted, allocated, bytes_alloc, inuse_peak, hiwater;
    uint64_t released, fresh, reuse_total, cancelled;   ///< Bytes of old-generation pages.
    uint64_t checksum;                                  ///< The sum of the values of all the rooted Ints, read back.
    /// Not 0 if the run chose any extent without waiting: the bytes of Pending extents reused and of fresh bumps, plus
    /// the number of fallbacks to the ordinary first fit.
    ///
    /// Modes 1 and 2 choose this way only during a promotion by more than one worker. Mode 0 never does, having no
    /// `PageWork`.
    uint64_t nowait = 0;
    /// The number of explicit releases, and the sums of three figures from their reports.
    uint64_t x_calls = 0, x_live = 0, x_inuse_after = 0, x_released = 0;
    uint64_t x_pending_nonzero = 0;   ///< Explicit releases that left bytes Pending.
    /// Returns whether both runs collected, allocated, promoted and released the same amounts and read the same
    /// values.
    ///
    /// It leaves out the figures that depend on which extent was chosen: the peak in use, the high-water mark, fresh
    /// and reused bytes, and the bytes in use after an explicit release. Those may differ between mode 0 and the other
    /// modes when `nowait` is not 0.
    bool sameObjects(const ModeRun& o) const {
        return minors == o.minors && majors == o.majors && promoted == o.promoted &&
               allocated == o.allocated && bytes_alloc == o.bytes_alloc &&
               released == o.released && checksum == o.checksum &&
               x_calls == o.x_calls && x_live == o.x_live && x_released == o.x_released;
    }
    /// Returns whether both runs agree on everything `sameObjects` compares and on the figures it leaves out.
    bool operator==(const ModeRun& o) const {
        return minors == o.minors && majors == o.majors && promoted == o.promoted &&
               allocated == o.allocated && bytes_alloc == o.bytes_alloc &&
               inuse_peak == o.inuse_peak && hiwater == o.hiwater &&
               released == o.released && fresh == o.fresh &&
               reuse_total == o.reuse_total && checksum == o.checksum &&
               x_calls == o.x_calls && x_live == o.x_live &&
               x_inuse_after == o.x_inuse_after && x_released == o.x_released;
    }
};

/// Runs a fixed workload on a new heap in mode `mode` and returns what the collector did.
///
/// Each of 24 rounds allocates 12,000 Ints and roots every second one; a round's roots are dropped two rounds later,
/// so that majors find dead blocks to release, and those of the last two rounds after the last collection. A round ends
/// with two minors, and every third round then runs a major. With `explicit_every` set to k > 0, every kth round
/// follows its two minors with `collectMinor` and `collectMajorAndRelease` in place of any `majorGC` call of its own,
/// and asserts that the reports are of the right kind and that `collectMajorAndRelease` ran a major. `jitter` is the
/// pool's jitter in microseconds and `ahead` the commit-ahead size in bytes.
///
/// The heap and the pool are left as the run used them.
ModeRun runModeWorkload(uint32_t mode, uint32_t jitter, size_t ahead = 0,
                        int explicit_every = 0) {
    HeapConfig cfg = modeConfig(mode, ahead);
    auto& pool = GCHelperPool::instance();
    if (pool.configured()) {
        // This drains the old PageWork's jobs: the pool aborts if stopped with one unfinished.
        initAllocator(modeConfig(0));
        pool.shutdownForTesting();
    }
    if (mode != 0) pool.configure(static_cast<HelperMode>(mode), 1, -1, jitter);
    auto& alloc = initAllocator(cfg);   // keeps the pool and its jitter, as the other pool settings are the defaults
    // The heaps' counters accumulate across resets, so the run is measured from here. The allocator's own figures read
    // below (peak, high-water mark, page supply, cancelled bytes) start again at each reset.
    const GCStats base = alloc.getCombinedStats();
    constexpr int kRounds = 24;
    constexpr int kPerRound = 12000;
    std::deque<std::vector<HPointer>> cohorts;
    uint64_t checksum = 0;
    ModeRun m{};
    for (int r = 0; r < kRounds; ++r) {
        cohorts.emplace_back();
        auto& c = cohorts.back();
        c.reserve(kPerRound / 2);
        for (int i = 0; i < kPerRound; ++i) {
            void* obj = alloc.allocate(sizeof(ElmInt), Tag_Int);
            static_cast<ElmInt*>(obj)->value = r * 100000 + i;
            if (i % 2 == 0) {
                c.push_back(AllocatorTestAccess::toPointer(obj));
                alloc.getRootSet().addRoot(&c.back());
            }
        }
        if (cohorts.size() > 2) {
            for (auto& h : cohorts.front()) {
                checksum += static_cast<uint64_t>(
                    static_cast<ElmInt*>(readBarrier(h))->value);
                alloc.getRootSet().removeRoot(&h);
            }
            cohorts.pop_front();
        }
        alloc.minorGC();
        alloc.minorGC();
        const bool explicit_round =
            explicit_every > 0 && r % explicit_every == explicit_every - 1;
        // Were the round's own major to run too, the explicit release might find nothing to release.
        if (r % 3 == 2 && !explicit_round) alloc.majorGC();
        if (explicit_round) {
            const GCReport mi = alloc.collectMinor();
            TEST_ASSERT(mi.kind == GCReport::Kind::Minor);
            const GCReport x = alloc.collectMajorAndRelease();
            TEST_ASSERT(x.kind == GCReport::Kind::Major);
            TEST_ASSERT(x.majors_run >= 1);
            ++m.x_calls;
            m.x_live += x.live_after_mark;
            m.x_inuse_after += x.old_in_use_after;
            m.x_released += x.released_bytes;
            const gc::PageWork* pw = alloc.pageWork();
            if (x.old_pending_after != 0 || (pw && pw->counters().pending_bytes != 0)) {
                ++m.x_pending_nonzero;
            }
        }
    }
    for (auto& c : cohorts) {
        for (auto& h : c) {
            checksum += static_cast<uint64_t>(static_cast<ElmInt*>(readBarrier(h))->value);
            alloc.getRootSet().removeRoot(&h);
        }
    }
    GCStats s = alloc.getCombinedStats();
    m.minors = s.minor_gc_count - base.minor_gc_count;
    m.majors = s.major_gc_count - base.major_gc_count;
    m.promoted = s.objects_promoted - base.objects_promoted;
    m.allocated = s.objects_allocated - base.objects_allocated;
    m.bytes_alloc = s.bytes_allocated - base.bytes_allocated;
    m.inuse_peak = s.oldgen_inuse_peak_bytes;
    m.hiwater = s.oldgen_hiwater_bytes;
    m.released = s.page_supply.released_bytes;
    m.fresh = s.page_supply.fresh_bytes;
    m.reuse_total = s.page_supply.reuse_resident_bytes + s.page_supply.reuse_after_discard_bytes;
    m.cancelled = s.helper.cancelled_bytes;
    m.checksum = checksum;
    if (const gc::PageWork* pw = alloc.pageWork()) {
        const gc::PageWorkCounters& c = pw->counters();
        m.nowait = c.nowait_pending_reuse_bytes + c.nowait_fresh_bytes + c.nowait_fallback_waits;
    }
    return m;
}


#endif  // ENABLE_GC_STATS
}  // namespace

/// Checks that the timing of helper threads changes no GC decision, by running one workload in modes 0, 1 and 2, in
/// mode 2 with jitter, and in mode 2 with commit-ahead, which opens no window where populating is not supported.
///
/// The runs outside mode 0 must agree in every counter of `ModeRun::operator==`, and in `nowait`. Mode 0 must agree
/// with mode 1 as fully when `nowait` is 0 for mode 1, and otherwise by `sameObjects`. Cancelled bytes must be 0 in
/// mode 0 and equal and above 0 in modes 1, 2 and 2 with jitter; with commit-ahead they are not compared. The mode 0
/// run must have run at least 5 majors, and released and reused pages, so that there is something to compare.
///
/// Once the checks that the mode 0 run did enough have passed, the counters are printed if a comparison by
/// `ModeRun::operator==` or `sameObjects` fails, and also whenever `nowait` is not 0 for mode 1. The test is empty
/// unless `ENABLE_GC_STATS` is set.
Testing::TestCase testDecommitModesAgreeOnCounters(
    "GC_DET_001: modes 0, 1, 2 and 2+jitter make identical GC decisions",
    []() { G1SyntheticHeapScope g1Synthetic;
#if ENABLE_GC_STATS
        const ModeRun m0 = runModeWorkload(0, 0);
        const ModeRun m1 = runModeWorkload(1, 0);
        const ModeRun m2 = runModeWorkload(2, 0);
        const ModeRun m2j = runModeWorkload(2, 200);
        const ModeRun m2a = runModeWorkload(2, 0, 2 * 1024 * 1024);
        TEST_ASSERT(m0.majors >= 5);
        TEST_ASSERT(m0.released > 0);
        TEST_ASSERT(m0.reuse_total > 0);
        auto dump = [](const char* n, const ModeRun& m) {
            std::fprintf(stderr, "  %s: minors %llu majors %llu promoted %llu alloc %llu bytes %llu peak %llu hw %llu rel %llu fresh %llu reuse %llu canc %llu sum %llu\n",
                n, (unsigned long long)m.minors, (unsigned long long)m.majors,
                (unsigned long long)m.promoted, (unsigned long long)m.allocated,
                (unsigned long long)m.bytes_alloc, (unsigned long long)m.inuse_peak,
                (unsigned long long)m.hiwater, (unsigned long long)m.released,
                (unsigned long long)m.fresh, (unsigned long long)m.reuse_total,
                (unsigned long long)m.cancelled, (unsigned long long)m.checksum);
        };
        // Happens only when several workers promote, as ECO_TEST_MINOR_THREADS can make them. The choice depends on
        // which extents are Pending, never on the state of a job, so the runs outside mode 0 must still agree.
        const bool nowait_ran = m1.nowait != 0;
        if (!((nowait_ran ? m0.sameObjects(m1) : m0 == m1) && m1 == m2 && m2 == m2j && m2 == m2a) ||
            nowait_ran) {
            dump("m0", m0); dump("m1", m1); dump("m2", m2); dump("m2j", m2j); dump("m2a", m2a);
            std::fprintf(stderr, "  no-wait decisions: m1 %llu m2 %llu m2j %llu m2a %llu\n",
                         (unsigned long long)m1.nowait, (unsigned long long)m2.nowait,
                         (unsigned long long)m2j.nowait, (unsigned long long)m2a.nowait);
        }
        if (nowait_ran) TEST_ASSERT(m0.sameObjects(m1));
        else TEST_ASSERT(m0 == m1);
        TEST_ASSERT(m0.nowait == 0);
        TEST_ASSERT(m1.nowait == m2.nowait && m2.nowait == m2j.nowait && m2.nowait == m2a.nowait);
        TEST_ASSERT(m1 == m2);
        TEST_ASSERT(m2 == m2j);
        TEST_ASSERT(m2 == m2a);
        TEST_ASSERT(m0.cancelled == 0);
        TEST_ASSERT(m1.cancelled > 0);
        TEST_ASSERT(m1.cancelled == m2.cancelled);
        TEST_ASSERT(m2.cancelled == m2j.cancelled);
        initAllocator(modeConfig(0));
        closePool();
#endif
    });

/// Checks that `collectMajorAndRelease` makes the same decisions in modes 0, 1 and 2 and in mode 2 with jitter, by
/// running the workload with an explicit release in every sixth round.
///
/// The runs are compared as in `testDecommitModesAgreeOnCounters`, without a commit-ahead run and without the
/// cancelled bytes. The mode 0 run must have made 4 explicit releases, whose released bytes and live bytes must each
/// add up to more than 0. In every run each explicit release must leave no bytes Pending. The test is empty unless
/// `ENABLE_GC_STATS` is set.
Testing::TestCase testExplicitReleaseModesAgree(
    "GC_DET_001: collectMajorAndRelease makes identical decisions in modes 0, 1, 2 and 2+jitter",
    []() { G1SyntheticHeapScope g1Synthetic;
#if ENABLE_GC_STATS
        const ModeRun m0 = runModeWorkload(0, 0, 0, 6);
        const ModeRun m1 = runModeWorkload(1, 0, 0, 6);
        const ModeRun m2 = runModeWorkload(2, 0, 0, 6);
        const ModeRun m2j = runModeWorkload(2, 200, 0, 6);
        auto dump = [](const char* n, const ModeRun& m) {
            std::fprintf(stderr, "  %s: minors %llu majors %llu promoted %llu peak %llu hw %llu rel %llu fresh %llu reuse %llu"
                         " | x %llu live %llu inuse %llu released %llu pend!=0 %llu\n",
                n, (unsigned long long)m.minors, (unsigned long long)m.majors,
                (unsigned long long)m.promoted, (unsigned long long)m.inuse_peak,
                (unsigned long long)m.hiwater, (unsigned long long)m.released,
                (unsigned long long)m.fresh, (unsigned long long)m.reuse_total,
                (unsigned long long)m.x_calls, (unsigned long long)m.x_live,
                (unsigned long long)m.x_inuse_after, (unsigned long long)m.x_released,
                (unsigned long long)m.x_pending_nonzero);
        };
        const bool nowait_ran = m1.nowait != 0;
        const bool agree = (nowait_ran ? m0.sameObjects(m1) : m0 == m1) && m1 == m2 && m2 == m2j;
        if (!agree) { dump("m0", m0); dump("m1", m1); dump("m2", m2); dump("m2j", m2j); }
        TEST_ASSERT(m0.x_calls == 4);
        TEST_ASSERT(m0.x_released > 0);
        TEST_ASSERT(m0.x_live > 0);
        TEST_ASSERT(m0.x_pending_nonzero == 0 && m1.x_pending_nonzero == 0 &&
                    m2.x_pending_nonzero == 0 && m2j.x_pending_nonzero == 0);
        if (nowait_ran) TEST_ASSERT(m0.sameObjects(m1));
        else TEST_ASSERT(m0 == m1);
        TEST_ASSERT(m1 == m2);
        TEST_ASSERT(m2 == m2j);
        TEST_ASSERT(m1.nowait == m2.nowait && m2.nowait == m2j.nowait);
        initAllocator(modeConfig(0));
        closePool();
#endif
    });

/// Checks that `collectMajorAndRelease` gives the memory of dead objects back to the operating system, in modes 0 and
/// 2.
///
/// The heap holds up to 240 byte buffers of 1 MiB, written so that their pages are resident, whose roots are then
/// dropped. The call must lower the process's resident set, read from `/proc/self/statm`, by at least 1 MiB for every
/// two buffers, and report at least that much released and discarded, a lower resident set after the discard than
/// before the call, nothing Pending, and at least one major.
///
/// The number of buffers is 16 less than half the old generation's cap in MiB, or 0 for a cap of 64 MiB or less. That
/// cap is 512 MiB, or less if the process's first heap reserved less for its old generation. If the number is under 32
/// the test prints SKIP and passes without checking. The test is empty except on Linux.
Testing::TestCase testExplicitReleaseReturnsMemory(
    "HEAP_076: collectMajorAndRelease returns a dead 256 MB old gen to the OS (statm)",
    []() { G1SyntheticHeapScope g1Synthetic;
#if defined(__linux__)
        auto statmResident = []() -> size_t {
            FILE* f = std::fopen("/proc/self/statm", "r");
            if (!f) return 0;
            unsigned long long sz = 0, res = 0;
            const int n = std::fscanf(f, "%llu %llu", &sz, &res);
            std::fclose(f);
            return n == 2 ? static_cast<size_t>(res) * static_cast<size_t>(sysconf(_SC_PAGESIZE)) : 0;
        };
        constexpr size_t kMiB = 1024 * 1024;
        // Mode 0 discards as it releases. Mode 2 runs here with the default schedule, ageing by one major and never by
        // sync points, so without the explicit discard the released pages would stay resident until a later major.
        for (uint32_t mode : {0u, 2u}) {
            HeapConfig cfg = modeConfig(mode);
            cfg.max_heap_size = 1024ULL * kMiB;
            cfg.decommit_delay_syncs = UINT32_MAX;
            cfg.decommit_delay_majors = 1;
            cfg.validate();
            auto& pool = GCHelperPool::instance();
            if (pool.configured()) {
                initAllocator(modeConfig(0));
                pool.shutdownForTesting();
            }
            if (mode != 0) pool.configure(static_cast<HelperMode>(mode), 1, -1, 0);
            auto& alloc = initAllocator(cfg);
            const size_t cap_mib = alloc.getOldGenMaxBytes() / kMiB;
            const size_t kBuffers = std::min<size_t>(256, cap_mib > 64 ? cap_mib / 2 - 16 : 0);
            if (kBuffers < 32) {
                std::fprintf(stderr, "  SKIP: old-gen cap %zu MiB too small for the release test\n", cap_mib);
                break;
            }
            const size_t kMinDrop = kBuffers / 2 * kMiB;
            std::vector<HPointer> keep;
            keep.reserve(kBuffers);   // stable root addresses
            for (size_t i = 0; i < kBuffers; ++i) {
                const size_t payload = kMiB;
                void* obj = alloc.allocate(sizeof(ByteBuffer) + payload, Tag_ByteBuffer);
                TEST_ASSERT(obj != nullptr);
                ByteBuffer* buf = static_cast<ByteBuffer*>(obj);
                buf->header.size = static_cast<u32>(payload);
                std::memset(buf->bytes, 0xAB, payload);
                keep.push_back(AllocatorTestAccess::toPointer(obj));
                alloc.getRootSet().addRoot(&keep.back());
            }
            alloc.minorGC();
            for (auto& h : keep) alloc.getRootSet().removeRoot(&h);
            const size_t before = statmResident();
            const GCReport r = alloc.collectMajorAndRelease();
            const size_t after = statmResident();
            const bool ok = before > after && before - after >= kMinDrop &&
                            r.rss_after_discard < r.rss_before && r.old_pending_after == 0;
            if (!ok) {
                std::fprintf(stderr, "  mode %u: statm %zu -> %zu MiB; report rss %llu > %llu > %llu MiB,"
                             " released %llu MiB, discarded %llu MiB, shrink %llu MiB, pending %llu\n",
                             mode, before / kMiB, after / kMiB,
                             (unsigned long long)(r.rss_before / kMiB),
                             (unsigned long long)(r.rss_after_discard / kMiB),
                             (unsigned long long)(r.rss_after / kMiB),
                             (unsigned long long)(r.released_bytes / kMiB),
                             (unsigned long long)(r.discarded_bytes / kMiB),
                             (unsigned long long)(r.shrink_released_bytes / kMiB),
                             (unsigned long long)r.old_pending_after);
            }
            TEST_ASSERT(before > after && before - after >= kMinDrop);
            TEST_ASSERT(r.rss_after_discard < r.rss_before);
            TEST_ASSERT(r.old_pending_after == 0);
            TEST_ASSERT(r.released_bytes >= kMinDrop);
            TEST_ASSERT(r.discarded_bytes >= kMinDrop);
            TEST_ASSERT(r.majors_run >= 1);
        }
        initAllocator(modeConfig(0));
        closePool();
#endif
    });

namespace {
/// The start and size of every range seen by `recordCommit` since the test last cleared it.
std::vector<std::pair<char*, size_t>> g_commits;
/// Appends the range `[p, p+n)` to `g_commits`. It is installed as `Allocator::commit_observer_for_testing`, which the
/// allocator calls with its mutex held.
void recordCommit(char* p, size_t n) { g_commits.emplace_back(p, n); }
}  // namespace

/// Checks that with 2 MiB of commit-ahead configured no two ranges of the old generation that the allocator commits
/// overlap, since a second commit could replace pages already in use.
///
/// The workload runs once, in mode 1. Where populating is not supported no window is opened, and only ordinary commits
/// are compared; where it is, some fresh bytes must also have come from the window. The test is empty unless it is
/// built for Linux with `ENABLE_GC_STATS`.
Testing::TestCase testCommitAheadNeverRemapsWindow(
    "HEAP_060: with commit-ahead on, no commitAt range overlaps an earlier one",
    []() { G1SyntheticHeapScope g1Synthetic;
#if defined(__linux__) && ENABLE_GC_STATS
        initAllocator(modeConfig(0));
        closePool();
        g_commits.clear();
        Allocator::commit_observer_for_testing = &recordCommit;
        runModeWorkload(1, 0, 2 * 1024 * 1024);
        Allocator::commit_observer_for_testing = nullptr;
        GCStats s = Allocator::instance().getCombinedStats();
        TEST_ASSERT(!g_commits.empty());
        auto sorted = g_commits;
        std::sort(sorted.begin(), sorted.end());
        for (size_t i = 1; i < sorted.size(); ++i) {
            TEST_ASSERT(sorted[i - 1].first + sorted[i - 1].second <= sorted[i].first);
        }
        if (s.helper.populate_supported) {
            TEST_ASSERT(s.page_supply.fresh_ahead_hit_bytes > 0);
        }
        initAllocator(modeConfig(0));
        closePool();
#endif
    });

/// Checks that a child process ends abnormally when a heap is made to own the first 32 KiB of a Pending extent and a
/// minor collection is then run. The page-work validator looks for such an extent at each sync point.
///
/// What ended the child is not known (see `childAborts`). The workload is first run unharmed in this process, where a
/// validator that fired wrongly would abort the test program. The test is empty unless it is built with
/// `ECO_HEAP_VALIDATE` and `ENABLE_GC_STATS`, for a system other than Windows.
Testing::TestCase testPageWorkValidatorCatchesOwnedTrackedExtent(
    "HEAP_059 V2: a tracked (pending) extent that a heap owns aborts at the next sync point",
    []() { G1SyntheticHeapScope g1Synthetic;
#if ECO_HEAP_VALIDATE && !defined(_WIN32) && ENABLE_GC_STATS
        runModeWorkload(1, 0);
        TEST_ASSERT(childAborts([] {
            HeapConfig cfg = modeConfig(1);
            cfg.decommit_delay_syncs = UINT32_MAX;   // so that the major's released extents stay Pending
            auto& pool = GCHelperPool::instance();
            if (pool.configured()) pool.shutdownForTesting();
            auto& alloc = initAllocator(cfg);
            std::vector<HPointer> keep;
            keep.reserve(40000);
            for (int i = 0; i < 40000; ++i) {
                void* o = alloc.allocate(sizeof(ElmInt), Tag_Int);
                keep.push_back(AllocatorTestAccess::toPointer(o));
                alloc.getRootSet().addRoot(&keep.back());
            }
            alloc.minorGC();
            alloc.minorGC();
            for (auto& h : keep) alloc.getRootSet().removeRoot(&h);
            alloc.majorGC();
            char* victim = nullptr;
            alloc.pageWork()->forEachTracked([&](char* p, size_t, int) { if (!victim) victim = p; });
            if (victim == nullptr) _exit(0);   // nothing is Pending: a normal exit fails the test
            auto* og = AllocatorTestAccess::getOldGen(alloc);
            OldGenSpaceTestAccess::pushUnassignedForTesting(*og, victim, victim + 32 * 1024);
            alloc.minorGC();                 // its sync point runs the validator
            _exit(0);
        }));
        initAllocator(modeConfig(0));
        closePool();
#endif
    });

/// Checks the minimum mutator utilisation (MMU) against values worked out by hand. It is the share of a time window
/// left to the program, taken over windows of one length and at its smallest.
///
/// Over 100 ms with a 10 ms pause at 0 and a 10 ms stall at 20 ms, the 30 ms MMU must be 2/3 for the pause alone and
/// 1/3 with the stall added. Also checks that `merge` carries the stall over. The test is empty unless
/// `ENABLE_GC_STATS` is set.
Testing::TestCase testMmuIncludesHelperStalls(
    "threaded-gc-03: the MMU over pauses + outside-pause stalls matches a hand computation",
    []() { G1SyntheticHeapScope g1Synthetic;
#if ENABLE_GC_STATS
        const uint64_t ms = 1000000;
        GCPhaseTotals t;
        t.addPause(0, 10 * ms, 0);        // [0, 10) ms
        t.addStall(20 * ms, 10 * ms);     // [20, 30) ms
        TEST_ASSERT(t.stall_events.size() == 1);
        std::vector<PauseEvent> pauses = t.pause_events;
        std::vector<PauseEvent> both = pauses;
        both.insert(both.end(), t.stall_events.begin(), t.stall_events.end());
        const double u_pause = GCPhaseTotals::mmu(pauses, 100 * ms, 30 * ms);
        const double u_both = GCPhaseTotals::mmu(both, 100 * ms, 30 * ms);
        TEST_ASSERT(std::abs(u_pause - 2.0 / 3.0) < 1e-9);   // the worst 30 ms window holds 10 ms of pause
        TEST_ASSERT(std::abs(u_both - 1.0 / 3.0) < 1e-9);    // [0, 30) ms holds 20 ms of pause and stall
        GCPhaseTotals m;
        m.merge(t);
        TEST_ASSERT(m.stall_events.size() == 1);
#endif
    });

/// Checks that a child forked while the pool's workers are running can post and drain 50 jobs, each of which runs.
///
/// A forked child has none of its parent's threads, so a pool that did not start new workers would leave the jobs
/// unrun and the child blocked. The child is killed, and the test fails, if it has not exited after about 10 s. The
/// parent then posts one more job and waits for it with no time limit, so workers lost in the parent would hang the
/// test. The test is empty on Windows.
Testing::TestCase testHelperPoolSurvivesFork(
    "threaded-gc-03: after fork() the child restarts its helper workers (no lost jobs)",
    []() { G1SyntheticHeapScope g1Synthetic;
#if !defined(_WIN32)
        auto& pool = freshPool(HelperMode::Concurrent, 2);
        FnJob warm([] {});
        pool.post(warm);             // the first post starts the workers
        pool.wait(warm, true);
        std::fflush(stdout);
        pid_t pid = fork();
        if (pid == 0) {
            std::atomic<int> ran{0};
            std::deque<FnJob> jobs;
            for (int i = 0; i < 50; ++i) jobs.emplace_back([&] { ran.fetch_add(1); });
            for (auto& j : jobs) GCHelperPool::instance().post(j);
            GCHelperPool::instance().drain();
            _exit(ran.load() == 50 ? 0 : 3);
        }
        int status = 0;
        for (int i = 0; i < 200; ++i) {
            if (waitpid(pid, &status, WNOHANG) == pid) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            if (i == 199) { kill(pid, SIGKILL); waitpid(pid, &status, 0); TEST_FAIL("child hung after fork"); }
        }
        TEST_ASSERT(WIFEXITED(status) && WEXITSTATUS(status) == 0);
        FnJob after([] {});
        pool.post(after);
        pool.wait(after, true);
        closePool();
#endif
    });
