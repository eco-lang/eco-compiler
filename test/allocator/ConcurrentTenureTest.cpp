// Tests that a tenure job gives the same result beside the running program as inside a pause.
//
// In the region nursery, objects reach the old generation in three steps. A minor collection, the hand-over, gives up a
// whole generation of survivors. A tenure job copies the live ones that are in the nursery, normally into
// old-generation cells reserved for it, its grant. The merge, at the start of the next minor or major collection,
// returns the grant and puts the copies in place of the originals. With `tenure_mode` 1 the job runs inside the
// hand-over pause. With mode 2 it normally runs on the heap's collector threads while the program carries on, and a job
// still running when its results are needed is stopped and finished in the pause, which is called help. A job that
// loses, duplicates or misplaces an object in mode 2 only would otherwise show as rare corruption in a running program,
// so mode 1 is the reference that mode 2 is compared with.
//
// The fixture is `minortest::Workload`, a seeded mutator over a set of rooted slots. Its checksum covers part of what
// is reachable from the slots, down to a fixed depth, and does not depend on addresses. `runScript` runs it and records
// the checksum, the collector's counters, and the address of each copy that the exact engine made. The exact engine is
// the single-threaded one. It is the only one that records copies and the only one that a forced stop or a sleep
// affects. The workload holds boxed Ints and Floats, which compiled programs do not make, so each test opens a
// `G1SyntheticHeapScope` to turn off the checks for them.
//
// What the tests establish:
//   - `testTenureStopResumeSameLayout`: with one minor worker, mode 2 matches mode 1 in every figure `sameRun`
//     compares, placement included, when each job is told to stop after 1, 13 or 5000 items.
//   - `testTenureModesAgreeOnCounters`: the same with no forced stop, for two seeds. With four minor workers, the
//     checksum and the counts match.
//   - `testTenureLateHelpParallel`: the checksum and the counts match when the collector is slowed and four threads
//     are configured to help.
//   - `testTenureForkChild` and `testTenureExitWhileRunning`: a process that forks, or exits, just after a slowed job
//     was launched does not fail, and neither does the forked child.
//   - `testTenureDuringCycle`: the checksum matches when mark cycles of the old generation are forced as well.
//   - `testTenureNegativeControls` and `testTenureBodyRemarkControl`: breaking a step of the collector on purpose makes
//     the process abort.
//   - `testTenureShrinkSkipsGranted`: in mode 1, no grant outlives a major collection.
//   - `testTenureCollectorThreads`: the checksum and the counts match with two and four collector threads.
//   - `testTenureRespawnAndForkStorm`: 100 heaps made and destroyed in turn leave at most two threads behind, and 100
//     forked children collect and exit normally.
//   - `testTenureFifoOrder`: breadth-first order places objects differently but promotes as many, and stopping keeps
//     its placement too.
//   - `testTenureYlosCellReuse`: a large young object placed where a dead one was is not mistaken for it.
//
// Some comparisons are weaker in some builds. Without `ENABLE_GC_STATS` the counts are 0 on both sides, so only the
// checksum and, where compared, the byte totals and the layout can differ. On Windows, which has no `fork`, only
// `testTenureLateHelpParallel`, `testTenureDuringCycle`, `testTenureShrinkSkipsGranted` and `testTenureYlosCellReuse`
// check anything.
//
// Among what is not tested: that a forced stop, a mark cycle, or a job running at a fork or an exit really happened;
// placement with more than one minor worker or collector thread; survivors that age for more than one minor collection;
// and a grant that the old generation cannot make in full.

#include "ConcurrentTenureTest.hpp"

#include <csignal>
#if !defined(_WIN32)
#include <dirent.h>
#endif
#include <thread>
#include <cstdio>
#include <cstdlib>
#include <functional>
#if !defined(_WIN32)
#include <sys/wait.h>
#include <unistd.h>
#endif
#include <vector>

#include "Allocator.hpp"
#include "AllocatorCommon.hpp"
#include "HeapHelpers.hpp"
#include "MinorWorkload.hpp"
#include "NurserySpace.hpp"
#include "OldGenSpace.hpp"
#include "TestHelpers.hpp"
#include "ThreadLocalHeap.hpp"

using namespace Elm;
using namespace Elm::TestHelpers;

namespace {

/// Short name for the access to a nursery's private state.
using NTA = NurserySpaceTestAccess;

/// Returns the tests' heap settings: a region nursery in tenure mode `mode`, with `threads` minor-collection workers
/// and `help_threads` threads to finish a stopped job (0 means the minor's worker count).
///
/// The heap is small, and no space is too small to be collected or tenured by several threads. Objects that hold
/// references and are larger than 8 KiB are allocated outside the nursery. A job still running when its results are
/// needed is stopped and finished in the pause, not waited for.
HeapConfig tenureConfig(uint32_t mode, uint32_t threads = 1, uint32_t help_threads = 1) {
    HeapConfig cfg;
    cfg.alloc_buffer_size          = 32 * 1024;
    cfg.nursery_block_count        = 64;
    cfg.nursery_max_block_count    = 64;
    cfg.initial_old_gen_size       = 256 * 1024;
    cfg.max_heap_size              = 512ULL * 1024 * 1024;
    cfg.large_object_threshold     = 8 * 1024;
    cfg.large_ptr_nursery_max_size = 8 * 1024;
    cfg.decommit_on_oldgen_release = false;
    cfg.old_gen_bitmap_alloc       = true;
    cfg.gc_thread_mode             = 0;
    cfg.gc_minor_threads           = threads;
    cfg.minor_lab_bytes            = 4096;
    cfg.minor_parallel_min_bytes   = 0;
    cfg.nursery_regions            = 1;
    cfg.tenure_mode                = mode;
    cfg.tenure_help                = 1;
    cfg.tenure_help_threads        = help_threads;
    cfg.validate();
    return cfg;
}

/// Returns the calling thread's heap, or null if it has none. Valid until the heap is reset or destroyed.
ThreadLocalHeap* heapOf(Allocator& a) { return AllocatorTestAccess::getThreadHeap(a); }
/// Returns the calling thread's nursery. The thread must have a heap, and the reference is valid as long as that is.
NurserySpace& nurseryOf(Allocator& a) { return heapOf(a)->getNursery(); }
/// Returns the calling thread's old generation, under the same conditions as `nurseryOf`.
OldGenSpace& oldgenOf(Allocator& a) { return heapOf(a)->getOldGen(); }

/// What one run of the script produced.
///
/// `survived`, `promoted`, `minors`, `late` and `stops` stay 0 without `ENABLE_GC_STATS`. `majors` is always 0.
struct Run {
    uint64_t checksum = 0, survived = 0, promoted = 0, minors = 0, majors = 0;
    /// The old generation's bytes in use and committed at the end; the jobs stopped in a pause because they were not
    /// seen to have finished; and the times that a run of a job ended because it was told to stop.
    uint64_t allocated = 0, committed = 0, late = 0, stops = 0;
    /// From `runScript`, the address of each copy the exact engine made, with a marker word before each job. From
    /// `runInChild`, two numbers instead: a hash of those words and how many there were.
    std::vector<uintptr_t> layout;
};

/// Runs the workload with `seed` on a new heap with settings `cfg`, and returns its figures.
///
/// There are 60 rounds of 1500 steps, with an explicit major collection after every 20th unless `majors` is false, then
/// a last minor collection and the merge of its job. The collector may start other collections itself. If `stop_after`
/// is not 0, each job on the exact engine is stopped once when it has done that many items, so a shorter job is not
/// stopped. `sleep_us` is how many microseconds that engine sleeps after each item.
Run runScript(const HeapConfig& cfg, uint64_t seed, uint64_t stop_after, uint64_t sleep_us,
              bool majors = true) {
    auto& a = initAllocator(cfg);
    NurserySpace& ns = nurseryOf(a);
    ns.test_record_layout_ = true;
    ns.test_layout_.clear();
    ns.test_tenure_force_stop_after_ = stop_after;
    ns.test_tenure_sleep_us_ = sleep_us;
    Run r;
    {
        minortest::Workload w(a, 128, seed);
        for (int g = 0; g < 60; ++g) {
            w.run(1500);
            if (majors && g % 20 == 19) a.majorGC();
            r.checksum = r.checksum * 31 + w.checksum();
        }
        a.minorGC();
        r.checksum = r.checksum * 31 + w.checksum();
    }
    NTA::tenureFlush(ns, oldgenOf(a));
    ns.test_tenure_force_stop_after_ = 0;
    ns.test_tenure_sleep_us_ = 0;
    ns.test_record_layout_ = false;
    r.layout = ns.test_layout_;
    ns.test_layout_.clear();
#if ENABLE_GC_STATS
    const GCStats& st = ns.getStats();
    r.survived = st.objects_survived;
    r.promoted = st.objects_promoted;
    r.minors = st.minor_gc_count;
    r.late = st.rg.late;
    r.stops = st.rg.stops;
#endif
    r.allocated = oldgenOf(a).getAllocatedBytes();
    r.committed = oldgenOf(a).getCommittedBytes();
    return r;
}

/// Returns whether `x` and `y` have the same checksum, counts, byte totals and layout. If not, it prints to stderr,
/// after `what`, the counts, the byte totals and the number of `layout` elements of both, and whether the checksums and
/// the layouts agree. `late`, `stops` and `majors` are neither compared nor printed. Both runs must come from the same
/// function, `runScript` or `runInChild`, because the two fill `layout` differently.
[[maybe_unused]] bool sameRun(const Run& x, const Run& y, const char* what) {
    const bool ok = x.checksum == y.checksum && x.survived == y.survived && x.promoted == y.promoted &&
                    x.minors == y.minors && x.allocated == y.allocated && x.committed == y.committed &&
                    x.layout == y.layout;
    if (!ok) {
        std::fprintf(stderr, "%s: checksum %d survived %llu/%llu promoted %llu/%llu minors %llu/%llu "
                     "allocated %llu/%llu committed %llu/%llu layout %zu/%zu same %d\n", what,
                     (int)(x.checksum == y.checksum), (unsigned long long)x.survived,
                     (unsigned long long)y.survived, (unsigned long long)x.promoted,
                     (unsigned long long)y.promoted, (unsigned long long)x.minors,
                     (unsigned long long)y.minors, (unsigned long long)x.allocated,
                     (unsigned long long)y.allocated, (unsigned long long)x.committed,
                     (unsigned long long)y.committed, x.layout.size(), y.layout.size(),
                     (int)(x.layout == y.layout));
    }
    return ok;
}

#if !defined(_WIN32)   // `fork` is POSIX only.
/// Calls `runScript` with the same arguments in a forked child and returns its figures, with the layout as a hash and a
/// length. Fails the test if the child does not deliver them and exit with status 0.
///
/// Each child starts from a copy of this process, so nothing that one run does to its heap reaches the next. The tests
/// compare placement only between runs made here. Placement can depend on the order in which a job meets its start
/// objects, which can depend on the iteration order of the root set, a hash set of slot addresses. `Workload` normally
/// keeps its slots at the same addresses in every run made from one process.
Run runInChild(const HeapConfig& cfg, uint64_t seed, uint64_t stop_after, uint64_t sleep_us,
               bool majors = true) {
    int fds[2];
    if (pipe(fds) != 0) TEST_FAIL("pipe");
    const pid_t pid = fork();
    if (pid == 0) {
        close(fds[0]);
        const Run r = runScript(cfg, seed, stop_after, sleep_us, majors);
        uint64_t h = 1469598103934665603ull;
        for (uintptr_t a : r.layout) { h ^= a; h *= 1099511628211ull; }
        const uint64_t out[11] = {r.checksum, r.survived, r.promoted, r.minors, r.majors, r.allocated,
                                  r.committed, r.late, r.stops, h, r.layout.size()};
        (void)!write(fds[1], out, sizeof out);
        _exit(0);
    }
    close(fds[1]);
    uint64_t in[11] = {};
    const ssize_t got = read(fds[0], in, sizeof in);
    close(fds[0]);
    int status = 0;
    waitpid(pid, &status, 0);
    if (got != static_cast<ssize_t>(sizeof in) || !WIFEXITED(status) || WEXITSTATUS(status) != 0)
        TEST_FAIL("child run failed");
    Run r;
    r.checksum = in[0]; r.survived = in[1]; r.promoted = in[2]; r.minors = in[3]; r.majors = in[4];
    r.allocated = in[5]; r.committed = in[6]; r.late = in[7]; r.stops = in[8];
    r.layout = {static_cast<uintptr_t>(in[9]), static_cast<uintptr_t>(in[10])};
    return r;
}
#endif

}  // namespace

/// Asserts that each mode 2 run with forced stops equals, by `sameRun`, a mode 1 run whose layout is not empty and
/// which, in statistics builds, promoted some objects. It does not assert that a stop happened.
Testing::TestCase testTenureStopResumeSameLayout(
    "threaded-gc-07: a job stopped after k items and finished in the pause places every copy as mode 1",
    []() {
        G1SyntheticHeapScope g1Synthetic;
#if !defined(_WIN32)
        const Run ref = runInChild(tenureConfig(1), 31, 0, 0);
        TEST_ASSERT(ref.layout[1] > 0);
#if ENABLE_GC_STATS
        TEST_ASSERT(ref.promoted > 0);
#endif
        for (uint64_t k : {1ull, 13ull, 5000ull}) {
            const Run m2 = runInChild(tenureConfig(2), 31, k, 0);
            if (!sameRun(m2, ref, "stop/resume")) TEST_FAIL("mode 2 with forced stops differs from mode 1");
        }
#endif
    });

/// Asserts that the modes agree by `sameRun` with one minor worker. With four, where placement depends on the schedule,
/// it asserts only that the checksum and the numbers of survivors, promotions and minor collections agree.
Testing::TestCase testTenureModesAgreeOnCounters(
    "threaded-gc-07: E2 in a unit test: modes 1 and 2 agree on every counter and placement (1 worker)",
    []() {
        G1SyntheticHeapScope g1Synthetic;
#if !defined(_WIN32)
        for (uint64_t seed : {41ull, 42ull}) {
            const Run m1 = runInChild(tenureConfig(1), seed, 0, 0);
            const Run m2 = runInChild(tenureConfig(2), seed, 0, 0);
            if (!sameRun(m2, m1, "modes")) TEST_FAIL("tenure modes 1 and 2 differ");
        }
        const Run a4 = runScript(tenureConfig(1, 4), 43, 0, 0);
        const Run b4 = runScript(tenureConfig(2, 4), 43, 0, 0);
        TEST_ASSERT(a4.checksum == b4.checksum && a4.survived == b4.survived &&
                    a4.promoted == b4.promoted && a4.minors == b4.minors);
#endif
    });

/// Asserts that a mode 2 run whose jobs sleep 20 microseconds after each item agrees with mode 1 in checksum and
/// counts, and, in statistics builds, that a pause had to stop at least one job.
Testing::TestCase testTenureLateHelpParallel(
    "threaded-gc-07: a slowed collector is stopped and its job finished by help (objects equal mode 1)",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        const Run m1 = runScript(tenureConfig(1, 1), 51, 0, 0, /*majors=*/false);
        const Run slow = runScript(tenureConfig(2, 1, 4), 51, 0, 20, /*majors=*/false);
        TEST_ASSERT(slow.checksum == m1.checksum && slow.survived == m1.survived &&
                    slow.promoted == m1.promoted && slow.minors == m1.minors);
#if ENABLE_GC_STATS
        TEST_ASSERT(slow.late > 0);
#endif
    });

/// Asserts that a child forked just after a slowed job was launched finds the parent's checksum unchanged, runs 20 more
/// rounds and exits with status 0. The parent runs the same rounds, and there only a crash or an abort would show a
/// fault: neither process compares the checksums it computes in those rounds.
Testing::TestCase testTenureForkChild(
    "threaded-gc-07: fork while a tenure job runs: parent and child each finish it and continue",
    []() {
        G1SyntheticHeapScope g1Synthetic;
#if !defined(_WIN32)
        auto& a = initAllocator(tenureConfig(2));
        NurserySpace& ns = nurseryOf(a);
        minortest::Workload w(a, 64, 61);
        w.run(5000);
        a.minorGC();
        w.run(5000);
        ns.test_tenure_sleep_us_ = 200;   // meant to keep the next job running at the fork
        a.minorGC();
        ns.test_tenure_sleep_us_ = 0;
        const uint64_t before = w.checksum();
        const pid_t pid = fork();
        if (pid == 0) {
            int ok = 1;
            if (w.checksum() != before) ok = 0;
            for (int g = 0; g < 20 && ok; ++g) {
                w.run(2000);
                a.minorGC();
                (void)w.checksum();
            }
            _exit(ok ? 0 : 3);
        }
        for (int g = 0; g < 20; ++g) {
            w.run(2000);
            a.minorGC();
            (void)w.checksum();
        }
        int status = 0;
        TEST_ASSERT(waitpid(pid, &status, 0) == pid);
        TEST_ASSERT(WIFEXITED(status) && WEXITSTATUS(status) == 0);
#endif
    });

/// Asserts that a child which calls `std::exit(0)` just after a slowed job was launched ends with status 0.
Testing::TestCase testTenureExitWhileRunning(
    "threaded-gc-07: process exit with a running tenure job (a child process) is clean",
    []() {
        G1SyntheticHeapScope g1Synthetic;
#if !defined(_WIN32)
        const pid_t pid = fork();
        if (pid == 0) {
            auto& a = initAllocator(tenureConfig(2));
            NurserySpace& ns = nurseryOf(a);
            minortest::Workload w(a, 64, 71);
            for (int g = 0; g < 6; ++g) {
                w.run(3000);
                a.minorGC();
            }
            ns.test_tenure_sleep_us_ = 500;   // meant to keep the job running at the exit
            w.run(3000);
            a.minorGC();
            std::exit(0);                      // not `_exit`: exit handlers and static destructors must run
        }
        int status = 0;
        TEST_ASSERT(waitpid(pid, &status, 0) == pid);
        TEST_ASSERT(WIFEXITED(status) && WEXITSTATUS(status) == 0);
#endif
    });

namespace {
/// Runs the workload in tenure mode `mode` with `threads` minor workers while concurrent mark cycles are forced, and
/// returns a checksum of the values it saw.
///
/// Every 12th round asks for a mark cycle if none is running. The cycles use two background markers and run in short
/// steps. The last one is finished before the final checksum.
uint64_t cycleScript(uint32_t mode, uint32_t threads) {
    HeapConfig cfg = tenureConfig(mode, threads);
    cfg.incremental_mark = true;
    cfg.incremental_mark_slices = 6;
    cfg.incremental_mark_min_slice_units = 64;
    cfg.gc_mark_threads = 2;
    cfg.conc_mark = 2;
    cfg.conc_mark_threads = 2;
    cfg.conc_mark_assist_lag = 1;
    cfg.validate();
    auto& a = initAllocator(cfg);
    ThreadLocalHeap* h = heapOf(a);
    uint64_t sum = 0;
    {
        minortest::Workload w(a, 128, 81);
        for (int g = 0; g < 60; ++g) {
            w.run(2500);
            if (g % 12 == 0 && !h->getOldGen().cycleActive()) h->test_force_major_trigger_ = true;
            a.minorGC();
            if (g % 10 == 0) sum = sum * 31 + w.checksum();
        }
        while (h->getOldGen().cycleActive()) a.minorGC();
        sum = sum * 31 + w.checksum();
    }
    return sum;
}
}  // namespace

/// Asserts that mode 2, with one and with four minor workers, gives the checksum that mode 1 gives. It does not assert
/// that a job and a mark cycle overlapped.
Testing::TestCase testTenureDuringCycle(
    "threaded-gc-07: tenure jobs (modes 1, 2) under running concurrent mark cycles keep every value",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        const uint64_t ref = cycleScript(1, 1);
        TEST_ASSERT(cycleScript(2, 1) == ref);
        TEST_ASSERT(cycleScript(2, 4) == ref);
    });

// ============================================================================
// Negative controls: each breaks a step of the collector on purpose, in a forked child, and requires the child to die
// by SIGABRT. Which check aborted is printed by the child but not tested.
// ============================================================================
namespace {
#if !defined(_WIN32)
/// Runs the workload in tenure mode `mode` in a forked child, after `arm` has set a test control on the child's
/// allocator, and returns whether the child died by SIGABRT.
///
/// False covers every other end: a normal exit, any other signal, and a child that could not be waited for.
bool childAbortsT(uint32_t mode, const std::function<void(Allocator&)>& arm) {
    const pid_t pid = fork();
    if (pid == 0) {
        auto& a = initAllocator(tenureConfig(mode));
        arm(a);
        minortest::Workload w(a, 128, 3);
        for (int g = 0; g < 30; ++g) {
            w.run(4000);
            a.minorGC();
            (void)w.checksum();
        }
        _exit(0);   // no check aborted
    }
    int status = 0;
    if (waitpid(pid, &status, 0) != pid) return false;
    return WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT;
}
#endif
}  // namespace

/// Asserts, in both modes, that a job which skips every third start object makes the process abort, and that the same
/// run with nothing broken does not die by SIGABRT. In `ECO_HEAP_VALIDATE` builds it also asserts, in mode 1, that a
/// merge which leaves one reference pointing at the original of a promoted object makes the process abort. It breaks
/// nothing in the grants.
Testing::TestCase testTenureNegativeControls(
    "threaded-gc-07: TV1 / TV7 / the body check / TV5 fire on a skipped start, heal, re-mark, grant",
    []() {
        G1SyntheticHeapScope g1Synthetic;
#if !defined(_WIN32)
        for (uint32_t mode : {1u, 2u}) {
            TEST_ASSERT(childAbortsT(mode, [](Allocator& a) { nurseryOf(a).test_tenure_skip_start_every_ = 3; }));
            TEST_ASSERT(!childAbortsT(mode, [](Allocator&) {}));
        }
#if ECO_HEAP_VALIDATE
        TEST_ASSERT(childAbortsT(1, [](Allocator& a) { nurseryOf(a).test_heal_skip_one_ = true; }));
#endif
#endif
    });

/// Asserts that the process aborts when minor collections do not mark the large bodies held by survivors that stay in
/// place. The string here is long enough for its characters to be stored as such a body, outside the nursery. Unmarked,
/// the body is freed while its header is waiting to be promoted, which the merge checks for.
Testing::TestCase testTenureBodyRemarkControl(
    "threaded-gc-07: skipping the hand-over body re-mark is caught at the merge",
    []() {
        G1SyntheticHeapScope g1Synthetic;
#if !defined(_WIN32)
        const pid_t pid = fork();
        if (pid == 0) {
            auto& a = initAllocator(tenureConfig(1));
            nurseryOf(a).test_no_body_remark_ = true;
            std::u16string big(40000, u'q');
            HPointer s = alloc::allocString(big);
            a.getRootSet().addRoot(&s);
            for (int g = 0; g < 4; ++g) {
                for (int i = 0; i < 20000; ++i) (void)alloc::allocInt(i);
                a.minorGC();
            }
            _exit(0);
        }
        int status = 0;
        TEST_ASSERT(waitpid(pid, &status, 0) == pid);
        TEST_ASSERT(WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT);
#endif
    });

/// Asserts, in mode 1, that at most one grant is live after a minor collection and none after a major. At the end it
/// calls `validateTenureBlocks`, which aborts if a block is still marked as granted. Despite the test's name, it
/// asserts nothing about a shrink, and does not look at a block while it is granted.
Testing::TestCase testTenureShrinkSkipsGranted(
    "threaded-gc-07: a granted block is never released, detached or reused before the merge",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& a = initAllocator(tenureConfig(1));
        OldGenSpace& og = oldgenOf(a);
        {
            minortest::Workload w(a, 128, 91);
            for (int g = 0; g < 10; ++g) {
                w.run(3000);
                a.minorGC();
                // The job is done, but its grant is returned only at the merge.
                TEST_ASSERT(og.activeTenureGrants() <= 1);
                a.majorGC();   // merges the job before it marks
                TEST_ASSERT(og.activeTenureGrants() == 0);
            }
        }
        og.validateTenureBlocks("test");
    });


/// Asserts that two and four collector threads, with one and with four minor workers, give mode 1's checksum and
/// counts. Placement is not compared, because it depends on the schedule. Three further runs with four of each are
/// asserted to give one checksum. That a job was stopped is not asserted.
Testing::TestCase testTenureCollectorThreads(
    "threaded-gc-07 L3: B = 2 / 4 collector threads reproduce mode 1's objects (placement free)",
    []() {
        G1SyntheticHeapScope g1Synthetic;
#if !defined(_WIN32)
        for (uint64_t seed : {101ull, 102ull}) {
            const Run m1 = runInChild(tenureConfig(1), seed, 0, 0);
            for (uint32_t B : {2u, 4u}) {
                for (uint32_t n : {1u, 4u}) {
                    HeapConfig cfg = tenureConfig(2, n, /*help_threads=*/0);
                    cfg.tenure_collector_threads = B;
                    cfg.validate();
                    const Run r = runInChild(cfg, seed, 0, 0);
                    if (r.checksum != m1.checksum || r.survived != m1.survived ||
                        r.promoted != m1.promoted || r.minors != m1.minors) {
                        std::fprintf(stderr, "B=%u n=%u seed=%llu: promoted %llu/%llu survived %llu/%llu\n",
                                     B, n, (unsigned long long)seed, (unsigned long long)r.promoted,
                                     (unsigned long long)m1.promoted, (unsigned long long)r.survived,
                                     (unsigned long long)m1.survived);
                        TEST_FAIL("L3 collector threads changed the object class");
                    }
                }
            }
        }
        // The script's major collections stop a job that is still running, and up to four threads then finish it.
        HeapConfig cfg = tenureConfig(2, 4, 0);
        cfg.tenure_collector_threads = 4;
        cfg.validate();
        uint64_t sum = 0;
        for (int rep = 0; rep < 3; ++rep) {
            const Run r = runInChild(cfg, 103, 0, 0);
            if (rep == 0) sum = r.checksum;
            TEST_ASSERT(r.checksum == sum);
        }
#endif
    });

namespace {
#if !defined(_WIN32)
/// Returns the number of threads in this process, or 0 where `/proc/self/task` cannot be read.
size_t threadCount() {
    size_t n = 0;
    if (DIR* d = opendir("/proc/self/task")) {
        while (dirent* e = readdir(d)) if (e->d_name[0] != '.') ++n;
        closedir(d);
    }
    return n;
}
#endif
}  // namespace

/// Asserts that 100 threads, which one after another make a heap, collect and destroy it, leave at most two more
/// threads than there were before, and then that each of 100 children, forked just after a minor collection, runs three
/// more rounds and exits with status 0. The thread count checks nothing where `threadCount` returns 0. No checksum is
/// compared.
Testing::TestCase testTenureRespawnAndForkStorm(
    "threaded-gc-07 E11: 100 spawned heaps and 100 forks in mode 2: no failure, no leaked collector threads",
    []() {
        G1SyntheticHeapScope g1Synthetic;
#if !defined(_WIN32)
        HeapConfig cfg = tenureConfig(2, 1, 0);
        cfg.tenure_collector_threads = 2;
        cfg.validate();
        auto& a = initAllocator(cfg);
        {
            minortest::Workload w(a, 32, 5);
            w.run(2000);
            a.minorGC();
        }
        const size_t threads0 = threadCount();
        // The spawned heaps live beside this thread's heap. A second live heap makes `initThread` abort unless this
        // is set.
        Allocator::instance().allowMultipleMutators(true);
        // Each thread destroys its heap with no collection after the last minor one, so that one's job may still be
        // running.
        for (int it = 0; it < 100; ++it) {
            std::thread t([&] {
                Allocator& al = Allocator::instance();
                al.initThread();
                {
                    // Small, because `cleanupThread` does not release a heap's old-generation blocks: those of all
                    // 100 heaps add up.
                    minortest::Workload w(al, 16, 100 + static_cast<uint64_t>(it));
                    for (int g = 0; g < 3; ++g) {
                        w.run(300);
                        al.minorGC();
                    }
                    (void)w.checksum();
                }
                al.cleanupThread();
            });
            t.join();
        }
        const size_t threads1 = threadCount();
        if (threads1 > threads0 + 2) {
            std::fprintf(stderr, "threads before %zu after %zu\n", threads0, threads1);
            TEST_FAIL("collector threads leaked across spawned heaps");
        }
        int bad = 0;
        minortest::Workload w(a, 64, 6);
        for (int it = 0; it < 100; ++it) {
            w.run(800);
            a.minorGC();
            const pid_t pid = fork();
            if (pid == 0) {
                for (int g = 0; g < 3; ++g) {
                    w.run(800);
                    a.minorGC();
                }
                (void)w.checksum();
                _exit(0);
            }
            int status = 0;
            if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0) ++bad;
        }
        TEST_ASSERT(bad == 0);
#endif
    });

/// Asserts that breadth-first order, in mode 1, gives the checksum and counts of the default depth-first order with a
/// different placement, and that mode 2 in breadth-first order with forced stops after 1 and 37 items equals mode 1 by
/// `sameRun`.
Testing::TestCase testTenureFifoOrder(
    "threaded-gc-07: breadth-first (FIFO) tenure order keeps objects, and stop/resume placement is exact",
    []() {
        G1SyntheticHeapScope g1Synthetic;
#if !defined(_WIN32)
        HeapConfig m1 = tenureConfig(1);
        m1.tenure_fifo_order = true;
        m1.validate();
        HeapConfig m2 = tenureConfig(2);
        m2.tenure_fifo_order = true;
        m2.validate();
        const Run ref_lifo = runInChild(tenureConfig(1), 131, 0, 0);
        const Run ref = runInChild(m1, 131, 0, 0);
        TEST_ASSERT(ref.checksum == ref_lifo.checksum && ref.promoted == ref_lifo.promoted &&
                    ref.survived == ref_lifo.survived && ref.minors == ref_lifo.minors);
        TEST_ASSERT(ref.layout != ref_lifo.layout);   // or the setting had no effect
        for (uint64_t k : {1ull, 37ull}) {
            const Run r = runInChild(m2, 131, k, 0);
            if (!sameRun(r, ref, "fifo stop/resume")) TEST_FAIL("FIFO mode 2 with forced stops differs from FIFO mode 1");
        }
#endif
    });

/// Asserts that a large young object which reuses the cell of a dead one is tenured as itself.
///
/// The nursery lists the large young objects of each generation by address. A major collection can free one, and a new
/// object can be placed in its cell before the next minor collection. If the new object were taken for the dead member,
/// it would be promoted with that member's generation while its children were still in the nursery, and an old object
/// must not refer to a young one. The test arranges the reuse with two arrays, A and then B, and fails if B does not
/// get A's cell. After each of four minor collections it asserts that B, if promoted by then, has no child in the
/// nursery, and after a final major collection that B still holds its Ints. It does not assert that B was promoted.
Testing::TestCase testTenureYlosCellReuse(
    "threaded-gc-07: a new YLOS object in a generation member's freed cell stays young (HEAP_072)",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        auto& a = initAllocator(tenureConfig(1));
        OldGenSpace& og = oldgenOf(a);
        constexpr size_t kElems = 1600;   // 12.8 KB of slots, above the 8 KiB limit for the nursery
        // Returns an array of `kElems` boxed Ints counting up from `base`. The caller must root it.
        auto freshArray = [&](int64_t base) {
            HPointer tmp = alloc::listNil();
            a.getRootSet().addRoot(&tmp);
            std::vector<HPointer> e(kElems);
            for (size_t i = 0; i < kElems; ++i) {
                e[i] = alloc::allocInt(base + static_cast<i64>(i));
                tmp = alloc::cons(alloc::boxed(e[i]), tmp, true);   // keeps the Ints alive
            }
            // Read back from the list, because a collection while it was being built may have moved the Ints.
            size_t i = kElems;
            for (HPointer c = tmp; c.ptr_ind == 0;) {
                Cons* cell = static_cast<Cons*>(a.resolve(c));
                e[--i] = cell->head.p;
                c = cell->tail;
            }
            HPointer arr = alloc::arrayFromPointers(e);
            a.getRootSet().removeRoot(&tmp);
            return arr;
        };

        // A joins a generation at its first minor collection, and then dies. The major collection frees it.
        HPointer A = freshArray(0);
        a.getRootSet().addRoot(&A);
        void* a_obj = a.resolve(A);
        TEST_ASSERT(og.isYoungLarge(a_obj));
        a.minorGC();
        TEST_ASSERT(og.isYoungLarge(a_obj));
        a.getRootSet().removeRoot(&A);
        a.majorGC();
        TEST_ASSERT(!og.isYoungLarge(a_obj));

        // B takes A's cell before the next minor collection.
        HPointer B = freshArray(100000);
        a.getRootSet().addRoot(&B);
        void* b_obj = a.resolve(B);
        if (b_obj != a_obj) {
            a.getRootSet().removeRoot(&B);
            TEST_FAIL("B did not reuse A's cell: the scenario is not exercised");
        }
        // Enough minor collections to hand over and merge A's generation, and then B's.
        for (int m = 0; m < 4; ++m) {
            a.minorGC();
            if (!og.isYoungLarge(b_obj)) {
                ElmArray* arr = static_cast<ElmArray*>(b_obj);
                for (u32 i = 0; i < arr->length; ++i) {
                    void* c = AllocatorTestAccess::fromPointer(arr->elements[i].p);
                    if (a.isInNursery(c)) {
                        a.getRootSet().removeRoot(&B);
                        TEST_FAIL("B was promoted with a child still in the nursery");
                    }
                }
            }
        }
        a.majorGC();
        ElmArray* arr = static_cast<ElmArray*>(a.resolve(B));
        for (u32 i = 0; i < arr->length; ++i) {
            ElmInt* v = static_cast<ElmInt*>(a.resolve(arr->elements[i].p));
            TEST_ASSERT(getHeader(v)->tag == Tag_Int && v->value == 100000 + static_cast<i64>(i));
        }
        a.getRootSet().removeRoot(&B);
    });
