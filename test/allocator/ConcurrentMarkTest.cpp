// Concurrent marking lets background threads mark the old generation while the program runs. What it marks, and every
// decision that follows from the mark, is meant to be the same as when the pauses do all the marking. A race, a lost
// count or a missed hand-over would break that rarely and with no visible sign, so these tests compare the modes with
// each other and hold the background threads back at chosen moments.
//
// Terms. A *mark cycle* starts in the pause called *t0*, at the end of a minor collection. Each later minor ends with
// one *step* of the cycle. With T slices configured, step T is the *closing* step, which finishes the marking, and the
// next minor does the *handoff*, which ends the cycle and begins the sweep. Lack of room or an explicit major ends it
// earlier. A *unit* is one entry scanned by a marker. `conc_mark` selects the mode: 0 marks in slices inside the
// steps, 1 ("sync") marks everything at t0, and 2 marks on a gang of background threads. One launch of that gang, until
// it is joined, is an *episode*. An *assist* is marking that a step does because the background is behind schedule.
// Marker *slots* hold the queues of work: the foreground (in-pause) markers have the first ones, the background markers
// the rest.
//
// The fixture is a heap from `concConfig` holding a pseudo-random graph of old tuples from `buildGraph`. Setting
// `test_bg_hold_` makes the background members wait before they mark, until it is cleared or their episode is stopped;
// a closing step that joins a running episode clears it. Each test opens a `G1SyntheticHeapScope`, in which
// `validateListSlotKind` and `validateCanonicalKinds` check nothing on its thread. The graphs keep their boxed Ints in
// tuples, which those functions do not check.
//
// What the tests establish:
// - The gang runs each member once per launch, for 1 to 8 members; a stop, a fork and the destructor each end a
//   running episode; after a fork both processes can launch again; on Linux the priority is applied.
// - The JSON keys and the environment strings are parsed, some bad values are refused, and the number of background
//   markers is resolved and clamped.
// - Modes 0, 1 and 2 give equal `Decisions`, and mode 2 does with 1, 2, 4 and 8 background markers.
// - A late background is assisted and the handoff stays on schedule; the closing step finishes a held episode; an early
//   background needs no work in the pauses; a stopped episode is launched again.
// - An explicit major during a held episode ends the cycle, and so does old-generation pressure. After a heap reset
//   during a held episode the new heap has no cycle and no episode. After a fork during an episode both processes
//   finish the cycle with as many units as in mode 0.
// - Tuples allocated during a cycle and kept still resolve after two handoffs, and in those that still have a tuple's
//   tag the boxed Int is still an Int, in the expected range.
// - Mode 1 leaves no grey work after t0 and makes no gang; mode 2 gives the grey work of t0 to the background slots
//   only; with incremental marking off no gang is made.
// - Negative controls: a hook breaks one rule in a forked child, and the test requires that this is noticed. One of
//   them only prints how often it was.
//
// Some checks depend on the build and the platform. The counts of assists, joins and relaunches are checked only with
// `ENABLE_GC_STATS`. Three controls do nothing without `ECO_HEAP_VALIDATE`. The tests that fork do nothing on Windows.
//
// Among what is not tested: the exact values and the String contents of objects allocated during a cycle; that
// promotions really overlapped a running background marker; how long any pause takes.

#include "ConcurrentMarkTest.hpp"

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <random>
#include <stdexcept>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sched.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "Allocator.hpp"
#include "AllocatorCommon.hpp"
#include "GCHelperPool.hpp"
#include "GCStats.hpp"
#include "Heap.hpp"
#include "HeapConfigJson.hpp"
#include "HeapHelpers.hpp"
#include "MarkWork.hpp"
#include "OldGenSpace.hpp"
#include "TestHelpers.hpp"
#include "ThreadLocalHeap.hpp"

using namespace Elm;
using namespace Elm::TestHelpers;

namespace {

/// Access to the old generation's private state, for tests.
using OA = OldGenSpaceTestAccess;
/// Where a mark cycle is: none, marking, or waiting for its handoff.
using CS = OldGenSpace::CycleState;
/// Where a cycle's background episode is.
using BE = OldGenSpace::BgEpisode;
/// The number of bytes in a kibibyte.
constexpr size_t KiB = 1024;
/// The number of bytes in a mebibyte.
constexpr size_t MiB = 1024 * 1024;

/// Returns a validated configuration for a small heap with a fixed nursery of eight 32 KiB blocks and incremental
/// marking on.
///
/// `mode` is `conc_mark`: 0 marks in pause slices, 1 marks everything at t0, 2 marks in the background. `fg` and `bg`
/// are the numbers of foreground and background markers; `bg` counts only in mode 2, where 0 means automatic.
/// `slices` is T, the number of steps up to and including the closing one.
HeapConfig concConfig(uint32_t mode, uint32_t fg = 2, uint32_t bg = 2, uint32_t slices = 8) {
    HeapConfig cfg;
    cfg.alloc_buffer_size          = 32 * KiB;
    cfg.nursery_block_count        = 8;
    cfg.nursery_max_block_count    = 8;
    cfg.initial_old_gen_size       = 256 * KiB;
    cfg.max_heap_size              = 512ULL * MiB;
    cfg.large_object_threshold     = 8 * KiB;
    cfg.large_ptr_nursery_divisor  = 8;
    cfg.decommit_on_oldgen_release = false;
    cfg.gc_thread_mode             = 0;
    cfg.incremental_mark           = true;
    cfg.incremental_mark_slices    = slices;
    cfg.incremental_mark_min_slice_units = 64;
    cfg.gc_mark_threads            = fg;
    cfg.conc_mark                  = mode;
    cfg.conc_mark_threads          = bg;
    cfg.conc_mark_priority         = 0;     // so that the members do not starve on a loaded machine
    cfg.validate();
    return cfg;
}

/// A scope in which `ECO_GC_CONC_MARK` and `ECO_GC_CONC_MARK_THREADS` are unset.
///
/// The destructor restores the values found at construction. It is a precaution: `initAllocator` gives the heap the
/// test's own configuration, to which these variables are not applied. Do not copy one: each copy would restore them.
struct EnvGuard {
    std::string m, t;
    bool hm = false, ht = false;
    /// Saves both variables and unsets them.
    EnvGuard() {
        if (const char* v = std::getenv("ECO_GC_CONC_MARK")) { m = v; hm = true; }
        if (const char* v = std::getenv("ECO_GC_CONC_MARK_THREADS")) { t = v; ht = true; }
        unsetenv("ECO_GC_CONC_MARK");
        unsetenv("ECO_GC_CONC_MARK_THREADS");
    }
    ~EnvGuard() {
        if (hm) setenv("ECO_GC_CONC_MARK", m.c_str(), 1);
        if (ht) setenv("ECO_GC_CONC_MARK_THREADS", t.c_str(), 1);
    }
};

/// Returns the calling thread's heap, which the next `initAllocator` destroys.
ThreadLocalHeap* tlh(Allocator& a) { return AllocatorTestAccess::getThreadHeap(a); }
/// Returns the calling thread's old generation, which the next `initAllocator` destroys.
OldGenSpace& og(Allocator& a) { return tlh(a)->getOldGen(); }

/// A heap word registered as a GC root by its address, from construction to destruction.
///
/// The collector keeps `h` up to date when it moves the object. `Root` cannot be copied, and the destructor removes the
/// root from the root set of the heap that is current then.
struct Root {
    Allocator& a;   ///< Not owned; must outlive this object.
    HPointer h;
    /// Registers `v` as a root of the calling thread's heap.
    Root(Allocator& alloc, HPointer v) : a(alloc), h(v) { a.getRootSet().addRoot(&h); }
    ~Root() { a.getRootSet().removeRoot(&h); }
    Root(const Root&) = delete;
    Root& operator=(const Root&) = delete;
};

/// Runs minor collections until no mark cycle is active; none if none is. Throws `std::runtime_error` if a cycle is
/// still active after more than 100,000 of them.
void runToHandoff(Allocator& a) {
    for (int g = 0; OA::cycleActive(og(a)); ++g) {
        if (g > 100000) throw std::runtime_error("cycle never handed off");
        a.minorGC();
    }
}
/// Finishes any active mark cycle, then runs one minor collection that is forced to start a new one. With incremental
/// marking off that minor runs a whole major instead, and no cycle is active on return.
void startCycle(Allocator& a) {
    runToHandoff(a);
    tlh(a)->test_force_major_trigger_ = true;
    a.minorGC();
}
/// Makes the background members of the cycle that `startCycle` starts next wait before they mark, until `test_bg_hold_`
/// is cleared or their episode is stopped.
///
/// A cycle that the build of the graph started is finished first. `startCycle` would otherwise run it to its handoff,
/// and a closing step that joins a running episode clears the hold, so the members of the forced cycle would not wait.
/// Callers assert that the hold is still set after `startCycle`.
void holdNextCycle(Allocator& a) {
    runToHandoff(a);
    og(a).test_bg_hold_.store(true);
}

/// Returns the value of the boxed Int `hp`. Throws `std::runtime_error` if `hp` is not one.
i64 intValue(Allocator& a, HPointer hp) {
    void* obj = a.resolve(hp);
    if (!obj || getHeader(obj)->tag != Tag_Int) throw std::runtime_error("expected an Int");
    return static_cast<ElmInt*>(obj)->value;
}

/// Waits, outside any pause, until no episode is running or every member of the running one has returned. Returns
/// false if neither holds after `ms` polls, which are at least a millisecond apart.
bool waitBackground(Allocator& a, int ms = 20000) {
    for (int i = 0; i < ms; ++i) {
        if (OA::bgEpisode(og(a)) != BE::Running || OA::bgFinishedApprox(og(a))) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}

/// Builds a graph of `n` old `Tuple2` nodes, determined by `seed`, and returns the address of every node.
///
/// Each field of a node refers to one of the 64 nodes built before it, or to a new boxed Int where the draw goes back
/// past the first node. `roots` is replaced by `n_roots` nodes drawn at random, with repeats possible. They are not
/// registered as roots: the caller must do that before the next collection, or the graph may be freed. The addresses
/// are not updated by a collection, and one whose node has been freed may be reused. Throws `std::runtime_error` if
/// the last node built is still in the nursery.
///
/// The build runs minor collections, so a mark cycle may be active when it returns.
std::vector<void*> buildGraph(Allocator& a, size_t n, uint64_t seed,
                              std::vector<HPointer>& roots, size_t n_roots) {
    std::mt19937_64 rng(seed);
    Root list(a, alloc::listNil());
    std::vector<HPointer> nodes;
    for (size_t i = 0; i < n; ++i) {
        HPointer x, y;
        {
            HPointer c = list.h;
            const size_t kx = rng() % 64, ky = rng() % 64;
            x = alloc::listNil();
            y = alloc::listNil();
            for (size_t k = 0; k < 64 && !alloc::isNil(c); ++k) {
                Cons* cell = static_cast<Cons*>(a.resolve(c));
                if (k == kx) x = cell->head.p;
                if (k == ky) y = cell->head.p;
                c = cell->tail;
            }
        }
        if (alloc::isNil(x)) x = alloc::allocInt(static_cast<i64>(i));
        Root rx(a, x);
        Root ry(a, alloc::isNil(y) ? alloc::allocInt(-static_cast<i64>(i)) : y);
        HPointer t = alloc::tuple2(alloc::boxed(rx.h), alloc::boxed(ry.h), 0);
        list.h = alloc::cons(alloc::boxed(t), list.h, true);
    }
    promoteToOldGen(a);
    std::vector<void*> addrs;
    for (HPointer c = list.h; !alloc::isNil(c);) {
        Cons* cell = static_cast<Cons*>(a.resolve(c));
        nodes.push_back(cell->head.p);
        addrs.push_back(a.resolve(cell->head.p));
        c = cell->tail;
    }
    if (a.isInNursery(addrs.front())) throw std::runtime_error("graph not promoted");
    roots.clear();
    for (size_t r = 0; r < n_roots; ++r) roots.push_back(nodes[rng() % nodes.size()]);
    return addrs;
}

/// What the collector decided in one run of `graphScenario`, which must not depend on the marking mode or on the number
/// of background markers.
struct Decisions {
    std::vector<uint8_t> marked;           ///< Per graph node, 1 if marked when the first cycle's marking ended.
    std::vector<uint64_t> cycle_units;     ///< The mark units of each cycle.
    std::vector<size_t> major_live, post_sweep;   ///< Per cycle: live bytes marked; baseline of the next trigger.
    uint64_t traced = 0;                   ///< Live bytes the markers counted in the first cycle.
    /// Returns whether every recorded value is the same.
    bool operator==(const Decisions& o) const {
        return marked == o.marked && cycle_units == o.cycle_units &&
               major_live == o.major_live && post_sweep == o.post_sweep && traced == o.traced;
    }
};

/// Runs `cycles` forced mark cycles over a graph of `n` nodes in a new heap, and returns what the collector decided.
///
/// `mode`, `bg` and `slices` are as for `concConfig`, with two foreground markers. The graph is the same for equal `n`.
/// Each step's minor collection is preceded by the allocation of 200 Ints that nothing refers to.
Decisions graphScenario(uint32_t mode, uint32_t bg, size_t n, int cycles, uint32_t slices = 8) {
    auto& a = initAllocator(concConfig(mode, 2, bg, slices));
    std::vector<HPointer> roots;
    std::vector<void*> addrs = buildGraph(a, n, 4321, roots, 40);
    for (auto& r : roots) a.getRootSet().addRoot(&r);
    Decisions d;
    for (int c = 0; c < cycles; ++c) {
        startCycle(a);
        while (OA::cycleState(og(a)) == CS::Marking) {
            for (int i = 0; i < 200; ++i) (void)alloc::allocInt(i);
            a.minorGC();
        }
        if (c == 0) {
            for (void* p : addrs) d.marked.push_back(OA::isMarked(og(a), p) ? 1 : 0);
            d.traced = OA::markLiveSum(og(a));
        }
        runToHandoff(a);
        d.cycle_units.push_back(OA::prevCycleUnits(og(a)));
        d.major_live.push_back(OA::majorLive(og(a)));
        d.post_sweep.push_back(OA::postSweepLive(og(a)));
    }
    for (auto& r : roots) a.getRootSet().removeRoot(&r);
    return d;
}

#if !defined(_WIN32)
/// Runs `fn` in a forked child and returns the child's wait status.
///
/// The child exits with `fn`'s result, or with 4 if `fn` throws. Its stderr goes to `/dev/null` unless
/// `ECO_TEST_CHILD_STDERR` is set. The result of `fork` is not checked for failure.
int runInChild(const std::function<int()>& fn) {
    std::fflush(stdout);
    std::fflush(stderr);
    pid_t pid = fork();
    if (pid == 0) {
        if (std::getenv("ECO_TEST_CHILD_STDERR") == nullptr) {
            int fd = open("/dev/null", O_WRONLY);
            if (fd >= 0) dup2(fd, 2);
        }
        int rc = 3;
        try {
            rc = fn();
        } catch (...) {
            rc = 4;
        }
        _exit(rc);
    }
    int st = 0;
    waitpid(pid, &st, 0);
    return st;
}
#endif

#if ENABLE_GC_STATS
/// Returns the concurrent-marking counters of the current heap, which accumulate over its life. Valid until the next
/// `initAllocator`.
const ConcMarkStats& cm(Allocator& a) { return og(a).getStats().cm; }
/// Returns the mark-cycle counters of the current heap, which accumulate over its life. Valid until the next
/// `initAllocator`.
const IncrMarkStats& im(Allocator& a) { return og(a).getStats().im; }
#endif

}  // namespace

// ============================================================================
// The gang of background threads, without a heap
// ============================================================================

/// Launches and joins a gang 300 times for each size from 1 to 8. Checks that each member index ran once and no other
/// ran, and that `running` is true between the launch and the join and false after it.
Testing::TestCase testBgGangLaunchJoinEveryMemberOnce(
    "threaded-gc-05c: GCBackgroundGang runs every member once per launch",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        for (unsigned m = 1; m <= 8; ++m) {
            gc::GCBackgroundGang::Options o;
            o.members = m;
            gc::GCBackgroundGang g(o);
            struct Ctx { std::atomic<uint32_t> hits[8]; std::atomic<uint32_t> returned{0}; } ctx;
            std::atomic<bool> stop{false};
            for (int r = 0; r < 300; ++r) {
                for (auto& h : ctx.hits) h.store(0);
                ctx.returned.store(0);
                g.launch([](void* c, unsigned i) {
                    auto* x = static_cast<Ctx*>(c);
                    x->hits[i].fetch_add(1);
                    x->returned.fetch_add(1);
                }, &ctx, &stop);
                TEST_ASSERT(g.running());
                g.join();
                TEST_ASSERT(!g.running());
                TEST_ASSERT(ctx.returned.load() == m);
                for (unsigned i = 0; i < 8; ++i) TEST_ASSERT(ctx.hits[i].load() == (i < m ? 1u : 0u));
            }
        }
    });

/// Checks that `stopAndJoin` ends an episode whose four members spin until the stop flag is set. How long it takes is
/// not checked.
Testing::TestCase testBgGangStopAndJoinBounded(
    "threaded-gc-05c: GCBackgroundGang stopAndJoin stops spinning members",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        gc::GCBackgroundGang::Options o;
        o.members = 4;
        gc::GCBackgroundGang g(o);
        std::atomic<bool> stop{false};
        g.launch([](void* c, unsigned) {
            auto* s = static_cast<std::atomic<bool>*>(c);
            while (!s->load(std::memory_order_acquire)) std::this_thread::yield();
        }, &stop, &stop);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        TEST_ASSERT(!g.finishedApprox());
        // If the members were never signalled, this call would hang rather than fail an assertion.
        g.stopAndJoin();
        TEST_ASSERT(!g.running());
    });

/// Checks that each of two members has nice value 10 when the gang's priority is 10, and the `SCHED_IDLE` policy when
/// it is 20. That the priority is set only once is not checked. Does nothing except on Linux.
Testing::TestCase testBgGangPriorityApplied(
    "threaded-gc-05c: GCBackgroundGang applies its priority once per thread",
    []() {
        G1SyntheticHeapScope g1Synthetic;
#if defined(__linux__)
        for (int prio : {10, 20}) {
            gc::GCBackgroundGang::Options o;
            o.members = 2;
            o.priority = prio;
            gc::GCBackgroundGang g(o);
            std::atomic<bool> stop{false};
            g.launch([](void*, unsigned) {}, nullptr, &stop);
            g.join();
            const std::vector<long> tids = g.memberTids();
            TEST_ASSERT(tids.size() == 2);
            for (long tid : tids) {
                TEST_ASSERT(tid > 0);
                if (prio <= 19) {
                    errno = 0;
                    const int p = getpriority(PRIO_PROCESS, static_cast<id_t>(tid));
                    TEST_ASSERT(errno == 0 && p == prio);
                } else {
                    TEST_ASSERT(sched_getscheduler(static_cast<pid_t>(tid)) == SCHED_IDLE);
                }
            }
        }
#endif
    });

/// Forks while three members spin. Checks that the episode is stopped in both processes, and that a new launch in each
/// runs all three members. Does nothing on Windows.
Testing::TestCase testBgGangForkWhileRunning(
    "threaded-gc-05c: fork stops a running GCBackgroundGang; both sides relaunch",
    []() {
        G1SyntheticHeapScope g1Synthetic;
#if !defined(_WIN32)
        gc::GCBackgroundGang::Options o;
        o.members = 3;
        gc::GCBackgroundGang g(o);
        std::atomic<bool> stop{false};
        auto spin = [](void* c, unsigned) {
            auto* s = static_cast<std::atomic<bool>*>(c);
            while (!s->load(std::memory_order_acquire)) std::this_thread::yield();
        };
        g.launch(spin, &stop, &stop);
        const int st = runInChild([&]() -> int {
            if (g.running()) return 1;          // the fork's prepare handler stopped it
            std::atomic<bool> s2{false};
            std::atomic<uint32_t> n{0};
            g.launch([](void* c, unsigned) { static_cast<std::atomic<uint32_t>*>(c)->fetch_add(1); },
                     &n, &s2);
            g.join();
            return n.load() == 3 ? 0 : 2;
        });
        TEST_ASSERT(WIFEXITED(st) && WEXITSTATUS(st) == 0);
        TEST_ASSERT(!g.running());
        TEST_ASSERT(g.stats().fork_stops.load() >= 1);
        stop.store(false);
        std::atomic<uint32_t> n{0};
        g.launch([](void* c, unsigned) { static_cast<std::atomic<uint32_t>*>(c)->fetch_add(1); },
                 &n, &stop);
        g.join();
        TEST_ASSERT(n.load() == 3);
#endif
    });

/// Destroys a gang whose four members spin until stopped, and checks that all four had returned.
Testing::TestCase testBgGangDestructorStops(
    "threaded-gc-05c: destroying a running GCBackgroundGang stops and joins it",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        std::atomic<bool> stop{false};
        std::atomic<uint32_t> exited{0};
        struct Ctx { std::atomic<bool>* s; std::atomic<uint32_t>* e; } ctx{&stop, &exited};
        {
            gc::GCBackgroundGang::Options o;
            o.members = 4;
            gc::GCBackgroundGang g(o);
            g.launch([](void* c, unsigned) {
                auto* x = static_cast<Ctx*>(c);
                while (!x->s->load(std::memory_order_acquire)) std::this_thread::yield();
                x->e->fetch_add(1);
            }, &ctx, &stop);
        }
        TEST_ASSERT(exited.load() == 4);
    });

// ============================================================================
// Configuration
// ============================================================================

/// Checks three `HeapConfig` defaults against their constants, that eight JSON keys reach their fields, and that
/// `validate` refuses one out-of-range value for each of six fields.
Testing::TestCase testConcMarkConfigJson(
    "threaded-gc-05c: conc_mark_* and Part B JSON keys and validation",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        HeapConfig def;
        TEST_ASSERT(def.conc_mark == CONC_MARK);
        TEST_ASSERT(def.conc_mark_threads_cap == CONC_MARK_THREADS_CAP);
        TEST_ASSERT(def.major_gc_headroom_margin == MAJOR_GC_HEADROOM_MARGIN);
        // The system temp directory, not /tmp: Windows has no /tmp.
        const std::string path_s =
            (std::filesystem::temp_directory_path() / "eco-05c-conc-mark-config.json").string();
        const char* path = path_s.c_str();
        {
            std::ofstream f(path);
            f << R"({"conc_mark": 2, "conc_mark_threads": 5, "conc_mark_threads_cap": 7,
                    "conc_mark_priority": 19, "conc_mark_assist_lag": 9,
                    "major_gc_headroom_margin": 1.5, "major_gc_live_budget_paced": true,
                    "major_gc_garbage_backstop": 0.85})";
        }
        HeapConfig c;
        applyHeapConfigJsonFile(c, path);
        c.validate();
        TEST_ASSERT(c.conc_mark == 2 && c.conc_mark_threads == 5 && c.conc_mark_threads_cap == 7);
        TEST_ASSERT(c.conc_mark_priority == 19 && c.conc_mark_assist_lag == 9);
        TEST_ASSERT(c.major_gc_headroom_margin == 1.5 && c.major_gc_live_budget_paced);
        TEST_ASSERT(c.major_gc_garbage_backstop > 0.84f && c.major_gc_garbage_backstop < 0.86f);
        std::remove(path);
        auto rejects = [](auto mutate) {
            HeapConfig x;
            mutate(x);
            try { x.validate(); } catch (const std::invalid_argument&) { return true; }
            return false;
        };
        TEST_ASSERT(rejects([](HeapConfig& x) { x.conc_mark = 3; }));
        TEST_ASSERT(rejects([](HeapConfig& x) { x.conc_mark_threads = 64; }));
        TEST_ASSERT(rejects([](HeapConfig& x) { x.conc_mark_threads_cap = 0; }));
        TEST_ASSERT(rejects([](HeapConfig& x) { x.conc_mark_priority = 21; }));
        TEST_ASSERT(rejects([](HeapConfig& x) { x.major_gc_headroom_margin = 9.0; }));
        TEST_ASSERT(rejects([](HeapConfig& x) { x.major_gc_garbage_backstop = 0.5f; }));
    });

/// Checks that `applyConcMarkEnv` overwrites the mode and the thread count, leaves the thread count alone when given
/// null for it, and throws on two bad modes and two bad thread counts. The strings are passed directly: no environment
/// variable is read.
Testing::TestCase testConcMarkEnvOverrides(
    "threaded-gc-05c: ECO_GC_CONC_MARK / ECO_GC_CONC_MARK_THREADS parse and win",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        HeapConfig c;
        applyConcMarkEnv(c, "2", "6");
        TEST_ASSERT(c.conc_mark == 2 && c.conc_mark_threads == 6);
        applyConcMarkEnv(c, "1", nullptr);
        TEST_ASSERT(c.conc_mark == 1 && c.conc_mark_threads == 6);
        auto throws = [](const char* m, const char* t) {
            HeapConfig x;
            try { applyConcMarkEnv(x, m, t); } catch (const std::invalid_argument&) { return true; }
            return false;
        };
        TEST_ASSERT(throws("3", nullptr));
        TEST_ASSERT(throws("22", nullptr));
        TEST_ASSERT(throws(nullptr, "64"));
        TEST_ASSERT(throws(nullptr, "x"));
    });

/// Checks the number of background markers: the configured count, the count cut to keep foreground and background
/// markers together at 64, and 0 in modes 0 and 1 and with incremental marking off.
///
/// On Linux, if this thread may use at least three CPUs, it is restricted to three for a moment, and the automatic
/// count must then be 2.
Testing::TestCase testConcMarkThreadsResolution(
    "threaded-gc-05c: background marker count resolution and clamping",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        HeapConfig c = concConfig(2, 4, 3);
        TEST_ASSERT(OldGenSpace::resolveConcMarkThreads(c, 4) == 3);
        TEST_ASSERT(OldGenSpace::resolveConcMarkThreads(c, 62) == 2);   // 62 + 2 = 64, the limit
        c.conc_mark = 0;
        TEST_ASSERT(OldGenSpace::resolveConcMarkThreads(c, 4) == 0);
        c.conc_mark = 1;
        TEST_ASSERT(OldGenSpace::resolveConcMarkThreads(c, 4) == 0);
        c.conc_mark = 2;
        c.incremental_mark = false;
        TEST_ASSERT(OldGenSpace::resolveConcMarkThreads(c, 4) == 0);
#if defined(__linux__)
        c.incremental_mark = true;
        c.conc_mark_threads = 0;       // auto: min(cap, CPUs - 1)
        c.conc_mark_threads_cap = 8;
        cpu_set_t old;
        CPU_ZERO(&old);
        if (sched_getaffinity(0, sizeof old, &old) == 0 && CPU_COUNT(&old) >= 3) {
            cpu_set_t three;
            CPU_ZERO(&three);
            int got = 0;
            for (int cpu = 0; cpu < CPU_SETSIZE && got < 3; ++cpu) {
                if (CPU_ISSET(cpu, &old)) { CPU_SET(cpu, &three); ++got; }
            }
            sched_setaffinity(0, sizeof three, &three);
            const unsigned b = OldGenSpace::resolveConcMarkThreads(c, 2);
            sched_setaffinity(0, sizeof old, &old);
            TEST_ASSERT(b == 2);
        }
#endif
    });

// ============================================================================
// Mark cycles
// ============================================================================

/// Checks that modes 2 (with four background markers) and 1 give the same `Decisions` as mode 0, over two cycles of a
/// graph of 60,000 nodes.
Testing::TestCase testConcMarkMatchesPauseMark(
    "threaded-gc-05c: mode 2 marks exactly what mode 0 marks (same decisions)",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        EnvGuard env;
        const Decisions ref = graphScenario(0, 0, 60000, 2);
        const Decisions got = graphScenario(2, 4, 60000, 2);
        TEST_ASSERT(got == ref);
        const Decisions sync = graphScenario(1, 0, 60000, 2);
        TEST_ASSERT(sync == ref);
    });

/// Allocates tuples of a short String and an Int, keeping one in eight, and Strings of 6,000 units, keeping all, during
/// a cycle whose background members are held for its first two minors, then runs a second cycle.
///
/// Checks that the episode was running and held at the start, that every kept object still resolves afterwards, and
/// that in each one that still has a tuple's tag, at least one, the second field is a boxed Int from 0 to 999,999. The
/// exact Int is not compared, nor are the Strings, and nothing checks that a promotion overlapped a member that was
/// marking.
Testing::TestCase testConcMarkRunsDuringMinorGCs(
    "threaded-gc-05c: background marking runs while minors promote into the old gen",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        EnvGuard env;
        auto& a = initAllocator(concConfig(2, 2, 2, 16));
        std::vector<HPointer> roots;
        buildGraph(a, 40000, 99, roots, 40);
        for (auto& r : roots) a.getRootSet().addRoot(&r);
        // Holding the members for two minors makes the episode more likely to overlap promotions.
        holdNextCycle(a);
        startCycle(a);
        TEST_ASSERT(og(a).test_bg_hold_.load());
        TEST_ASSERT(OA::bgEpisode(og(a)) == BE::Running);
        std::vector<std::unique_ptr<Root>> keep;
        std::mt19937_64 rng(5);
        int k = 0;
        while (OA::cycleState(og(a)) == CS::Marking) {
            if (k == 2) og(a).test_bg_hold_.store(false);
            for (int i = 0; i < 64; ++i) {
                const size_t len = 1 + rng() % 40;
                std::vector<u16> buf(len, static_cast<u16>('a' + (i % 26)));
                HPointer s = alloc::allocString(buf.data(), buf.size());
                HPointer t = alloc::tuple2(alloc::boxed(s), alloc::boxed(alloc::allocInt(k * 1000 + i)), 0);
                if (i % 8 == 0) keep.push_back(std::make_unique<Root>(a, t));
            }
            if (k % 3 == 0) {
                std::vector<u16> big(6000, static_cast<u16>('Z'));
                keep.push_back(std::make_unique<Root>(a, alloc::allocString(big.data(), big.size())));
            }
            a.minorGC();
            ++k;
        }
        runToHandoff(a);
        startCycle(a);
        runToHandoff(a);
        int checked = 0;
        for (auto& r : keep) {
            void* obj = a.resolve(r->h);
            TEST_ASSERT(obj != nullptr);
            if (getHeader(obj)->tag == Tag_Tuple2) {
                Tuple2* t = static_cast<Tuple2*>(obj);
                const i64 v = intValue(a, t->b.p);
                TEST_ASSERT(v >= 0 && v < 1000000);
                ++checked;
            }
        }
        TEST_ASSERT(checked > 0);
        for (auto& r : roots) a.getRootSet().removeRoot(&r);
    });

/// Checks that mode 2 gives the same `Decisions` as mode 0 with 1, 2, 4 and 8 background markers, over three cycles of
/// a graph of 30,000 nodes.
Testing::TestCase testConcMarkUnitsExactAcrossB(
    "threaded-gc-05c: decisions and cycle units identical at every B and mode",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        EnvGuard env;
        const Decisions ref = graphScenario(0, 0, 30000, 3);
        for (uint32_t b : {1u, 2u, 4u, 8u}) {
            TEST_ASSERT(graphScenario(2, b, 30000, 3) == ref);
        }
    });

/// Holds the background members until 15 of a cycle's 16 steps are done. Checks that the handoff still comes at the
/// 17th minor after t0 and that the cycle marks as many units as in mode 0. With `ENABLE_GC_STATS`, also checks that at
/// least one assist was made.
Testing::TestCase testConcMarkAssistWhenLate(
    "threaded-gc-05c: a held background gets assists; the handoff stays at T + 1",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        EnvGuard env;
        const Decisions ref = graphScenario(0, 0, 60000, 1, 16);
        HeapConfig cfg = concConfig(2, 2, 2, 16);
        cfg.conc_mark_assist_lag = 2;
        cfg.incremental_mark_min_slice_units = 16;
        auto& a = initAllocator(cfg);
        std::vector<HPointer> roots;
        buildGraph(a, 60000, 4321, roots, 40);
        for (auto& r : roots) a.getRootSet().addRoot(&r);
        holdNextCycle(a);   // before the count is read: finishing a cycle of the build may assist
#if ENABLE_GC_STATS
        const uint64_t assists0 = cm(a).assists;
#endif
        startCycle(a);
        TEST_ASSERT(og(a).test_bg_hold_.load());
        uint32_t handoff_k = 0;
        while (OA::cycleActive(og(a))) {
            if (OA::cycleK(og(a)) == 15) og(a).test_bg_hold_.store(false);
            const uint32_t k = OA::cycleK(og(a));
            for (int i = 0; i < 200; ++i) (void)alloc::allocInt(i);
            a.minorGC();
            if (!OA::cycleActive(og(a))) handoff_k = k + 1;
        }
        TEST_ASSERT(handoff_k == 17);                     // 16 slices + 1
        TEST_ASSERT(OA::prevCycleUnits(og(a)) == ref.cycle_units[0]);
#if ENABLE_GC_STATS
        TEST_ASSERT(cm(a).assists > assists0);
#endif
        for (auto& r : roots) a.getRootSet().removeRoot(&r);
    });

/// Leaves the background members held until the closing step releases them, with assists ruled out by the lag. Checks
/// that the cycle marks as many units as in mode 0. With `ENABLE_GC_STATS`, also checks that one closing step had work
/// and that no assist was made.
Testing::TestCase testConcMarkClosingJoinsRunningEpisode(
    "threaded-gc-05c: the closing step joins a running episode until termination",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        EnvGuard env;
        const Decisions ref = graphScenario(0, 0, 40000, 1, 6);
        HeapConfig cfg = concConfig(2, 2, 2, 6);
        cfg.conc_mark_assist_lag = 4096;    // more than the slices, so no step assists
        auto& a = initAllocator(cfg);
        std::vector<HPointer> roots;
        buildGraph(a, 40000, 4321, roots, 40);
        for (auto& r : roots) a.getRootSet().addRoot(&r);
        runToHandoff(a);
#if ENABLE_GC_STATS
        const uint64_t c0 = cm(a).closings_with_work;
        const uint64_t a0 = cm(a).assists;
#endif
        og(a).test_bg_hold_.store(true);        // released by the closing step
        startCycle(a);
        while (OA::cycleActive(og(a))) {
            for (int i = 0; i < 200; ++i) (void)alloc::allocInt(i);
            a.minorGC();
        }
        TEST_ASSERT(OA::prevCycleUnits(og(a)) == ref.cycle_units[0]);
#if ENABLE_GC_STATS
        TEST_ASSERT(cm(a).closings_with_work == c0 + 1);
        TEST_ASSERT(cm(a).assists == a0);
#endif
        for (auto& r : roots) a.getRootSet().removeRoot(&r);
    });

/// Lets the background members finish before the first step. With `ENABLE_GC_STATS`, checks that no step assisted, that
/// no closing step had work, and that the marking was counted as finished in the first quarter of the cycle. Without
/// it, checks only that the members finish.
Testing::TestCase testConcMarkNoAssistWhenOnTime(
    "threaded-gc-05c: a background that finishes early needs no in-pause work",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        EnvGuard env;
        auto& a = initAllocator(concConfig(2, 2, 2, 16));
        std::vector<HPointer> roots;
        buildGraph(a, 20000, 7, roots, 20);
        for (auto& r : roots) a.getRootSet().addRoot(&r);
        runToHandoff(a);            // the build may have started a cycle
#if ENABLE_GC_STATS
        const uint64_t a0 = cm(a).assists, c0 = cm(a).closings_with_work;
        const uint64_t early0 = cm(a).done_k_hist[0];
#endif
        startCycle(a);
        TEST_ASSERT(waitBackground(a));
        runToHandoff(a);
#if ENABLE_GC_STATS
        TEST_ASSERT(cm(a).assists == a0);
        TEST_ASSERT(cm(a).closings_with_work == c0);
        if (cm(a).done_k_hist[0] != early0 + 1) {
            std::fprintf(stderr, "    DIAG done_k_hist: %llu %llu %llu %llu %llu (early0 %llu)\n",
                (unsigned long long)cm(a).done_k_hist[0], (unsigned long long)cm(a).done_k_hist[1],
                (unsigned long long)cm(a).done_k_hist[2], (unsigned long long)cm(a).done_k_hist[3],
                (unsigned long long)cm(a).done_k_hist[4], (unsigned long long)early0);
        }
        TEST_ASSERT(cm(a).done_k_hist[0] == early0 + 1);
#endif
        for (auto& r : roots) a.getRootSet().removeRoot(&r);
    });

/// Stops the episode just after t0. Checks that the cycle still marks as many units as in mode 0. With
/// `ENABLE_GC_STATS`, also checks that one episode was launched again.
Testing::TestCase testConcMarkStoppedEpisodeRelaunches(
    "threaded-gc-05c: a stopped episode is relaunched at the next step",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        EnvGuard env;
        const Decisions ref = graphScenario(0, 0, 40000, 1, 8);
        auto& a = initAllocator(concConfig(2, 2, 3, 8));
        std::vector<HPointer> roots;
        buildGraph(a, 40000, 4321, roots, 40);
        for (auto& r : roots) a.getRootSet().addRoot(&r);
#if ENABLE_GC_STATS
        const uint64_t r0 = cm(a).episodes_relaunched;
#endif
        og(a).test_bg_hold_.store(true);
        startCycle(a);
        OA::stopBackground(og(a));
        TEST_ASSERT(OA::bgEpisode(og(a)) == BE::None);
        og(a).test_bg_hold_.store(false);
        while (OA::cycleActive(og(a))) {
            for (int i = 0; i < 200; ++i) (void)alloc::allocInt(i);
            a.minorGC();
        }
        TEST_ASSERT(OA::prevCycleUnits(og(a)) == ref.cycle_units[0]);
#if ENABLE_GC_STATS
        TEST_ASSERT(cm(a).episodes_relaunched == r0 + 1);
#endif
        for (auto& r : roots) a.getRootSet().removeRoot(&r);
    });

/// Calls `majorGC` while an episode is held. Checks that no cycle is active and no episode is running afterwards, and
/// that a rooted node still resolves. With `ENABLE_GC_STATS`, also checks that one cycle was finished for that reason.
Testing::TestCase testConcMarkJoinOnExplicitMajor(
    "threaded-gc-05c: an explicit major joins a running background episode",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        EnvGuard env;
        auto& a = initAllocator(concConfig(2, 2, 2, 16));
        std::vector<HPointer> roots;
        buildGraph(a, 30000, 8, roots, 20);
        for (auto& r : roots) a.getRootSet().addRoot(&r);
        Root keep(a, roots[0]);
        holdNextCycle(a);
        startCycle(a);
        TEST_ASSERT(og(a).test_bg_hold_.load());
        TEST_ASSERT(OA::bgEpisode(og(a)) == BE::Running);
#if ENABLE_GC_STATS
        const uint64_t joins0 = im(a).finish_join;
#endif
        a.majorGC();
        TEST_ASSERT(!OA::cycleActive(og(a)));
        TEST_ASSERT(OA::bgEpisode(og(a)) != BE::Running);
        TEST_ASSERT(a.resolve(keep.h) != nullptr);
#if ENABLE_GC_STATS
        TEST_ASSERT(im(a).finish_join == joins0 + 1);
#endif
        for (auto& r : roots) a.getRootSet().removeRoot(&r);
    });

/// Runs a cycle with `incremental_mark_finish_fraction`, the share of the old generation's cap that forces an early
/// finish once committed, set so low that it is already passed at t0. Checks that the first minor after t0 ends the
/// cycle, and that the graph's roots still resolve. With `ENABLE_GC_STATS`, also checks that a finish was counted as
/// caused by pressure.
Testing::TestCase testConcMarkPressureFinish(
    "threaded-gc-05c: old-gen pressure finishes a concurrent cycle through the closing join",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        EnvGuard env;
        HeapConfig cfg = concConfig(2, 2, 2, 8);
        cfg.major_gc_global_pressure_fraction = 0.0005f;
        cfg.incremental_mark_finish_fraction = 0.0009;   // already exceeded at t0
        cfg.validate();
        auto& a = initAllocator(cfg);
        std::vector<HPointer> roots;
        buildGraph(a, 20000, 9, roots, 20);
        for (auto& r : roots) a.getRootSet().addRoot(&r);
        runToHandoff(a);
#if ENABLE_GC_STATS
        const uint64_t p0 = im(a).finish_pressure;
#endif
        og(a).test_bg_hold_.store(true);
        startCycle(a);
        a.minorGC();
        TEST_ASSERT(!OA::cycleActive(og(a)) || OA::cycleK(og(a)) == 0);
#if ENABLE_GC_STATS
        TEST_ASSERT(im(a).finish_pressure > p0);
#endif
        og(a).test_bg_hold_.store(false);
        for (auto& r : roots) TEST_ASSERT(a.resolve(r) != nullptr);
        for (auto& r : roots) a.getRootSet().removeRoot(&r);
    });

/// Calls `initAllocator` while an episode is held. Checks that the new heap has no cycle and no episode, and that it
/// can run a cycle to its handoff with a rooted Int unchanged. That the old heap's threads ended shows only in the
/// reset returning, because destroying a heap joins them.
Testing::TestCase testConcMarkResetMidEpisode(
    "threaded-gc-05c: an allocator reset stops a running episode",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        EnvGuard env;
        HeapConfig cfg = concConfig(2, 2, 2, 8);
        {
            auto& a = initAllocator(cfg);
            std::vector<HPointer> roots;
            buildGraph(a, 20000, 3, roots, 20);
            holdNextCycle(a);
            startCycle(a);
            TEST_ASSERT(og(a).test_bg_hold_.load());
            TEST_ASSERT(OA::bgEpisode(og(a)) == BE::Running);
        }
        auto& a = initAllocator(cfg);
        TEST_ASSERT(!OA::cycleActive(og(a)));
        TEST_ASSERT(OA::bgEpisode(og(a)) == BE::None);
        Root k(a, alloc::allocInt(3));
        startCycle(a);
        runToHandoff(a);
        TEST_ASSERT(intValue(a, k.h) == 3);
    });

/// Forks during an episode. Checks that the child and then the parent each finish the cycle with as many units as in
/// mode 0. Does nothing on Windows.
Testing::TestCase testConcMarkForkDuringEpisode(
    "threaded-gc-05c: fork during a running episode; both sides finish the cycle",
    []() {
        G1SyntheticHeapScope g1Synthetic;
#if !defined(_WIN32)
        EnvGuard env;
        const Decisions ref = graphScenario(0, 0, 40000, 1, 8);
        auto& a = initAllocator(concConfig(2, 2, 2, 8));
        std::vector<HPointer> roots;
        buildGraph(a, 40000, 4321, roots, 40);
        for (auto& r : roots) a.getRootSet().addRoot(&r);
        og(a).test_bg_hold_.store(true);
        startCycle(a);
        TEST_ASSERT(OA::bgEpisode(og(a)) == BE::Running);
        const uint64_t want = ref.cycle_units[0];
        const int st = runInChild([&a, want]() -> int {
            og(a).test_bg_hold_.store(false);
            while (OA::cycleActive(og(a))) {
                for (int i = 0; i < 200; ++i) (void)alloc::allocInt(i);
                a.minorGC();
            }
            return OA::prevCycleUnits(og(a)) == want ? 0 : 1;
        });
        TEST_ASSERT(WIFEXITED(st) && WEXITSTATUS(st) == 0);
        og(a).test_bg_hold_.store(false);
        while (OA::cycleActive(og(a))) {
            for (int i = 0; i < 200; ++i) (void)alloc::allocInt(i);
            a.minorGC();
        }
        TEST_ASSERT(OA::prevCycleUnits(og(a)) == want);
        for (auto& r : roots) a.getRootSet().removeRoot(&r);
#endif
    });

/// Checks that in mode 1 a cycle is active after t0 with no grey entry left, no background gang and no background
/// marker.
Testing::TestCase testConcMarkSyncModeMarksAtT0(
    "threaded-gc-05c: mode 1 (sync) marks everything at t0 without background threads",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        EnvGuard env;
        auto& a = initAllocator(concConfig(1, 2, 2, 8));
        std::vector<HPointer> roots;
        buildGraph(a, 30000, 11, roots, 20);
        for (auto& r : roots) a.getRootSet().addRoot(&r);
        startCycle(a);
        TEST_ASSERT(OA::cycleActive(og(a)));
        TEST_ASSERT(OA::markStackEmpty(og(a)));
        TEST_ASSERT(!OA::hasBgGang(og(a)));
        TEST_ASSERT(OA::concThreads(og(a)) == 0);
        runToHandoff(a);
        for (auto& r : roots) a.getRootSet().removeRoot(&r);
    });

/// Checks that after t0, with the members held, the two foreground slots hold no grey entries and each of the three
/// background slots holds some.
Testing::TestCase testConcMarkT0DistributesToBackground(
    "threaded-gc-05c: the t0 greys are distributed over the background deques",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        EnvGuard env;
        auto& a = initAllocator(concConfig(2, 2, 3, 8));
        std::vector<HPointer> roots;
        buildGraph(a, 20000, 12, roots, 60);
        for (auto& r : roots) a.getRootSet().addRoot(&r);
        holdNextCycle(a);
        startCycle(a);
        TEST_ASSERT(og(a).test_bg_hold_.load());   // the members are still held
        TEST_ASSERT(OA::markSlots(og(a)) == 5);
        TEST_ASSERT(OA::slotDequeSize(og(a), 0) == 0);
        TEST_ASSERT(OA::slotDequeSize(og(a), 1) == 0);
        for (unsigned i = 2; i < 5; ++i) TEST_ASSERT(OA::slotDequeSize(og(a), i) > 0);
        og(a).test_bg_hold_.store(false);
        runToHandoff(a);
        for (auto& r : roots) a.getRootSet().removeRoot(&r);
    });

/// Checks that with incremental marking off, mode 2 has no background markers, and that a forced major leaves no cycle
/// active, makes no gang and keeps a rooted Int.
Testing::TestCase testConcMarkIncrementalOffNoBackground(
    "threaded-gc-05c: incremental off never creates background markers",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        EnvGuard env;
        HeapConfig cfg = concConfig(2, 4, 2, 8);
        cfg.incremental_mark = false;
        cfg.validate();
        auto& a = initAllocator(cfg);
        TEST_ASSERT(OA::concThreads(og(a)) == 0);
        Root k(a, alloc::allocInt(5));
        tlh(a)->test_force_major_trigger_ = true;
        a.minorGC();
        TEST_ASSERT(!OA::cycleActive(og(a)));
        TEST_ASSERT(!OA::hasBgGang(og(a)));
        TEST_ASSERT(intValue(a, k.h) == 5);
    });

// ============================================================================
// Negative controls: each breaks one rule on purpose, in a forked child
// ============================================================================

/// Drops the unit count of the only background member when its episode is reaped.
///
/// In `ECO_HEAP_VALIDATE` builds the child must die by a signal: the handoff compares the units with the entries
/// scanned. In other builds the child must see fewer units than mode 0 marks. Child exit status 2 means that the member
/// never finished, so the control did not run. Does nothing on Windows.
Testing::TestCase testConcMarkNegativeSkipBgMerge(
    "threaded-gc-05c: negative control — skipping a background merge is caught",
    []() {
        G1SyntheticHeapScope g1Synthetic;
#if !defined(_WIN32)
        EnvGuard env;
        const Decisions ref = graphScenario(0, 0, 40000, 1, 8);
        const uint64_t want = ref.cycle_units[0];
        // With one background member, all the grey work of t0 is its own and is done before waitBackground returns,
        // so skipping its merge loses units. One of two members could have marked nothing. A cycle that the build
        // started is finished before the hook is set.
        const int st = runInChild([want]() -> int {
            auto& a = initAllocator(concConfig(2, 2, 1, 8));
            std::vector<HPointer> roots;
            buildGraph(a, 40000, 4321, roots, 40);
            for (auto& r : roots) a.getRootSet().addRoot(&r);
            runToHandoff(a);
            og(a).test_skip_bg_merge_ = true;
            startCycle(a);
            if (!waitBackground(a)) return 2;
            runToHandoff(a);                        // a validate build aborts in here
            return OA::prevCycleUnits(og(a)) < want ? 0 : 1;
        });
        if (WIFEXITED(st) && WEXITSTATUS(st) != 0) {
            std::fprintf(stderr, "    DIAG: child exit %d (%s)\n", WEXITSTATUS(st),
                         WEXITSTATUS(st) == 2 ? "the background member never finished"
                                              : "the skipped merge was not seen");
        }
#if ECO_HEAP_VALIDATE
        TEST_ASSERT(WIFSIGNALED(st));
#else
        TEST_ASSERT(WIFEXITED(st) && WEXITSTATUS(st) == 0);
#endif
#endif
    });

/// Makes markers keep their private entries when they leave a run, where they should move them to the queue that others
/// can take from. The child must die by a signal, in every build; which check fired is not looked at. Does nothing on
/// Windows.
Testing::TestCase testConcMarkNegativeLeavePrivate(
    "threaded-gc-05c: negative control — private work left after a run is caught (IM15)",
    []() {
        G1SyntheticHeapScope g1Synthetic;
#if !defined(_WIN32)
        EnvGuard env;
        // A budget of a few units makes the foreground markers of mode 0 stop with entries still private.
        const int st = runInChild([]() -> int {
            HeapConfig cfg = concConfig(0, 4, 0, 64);
            cfg.incremental_mark_min_slice_units = 1;
            auto& a = initAllocator(cfg);
            std::vector<HPointer> roots;
            buildGraph(a, 60000, 51, roots, 400);
            for (auto& r : roots) a.getRootSet().addRoot(&r);
            og(a).test_leave_private_on_exit_ = true;
            startCycle(a);
            for (int i = 0; i < 1000 && OA::cycleActive(og(a)); ++i) {
                (void)OA::runMarkers(og(a), 5);
            }
            return 0;
        });
        TEST_ASSERT(WIFSIGNALED(st));
#endif
    });

/// Makes the allocation cursors take blocks that held objects at t0, which background markers may be marking. The child
/// must die by a signal; which check fired is not looked at. Does nothing on Windows or without `ECO_HEAP_VALIDATE`.
Testing::TestCase testConcMarkNegativeCursorT0Block(
    "threaded-gc-05c: negative control — the cursor taking a t0 block is caught (IM13)",
    []() {
        G1SyntheticHeapScope g1Synthetic;
#if !defined(_WIN32) && ECO_HEAP_VALIDATE
        EnvGuard env;
        const int st = runInChild([]() -> int {
            auto& a = initAllocator(concConfig(2, 2, 2, 8));
            std::vector<HPointer> roots;
            buildGraph(a, 20000, 13, roots, 20);
            for (auto& r : roots) a.getRootSet().addRoot(&r);
            og(a).test_cursor_takes_t0_block_ = true;
            startCycle(a);
            // The hook acts in the cycle's first step, where it refills cursors itself. The Strings add promotions of
            // many small sizes.
            for (int k = 0; k < 8 && OA::cycleActive(og(a)); ++k) {
                std::vector<std::unique_ptr<Root>> keep;
                for (int i = 0; i < 2000; ++i) {
                    std::vector<u16> buf(1 + i % 48, 'c');
                    keep.push_back(std::make_unique<Root>(a, alloc::allocString(buf.data(), buf.size())));
                }
                a.minorGC();
                a.minorGC();
            }
            return 0;
        });
        if (!WIFSIGNALED(st)) std::fprintf(stderr, "    DIAG child status %d\n", st);
        TEST_ASSERT(WIFSIGNALED(st));
#endif
    });

/// Makes allocations set mark bits without an atomic operation while background markers run, which can lose a bit that
/// a marker sets in the same byte. Asserts nothing: it prints how many of 20 children died by a signal. Does nothing on
/// Windows or without `ECO_HEAP_VALIDATE`.
Testing::TestCase testConcMarkNegativePlainAllocateBlack(
    "threaded-gc-05c: negative control — plain allocate-black under a running episode (rate)",
    []() {
        G1SyntheticHeapScope g1Synthetic;
#if !defined(_WIN32) && ECO_HEAP_VALIDATE
        EnvGuard env;
        int fired = 0;
        const int attempts = 20;
        for (int attempt = 0; attempt < attempts; ++attempt) {
            const int st = runInChild([attempt]() -> int {
                auto& a = initAllocator(concConfig(2, 2, 4, 16));
                std::vector<HPointer> roots;
                buildGraph(a, 60000, 200 + attempt, roots, 400);
                for (auto& r : roots) a.getRootSet().addRoot(&r);
                og(a).test_plain_allocate_black_ = true;
                startCycle(a);
                std::vector<std::unique_ptr<Root>> keep;
                std::mt19937_64 rng(attempt);
                while (OA::cycleActive(og(a))) {
                    for (int i = 0; i < 400; ++i) {
                        const size_t len = 1 + rng() % 60;
                        std::vector<u16> buf(len, 'q');
                        keep.push_back(std::make_unique<Root>(a, alloc::allocString(buf.data(), len)));
                    }
                    a.minorGC();
                }
                return 0;
            });
            if (WIFSIGNALED(st)) ++fired;
        }
        // Not asserted: losing a bit needs an exact interleaving of two threads.
        std::printf("    (plain allocate-black control fired in %d of %d attempts)\n", fired, attempts);
#endif
    });

// The mutator may touch the private state of a marker slot only while no thread runs on that slot. An assist resets the
// foreground slots' counters while the background gang runs on the other slots, which is allowed. The hook used below
// widens that reset to the first background slot, which is not.
#if !defined(_WIN32) && ECO_HEAP_VALIDATE
namespace {
/// Does what `runInChild` does, but writes the child's stderr to the file `path`, which is emptied or created first, so
/// that the test can see which check fired. `path` must not be null.
int runInChildStderrTo(const std::function<int()>& fn, const char* path) {
    std::fflush(stdout);
    std::fflush(stderr);
    pid_t pid = fork();
    if (pid == 0) {
        int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd >= 0) dup2(fd, 2);
        int rc = 3;
        try {
            rc = fn();
        } catch (...) {
            rc = 4;
        }
        _exit(rc);
    }
    int st = 0;
    waitpid(pid, &st, 0);
    return st;
}

/// Returns the contents of the file `path`, or an empty string if it cannot be opened. `path` must not be null.
std::string slurp(const char* path) {
    std::ifstream f(path);
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

/// Runs a cycle in a new heap with the background members held until 15 of its 16 steps are done, so that steps assist
/// while the gang runs.
///
/// With `reset_bg_ctr`, an assist also resets the first background slot's counters, which is expected to abort the
/// process. Returns 0 when the cycle has been handed off. With `ENABLE_GC_STATS`, returns 2 if no step assisted.
int assistWhileBackgroundRuns(bool reset_bg_ctr) {
    HeapConfig cfg = concConfig(2, 2, 2, 16);
    cfg.conc_mark_assist_lag = 2;
    cfg.incremental_mark_min_slice_units = 16;
    auto& a = initAllocator(cfg);
    std::vector<HPointer> roots;
    buildGraph(a, 40000, 4321, roots, 40);
    for (auto& r : roots) a.getRootSet().addRoot(&r);
    runToHandoff(a);                              // the build may have started a cycle
#if ENABLE_GC_STATS
    const uint64_t assists0 = cm(a).assists;
#endif
    og(a).test_assist_resets_bg_ctr_ = reset_bg_ctr;
    og(a).test_bg_hold_.store(true);
    startCycle(a);
    while (OA::cycleActive(og(a))) {
        if (OA::cycleK(og(a)) == 15) og(a).test_bg_hold_.store(false);
        for (int i = 0; i < 200; ++i) (void)alloc::allocInt(i);
        a.minorGC();
    }
    for (auto& r : roots) a.getRootSet().removeRoot(&r);
#if ENABLE_GC_STATS
    if (cm(a).assists == assists0) return 2;
#endif
    return 0;
}
}  // namespace
#endif

/// Runs `assistWhileBackgroundRuns` in two children. Checks that without the hook the child exits with 0 and its stderr
/// does not mention the slot check, and that with the hook it dies by `SIGABRT` with that check's message. Does nothing
/// on Windows or without `ECO_HEAP_VALIDATE`.
Testing::TestCase testConcMarkNegativeAssistResetsBgCounter(
    "threaded-gc-05c: negative control — an assist resetting a background slot's counter is caught (IM14, CR-010)",
    []() {
        G1SyntheticHeapScope g1Synthetic;
#if !defined(_WIN32) && ECO_HEAP_VALIDATE
        EnvGuard env;
        char path[] = "/tmp/eco-cr010-XXXXXX";
        const int fd = mkstemp(path);
        TEST_ASSERT(fd >= 0);
        close(fd);
        const int ok = runInChildStderrTo([]() { return assistWhileBackgroundRuns(false); }, path);
        const std::string ok_err = slurp(path);
        const int st = runInChildStderrTo([]() { return assistWhileBackgroundRuns(true); }, path);
        const std::string err = slurp(path);
        unlink(path);
        if (!WIFEXITED(ok) || WEXITSTATUS(ok) != 0 || !WIFSIGNALED(st)) {
            std::fprintf(stderr, "    DIAG control status %d (%s); hooked status %d (%s)\n",
                         ok, ok_err.c_str(), st, err.c_str());
        }
        TEST_ASSERT(WIFEXITED(ok) && WEXITSTATUS(ok) == 0);
        TEST_ASSERT(ok_err.find("IM14") == std::string::npos);
        TEST_ASSERT(WIFSIGNALED(st) && WTERMSIG(st) == SIGABRT);
        TEST_ASSERT(err.find("IM14: slots [0, ") != std::string::npos);
        TEST_ASSERT(err.find("at an assist's counter reset while the background gang runs") !=
                    std::string::npos);
#endif
    });

// ============================================================================
// Benchmark
// ============================================================================

/// Measures how much marking the pauses do over a large live graph in modes 0 and 2. It returns at once unless
/// `ECO_CONC_SCALE_BENCH` is set, to any value, and it asserts nothing.
///
/// The graph is 256 lists of tuples of two boxed Ints. `ECO_CONC_SCALE_GB` (default 1) sets its size, in GiB of tuples
/// and Ints; the list cells come on top. Three cycles are forced in each mode, with a sleep of
/// `ECO_CONC_SCALE_SLEEP_MS` (default 20) milliseconds before each minor that steps the cycle, standing for a program
/// that computes. With `ENABLE_GC_STATS` it prints one line per mode: the mean time a cycle's marking took in pauses
/// after t0, the assists and the closings with work over the three cycles, the units of the last one, and the longest
/// t0 and handoff since the heap was made. In mode 0 the marking time reads 0 if there is only one foreground marker,
/// because serial marking is not timed.
Testing::TestCase testConcMarkScaleBench(
    "threaded-gc-05c: E7 scale bench (ECO_CONC_SCALE_BENCH=1)",
    []() {
        G1SyntheticHeapScope g1Synthetic;
        if (std::getenv("ECO_CONC_SCALE_BENCH") == nullptr) return;
        EnvGuard env;
        const double gb = std::getenv("ECO_CONC_SCALE_GB") ? std::atof(std::getenv("ECO_CONC_SCALE_GB")) : 1.0;
        const int sleep_ms = std::getenv("ECO_CONC_SCALE_SLEEP_MS") ? std::atoi(std::getenv("ECO_CONC_SCALE_SLEEP_MS")) : 20;
        for (uint32_t mode : {0u, 2u}) {
            HeapConfig cfg;
            cfg.max_heap_size = 24ULL << 30;
            cfg.gc_thread_mode = 0;
            cfg.incremental_mark = true;
            cfg.incremental_mark_slices = 32;
            cfg.gc_mark_threads = 0;        // auto (cap 16)
            cfg.conc_mark = mode;
            cfg.conc_mark_threads = 4;
            cfg.conc_mark_assist_lag = 8;
            cfg.major_gc_garbage_fraction = 0.0f;   // cycles are forced below
            cfg.major_gc_live_budget = 0.0;
            cfg.validate();
            auto& a = initAllocator(cfg);
            // 56 bytes per node: a Tuple2 of 24 and two Ints of 16.
            const size_t nodes = static_cast<size_t>(gb * static_cast<double>(1ull << 30) / 56.0);
            const size_t lists = 256;
            std::vector<std::unique_ptr<Root>> heads;
            for (size_t l = 0; l < lists; ++l) heads.push_back(std::make_unique<Root>(a, alloc::listNil()));
            for (size_t i = 0; i < nodes; ++i) {
                Root x(a, alloc::allocInt(static_cast<i64>(i)));
                Root y(a, alloc::allocInt(-static_cast<i64>(i)));
                Root t(a, alloc::tuple2(alloc::boxed(x.h), alloc::boxed(y.h), 0));
                Root& h = *heads[i % lists];
                h.h = alloc::cons(alloc::boxed(t.h), h.h, true);
            }
            runToHandoff(a);
#if ENABLE_GC_STATS
            OldGenSpace& o = og(a);
            const IncrMarkStats im0 = o.getStats().im;
            const ConcMarkStats cm0 = o.getStats().cm;
            const ParMarkStats pm0 = o.getStats().pm;
#endif
            const int cycles = 3;
            for (int c = 0; c < cycles; ++c) {
                tlh(a)->test_force_major_trigger_ = true;
                a.minorGC();
                while (OA::cycleActive(og(a))) {
                    for (int i = 0; i < 2000; ++i) (void)alloc::allocInt(i);
                    std::this_thread::sleep_for(std::chrono::milliseconds(sleep_ms));
                    a.minorGC();
                }
            }
#if ENABLE_GC_STATS
            const IncrMarkStats& im1 = o.getStats().im;
            const ConcMarkStats& cm1 = o.getStats().cm;
            const ParMarkStats& pm1 = o.getStats().pm;
            const double inpause_mark_ms = mode == 0
                ? (pm1.run_ns_total - pm0.run_ns_total) / 1e6 / cycles
                : ((cm1.assist_ns_total - cm0.assist_ns_total) +
                   (cm1.closing_ns_total - cm0.closing_ns_total)) / 1e6 / cycles;
            std::printf("    E7 %.1f GB (minor every %d ms) mode %u: in-pause mark per cycle %.3f ms; t0 max %.3f ms "
                        "(prepare max %.3f); handoff max %.3f ms; assists %llu closings %llu; units/cycle %llu\n",
                        gb, sleep_ms, mode, inpause_mark_ms, im1.t0_ns_max / 1e6, im1.t0_prep_ns_max / 1e6,
                        im1.handoff_ns_max / 1e6,
                        (unsigned long long)(cm1.assists - cm0.assists),
                        (unsigned long long)(cm1.closings_with_work - cm0.closings_with_work),
                        (unsigned long long)OA::prevCycleUnits(o));
#endif
        }
    });
