// A process that forks while its garbage collector's threads run gives the child their locks and half-done
// work but not the threads. This program forks a process that runs the real threaded allocator, at random or
// chosen moments, and looks for the harm that can do: a child that hangs or crashes, or a parent that aborts.
// Without it, a fault in the runtime's fork handlers would show only as a rare hang.
//
// Terms:
// - The mutator is the thread that owns the heap and allocates in it. It is synthetic: it builds pairs, strings
//   and Ints from C++. The host is a second thread, with no heap, that forks.
// - A pause is a collection on the mutator's thread; a minor is a collection of the young objects.
// - A gang is a set of collector threads. The background mark gang marks old objects between pauses, and the
//   tenure collector copies surviving young objects to the old generation between pauses. One launch of a gang
//   is an episode. The mark gang proper works only inside a pause. The helper pool runs page jobs.
// - A mark cycle spans several minors. Its last marking step is the closing, which finishes the mark in the pause.
// - The window of a fault is the interval in which a fork meets it.
//
// The runtime supports a fork by the heap's own mutator between pauses: that child may go on using its heap.
// The child of any other thread has no use of the heap. Two groups of arms break this rule on purpose and let the
// child adopt the dead mutator's heap, to exercise what a collection does with an interrupted tenure job.
//
//   gc-fork-harness <arm> [trials] [seed]
//
// An arm is one experiment. A trial is one run of it, in a process of its own forked from the single-threaded
// driver, with a deadline. A child that uses the allocator is ended by an alarm if it hangs, with an exit code
// that says where (`ChildCode`). `gangs` is the exception: the driver does not run it. It runs once, with arguments
// of its own and no deadline or alarm.
//
// What each arm does and checks:
//   mut        The mutator forks between pauses, sometimes during a mark cycle. The child runs more minors,
//              finishes the cycle, checks its heap with `Heap::verify` and calls `exit`. Every child must end
//              cleanly and the parent's heap must verify.
//   host       The host forks at random. The child takes the allocator's mutex, waits for the helper jobs and
//              calls `_exit`; it must not hang or die.
//   host-exit  As `host`, but the child calls `exit`, which runs the atexit handlers and `~Allocator`.
//   two-heap   Two mutators, each with a heap. One forks between its own pauses while the other runs. The child
//              probes as in `host`, runs its own heap on, verifies it and calls `exit`.
//   relaunch   The host forks at random while marking episodes run. Fork handlers of the harness count the forks
//              in which the gang was running when the fork's preparation ended, and those whose preparation seems
//              to have waited out an episode launched after its own stop request, which the plain build guesses
//              from the time spent waiting. Either count makes the arm fail.
//   closing    The host forks at random in a run arranged to leave marking to the closing. Only the parent's
//              abort on `closingFinish`'s assertion about the episode's state makes the arm fail.
//   closing-early  As `closing`, but the mutator asks for the fork just before the minor that does the closing.
//   tenure-storm, tenure-storm-l3  The host forks at random while the tenure collector is launched at every
//              minor (`trialStorm`).
//   det-*      Only in the trace build, `gc-fork-trace`: the threads are steered to make the fork meet a
//              chosen window, which it may find closed (`trialDet`, `trialDetCr013`).
//   gangs      Only in the trace build: records a trace of one mark cycle for a model checker (`gangsTrace`).
//
// The program is built with assertions and heap validation, and not under ThreadSanitizer, which does not support
// a fork in a process with threads.
//
// Exit status: 0 the fault was not reproduced, 1 it was, 2 bad usage, 3 another error, 4 the trials did not
// settle it, as when the window was not reached. Not every arm uses all of them, and some report a timeout or a
// failed trial as 1, as 4, or as 0; read the SUMMARY line.
//
// Output: one line per trial, holding the trial's RESULT line if it printed one, the end of the output of some of
// the trials that failed, and a SUMMARY line. `run_fork_arms.py` runs the arms that `fork_arms.txt` lists.
//
// `FORK_HARNESS_BT`, if set, prints the stack of a child whose alarm ends it and of a process that gets SIGABRT,
// SIGSEGV or SIGBUS, and prints each trial's output, or the end of it. `gangs` ignores the variable.
// `FORK_HARNESS_CENSUS`, if set, leaves the validation build's survivor census to its own settings; the harness
// turns it off otherwise, except in `det-cr032`, which turns it on.
//
// Among what is not tested: the contents of the big arrays and of the pairs `growStep` adds, the second heap of
// `two-heap`, the result of the child's check of its heap in `two-heap`, the heap after `closing`, `closing-early`
// and `det-cr003`, `det-cr004`, `det-cr005`, `det-cr015`, and a fork by the mutator inside a pause.
#include "Allocator.hpp"
#include "GCHelperPool.hpp"
#include "HeapHelpers.hpp"
#include "NurseryRegions.hpp"
#include "NurserySpace.hpp"
#include "OldGenSpace.hpp"
#include "P1Census.hpp"
#include "PageWork.hpp"
#include "TenureWork.hpp"
#include "ThreadLocalHeap.hpp"
#include "TlaTrace.hpp"

#include <execinfo.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

#if ECO_FORBID_PRIMITIVE_BOXES
/// Permits boxed Ints in this process, which the allocator otherwise aborts on. The harness boxes them on purpose.
/// Only the initializer's side effect matters.
static const bool g_unitTestPermitsBoxes = (eco_primitive_boxes_permitted = true);
#endif

using namespace Elm;
using OA = OldGenSpaceTestAccess;

#if ECO_TLA_TRACE_ENABLED
namespace Elm::gc { extern bool tla_m6; }   // Whether the runtime's fork and gang pause points fire.
#endif

namespace {

/// Returns the steady clock's reading in nanoseconds.
uint64_t nowNs() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

/// Prints `w` to stderr and ends the process with status 3, running no exit handlers.
[[noreturn]] void die(const char* w) {
    std::fprintf(stderr, "fork_harness FAIL: %s\n", w);
    std::fflush(stderr);
    _exit(3);
}

// ---------------------------------------------------------------------------
// Child-side probes. A forked child starts with one thread; SIGALRM ends it with a code
// that says where it hung.
// ---------------------------------------------------------------------------
/// What this process is doing, from 1 to 5, as `ChildCode` lists. `onAlarm` adds it to 10 to make the exit code.
volatile sig_atomic_t g_phase = 0;
/// Whether `onAlarm` and `onAbort` print the stack. Set from `FORK_HARNESS_BT`.
bool g_backtrace = false;
/// Handles SIGALRM: ends the process with status 10 + `g_phase`, printing its stack first if `g_backtrace` is set.
void onAlarm(int) {
    if (g_backtrace) {
        void* frames[64];
        const int n = backtrace(frames, 64);
        backtrace_symbols_fd(frames, n, 2);
    }
    _exit(10 + g_phase);
}
/// Handles a fatal signal: prints the stack if `g_backtrace` is set, then raises `sig` again with its default action.
void onAbort(int sig) {
    if (g_backtrace) {
        void* frames[64];
        const int n = backtrace(frames, 64);
        backtrace_symbols_fd(frames, n, 2);
    }
    signal(sig, SIG_DFL);
    raise(sig);
}

/// Records `phase` and has SIGALRM delivered after `secs` seconds, replacing any alarm set before. The caller must have
/// installed `onAlarm` for the alarm to give an exit code.
void armAlarm(int phase, unsigned secs) {
    g_phase = phase;
    alarm(secs);
}

/// How a forked child ended, as its exit status. 11 to 15 are 10 plus the phase in which it hung. Status 4, which is
/// not listed here, is a child whose own check of its heap failed.
enum ChildCode : int {
    kClean = 0,
    kHangTm = 11,       ///< Phase 1: waiting for the allocator's mutex, `thread_mutex_`.
    kHangDrain = 12,    ///< Phase 2: in `drainHelperWork`, as when a job is left that no thread will run.
    kHangHeap = 13,     ///< Phase 3: allocating or collecting in the heap it uses.
    kHangAtexit = 14,   ///< Phase 4: in `exit`, before `markAtexitDone` ran.
    kHangDtor = 15,     ///< Phase 5: in `exit`, after `markAtexitDone`: normally in a static destructor.
    kForeignTeardown = 16,   ///< Its `exit` began to destroy the parent's mutator's heap. Only `det-cr031` gives it.
};

/// Returns a name for the wait status `st`, a string literal. An exit status outside `ChildCode` is "fail".
const char* codeName(int st) {
    if (WIFSIGNALED(st)) return WTERMSIG(st) == SIGABRT ? "abort" : "signal";
    if (!WIFEXITED(st)) return "other";
    switch (WEXITSTATUS(st)) {
        case kClean: return "clean";
        case kHangTm: return "hang-tm";
        case kHangDrain: return "hang-drain";
        case kHangHeap: return "hang-heap";
        case kHangAtexit: return "hang-atexit";
        case kHangDtor: return "hang-dtor";
        case kForeignTeardown: return "foreign-teardown";
        default: return "fail";
    }
}

/// Marks the end of the atexit handlers, by setting phase 5. A trial must register it with `atexit` before it
/// initializes the heap: handlers run in reverse order, so it then runs after the collector's handlers, and it runs
/// before the destructor of the allocator, which was constructed before `main`.
void markAtexitDone() { g_phase = 5; }

/// Takes the allocator's mutex, as phase 1, and then waits for every helper job, as phase 2, with 2 seconds for each.
/// `getCombinedStats` serves as phase 1 because that mutex is the only thing it can wait for. The caller must have
/// installed `onAlarm`.
void probeAllocator(Allocator& a) {
    armAlarm(1, 2);
    (void)a.getCombinedStats();
    armAlarm(2, 2);
    a.drainHelperWork();
    alarm(0);
}

/// Waits for the child `pid` and returns its wait status, or -1 if it cannot be waited for. A child still running
/// after about `deadline_ms` milliseconds is killed and reaped, and the result is -2.
int waitChild(pid_t pid, int deadline_ms) {
    int st = 0;
    for (int waited = 0;; waited += 2) {
        const pid_t r = waitpid(pid, &st, WNOHANG);
        if (r == pid) return st;
        if (r < 0) return -1;
        if (waited >= deadline_ms) {
            kill(pid, SIGKILL);
            waitpid(pid, &st, 0);
            return -2;
        }
        usleep(2000);
    }
}

// ---------------------------------------------------------------------------
// The heap: a graph of pairs, some of them rooted with the value each should hold.
// ---------------------------------------------------------------------------
/// A registered root: the collector updates `h` when its object moves, from construction to destruction.
///
/// It is registered by address, so it must not be copied or moved, which nothing prevents. `a` must outlive it, and it
/// must be made and destroyed on a thread that uses the same heap.
struct Root {
    Allocator& a;
    HPointer h;
    /// Registers a root that holds `v`.
    Root(Allocator& al, HPointer v) : a(al), h(v) { a.getRootSet().addRoot(&h); }
    ~Root() { a.getRootSet().removeRoot(&h); }
};

/// The settings an arm chooses for its heap.
struct Opts {
    unsigned slices = 4;           ///< Marking steps in a cycle, one per minor. The last is the closing.
    unsigned mark_threads = 2;     ///< Threads of the closing: 2 uses `GCMarkGang`, 1 the mutator alone.
    unsigned minor_threads = 1;    ///< Threads of a minor. More than 1 also gives a larger nursery. No arm sets it.
    int old_pairs = 20000;         ///< Pairs built at the start; one in 16 is rooted.
    int big_arrays = 0;            ///< Rooted arrays of 20000 pointers, each one slow item for a marker.
    int alloc_per_step = 300;
    bool pool = true;              ///< Whether page work runs on the helper pool; if not, there is none.
    /// Whether the nursery is the region nursery, whose survivors a background tenure job copies to the old generation.
    /// Otherwise it is the semi-space nursery.
    bool regions = true;
    unsigned tenure_b = 1;         ///< Tenure collector threads. 1 is the exact engine, more the concurrent one.
    bool conc = true;              ///< Whether there are mark cycles; if not, a major collection is one pause.
    size_t blocks = 0;             ///< Nursery blocks at the start; 0 leaves `makeConfig`'s choice.
};

/// Returns the validated heap configuration for `o`. It is made small and eager, so that a short run collects often and
/// gives the background threads work.
HeapConfig makeConfig(const Opts& o) {
    HeapConfig cfg;
    cfg.alloc_buffer_size = 32 * 1024;
    cfg.nursery_block_count = o.minor_threads > 1 ? 64 : 8;
    cfg.nursery_max_block_count = o.minor_threads > 1 ? 64 : 8;
    cfg.gc_minor_threads = o.minor_threads;
    cfg.minor_lab_bytes = 4096;
    cfg.minor_parallel_min_bytes = 0;
    cfg.initial_old_gen_size = 256 * 1024;
    cfg.max_heap_size = 512ULL << 20;
    cfg.large_object_threshold = 8 * 1024;
    // Freed pages are given back at once and pages are committed ahead, so that pause ends often post jobs.
    cfg.gc_thread_mode = o.pool ? 2 : 0;
    cfg.gc_helper_threads = 1;
    cfg.decommit_on_oldgen_release = true;
    cfg.decommit_delay_syncs = 0;
    cfg.commit_ahead_bytes = size_t{2} << 20;
    cfg.incremental_mark = true;
    cfg.incremental_mark_slices = o.slices;
    cfg.incremental_mark_min_slice_units = 64;
    cfg.gc_mark_threads = o.mark_threads;
    cfg.conc_mark = 2;
    cfg.conc_mark_threads = 1;
    cfg.conc_mark_priority = 0;
    cfg.conc_mark_assist_lag = 4096;   // no assists: in a mark cycle, only the closing marks with the mark gang
    cfg.nursery_regions = o.regions ? 1 : 0;
    if (o.regions) {
        cfg.tenure_mode = 2;
        cfg.promotion_age = 1;
        cfg.tenure_help = 1;
        cfg.tenure_help_threads = 0;
        cfg.tenure_collector_threads = o.tenure_b;
    }
    if (!o.conc) {
        cfg.conc_mark = 0;
        cfg.incremental_mark = false;
        cfg.gc_mark_threads = 1;
    }
    if (o.blocks != 0) cfg.nursery_block_count = o.blocks;
    cfg.validate();
    return cfg;
}

/// The synthetic mutator's working set: the calling thread's heap and a list of rooted values, with what each should
/// hold.
///
/// `keep[k]` is a root and `want[k]` says what it refers to:
/// - 0 or more: a pair whose first field is that Int;
/// - -1000000 - `s`: a pair whose second field is the Int `s`;
/// - -2: a big array; -3: a pair made by `growStep`. The contents of these two are not checked.
///
/// It must be used and destroyed on the thread that made it, or by a forked child that uses the same heap. It keeps a
/// reference to the allocator.
struct Heap {
    Allocator& a;
    ThreadLocalHeap* h;   ///< The heap of the thread that made this; not owned, not null.
    std::mt19937_64 rng;
    std::vector<std::unique_ptr<Root>> keep;
    std::vector<int64_t> want;
    int step = 0;         ///< The number of `churn` calls so far.

    /// Builds `o.old_pairs` pairs, rooting one in 16, and `o.big_arrays` big arrays. The calling thread must have a
    /// heap. `seed` fixes the choices `churn` makes.
    Heap(Allocator& al, uint64_t seed, const Opts& o) : a(al), h(AllocatorTestAccess::getThreadHeap(al)), rng(seed) {
        for (int i = 0; i < o.old_pairs; ++i) {
            Root x(a, alloc::allocInt(i));
            Root y(a, alloc::allocInt(-i));
            HPointer t = alloc::tuple2(alloc::boxed(x.h), alloc::boxed(y.h), 0);
            if (i % 16 == 0) { keep.push_back(std::make_unique<Root>(a, t)); want.push_back(i); }
        }
        for (int b = 0; b < o.big_arrays; ++b) {
            // `ap` stays valid because nothing allocates between the array and its pushes.
            Root filler(a, alloc::allocInt(b));
            Root arr(a, alloc::allocArray(20000));
            void* ap = a.resolve(arr.h);
            for (int k = 0; k < 20000; ++k) alloc::arrayPush(ap, alloc::boxed(filler.h), true);
            keep.push_back(std::make_unique<Root>(a, arr.h));
            want.push_back(-2);
        }
    }
    /// Returns the heap's old generation, valid while the heap lives.
    OldGenSpace& og() { return h->getOldGen(); }
    /// Returns whether a mark cycle is running.
    bool cycleActive() { return OA::cycleActive(og()); }
    /// Allocates `n` pairs of a short string and an Int, and puts about one in 64 of them in place of a random rooted
    /// pair. Every `cycle_every` calls, unless that is 0 or a cycle is running, it also asks for a mark cycle, which
    /// the next minor starts. The caller runs the minor, though the allocation may cause others.
    void churn(int n, int cycle_every) {
        for (int i = 0; i < n; ++i) {
            const size_t len = 1 + rng() % 40;
            std::vector<u16> buf(len, static_cast<u16>('a' + i % 26));
            Root s(a, alloc::allocString(buf.data(), len));
            Root v(a, alloc::allocInt(step));
            HPointer t = alloc::tuple2(alloc::boxed(s.h), alloc::boxed(v.h), 0);
            if (rng() % 64 == 0) {
                const size_t k = rng() % keep.size();
                if (want[k] != -2) {
                    keep[k]->h = t;
                    want[k] = -1000000 - step;
                }
            }
        }
        if (cycle_every > 0 && step % cycle_every == 0 && !cycleActive()) h->test_force_major_trigger_ = true;
        ++step;
    }
    /// Returns whether every rooted value resolves and every checked pair holds the Int `want` gives. Big arrays and
    /// `growStep`'s pairs need only resolve.
    bool verify() {
        for (size_t k = 0; k < keep.size(); ++k) {
            void* o = a.resolve(keep[k]->h);
            if (o == nullptr) return false;
            if (want[k] >= 0) {
                void* x = a.resolve(static_cast<Tuple2*>(o)->a.p);
                if (x == nullptr || getHeader(x)->tag != Tag_Int ||
                    static_cast<ElmInt*>(x)->value != want[k]) return false;
            } else if (want[k] <= -1000000) {
                void* x = a.resolve(static_cast<Tuple2*>(o)->b.p);
                if (x == nullptr || getHeader(x)->tag != Tag_Int ||
                    static_cast<ElmInt*>(x)->value != -(want[k] + 1000000)) return false;
            }
        }
        return true;
    }
    /// Runs minors until no mark cycle is running.
    void finishCycle() {
        while (cycleActive()) { churn(50, 0); a.minorGC(); }
    }
};

/// Initializes the process's allocator with `o`'s settings, gives the calling thread a heap, and returns the allocator,
/// which lives until the process ends.
Allocator& initHeap(const Opts& o) {
    HeapConfig cfg = makeConfig(o);
    auto& a = Allocator::instance();
    a.initialize(cfg);
    AllocatorTestAccess::reset(a, &cfg);
    a.initThread();
    return a;
}

// ---------------------------------------------------------------------------
// The harness's own fork handlers, for the arms that classify forks. Prepare handlers run
// in the reverse of the order they are registered in. `prepLast` is registered before the
// heap is initialized, so it runs after the runtime's; `prepFirst` is registered once the
// gang exists, so it runs before them.
// ---------------------------------------------------------------------------
/// The gang whose launches the handlers watch, or null, when they do nothing. Owned by the heap.
gc::GCBackgroundGang* g_gang = nullptr;
/// Readings of the current fork, taken by `prepFirst` (0) and `prepLast` (1): the gang's launches (`l`), the time
/// (`t`), and the total time spent waiting in the gang's joins (`w`), the last two in nanoseconds.
std::atomic<uint64_t> g_l0{0}, g_l1{0}, g_t0{0}, g_t1{0}, g_w0{0}, g_w1{0};
/// Whether the gang was running when the current fork's preparation ended.
std::atomic<bool> g_r1{false};
/// The gang's launches when the current fork last asked a gang to stop, or all ones if it has not. Set only in the
/// trace build's `relaunch` arm.
std::atomic<uint64_t> g_lstop{~0ull};
/// Takes the first readings of a fork.
void prepFirst() {
    if (g_gang == nullptr) return;
    g_lstop.store(~0ull);
    g_t0.store(nowNs());
    g_l0.store(g_gang->stats().launches.load());
    g_w0.store(g_gang->stats().join_wait_ns_total.load());
}
/// Takes the last readings of a fork, after the runtime's handlers have stopped the gangs and taken their locks.
void prepLast() {
    if (g_gang == nullptr) return;
    g_l1.store(g_gang->stats().launches.load());
    g_w1.store(g_gang->stats().join_wait_ns_total.load());
    g_r1.store(g_gang->running());
    g_t1.store(nowNs());
}

#if ECO_TLA_TRACE_ENABLED
/// Whether this thread is the host, or the main thread of a child it forked.
thread_local bool tl_host = false;
#endif

// ---------------------------------------------------------------------------
// The forking thread, which is not the heap's mutator.
// ---------------------------------------------------------------------------
/// A thread that forks again and again, waits for each child, and counts how the children ended.
///
/// Set `child` and the other settings before `run`, and read the counts after `finish`, which must be called before a
/// `Host` that was run is destroyed. The thread refers to the `Host`, which must stay where it is.
struct Host {
    std::atomic<bool> stop{false};
    std::atomic<bool> go{false};        ///< With `on_signal`: set it to have the host fork once; the host clears it.
    std::thread th;
    int forks = 0;
    /// Children by exit status, with 30 for one ended by a signal or lost, and 31 for one killed at the deadline.
    std::vector<int> counts = std::vector<int>(32, 0);
    std::vector<int> signals = std::vector<int>(64, 0);   ///< Children by the signal that ended them.
    /// With `classify`, the forks during whose preparation: the gang was running at the end (`window`); it was not,
    /// but the preparation seems to have waited out a later episode (`stall`); a launch was made (`launched`).
    /// `det-cr004` sets `window` itself.
    int window = 0, stall = 0, launched = 0;
    uint64_t max_prep_ns = 0;           ///< The longest preparation, with `classify`.
    std::function<void()> child;        ///< What the child does. If it returns, the child ends with `kClean`.
    unsigned min_us = 200, max_us = 3000;   ///< The range of the random delay before each fork.
    bool classify = false;              ///< Whether to classify forks. `prepFirst` and `prepLast` must be registered.
    bool on_signal = false;             ///< Whether to fork when `go` is set, not after a random delay.
    std::atomic<bool> det_forked{false};   ///< Set for good once a fork has returned in the parent. Trace build only.

    /// Starts the thread, which forks until `finish`. `seed` fixes the delays. A child still running after 5 seconds is
    /// killed.
    void run(uint64_t seed) {
        th = std::thread([this, seed] {
#if ECO_TLA_TRACE_ENABLED
            tl_host = true;
            Elm::tlatrace::nameThread("host", -1);
#endif
            std::mt19937_64 rng(seed);
            while (!stop.load()) {
                if (on_signal) {
                    while (!go.load() && !stop.load()) std::this_thread::yield();
                    if (stop.load()) break;
                    go.store(false);
                } else {
                    usleep(static_cast<useconds_t>(min_us + rng() % (max_us - min_us + 1)));
                }
                std::fflush(stdout);
                std::fflush(stderr);
                const pid_t pid = fork();
                if (pid < 0) die("fork");
                if (pid == 0) {
                    child();
                    _exit(kClean);
                }
                ++forks;
                if (classify) {
                    // A stopped member returns after the item it is on, so a wait of more
                    // than 5 ms is taken to mean that prepare waited out an episode it did
                    // not stop. That is a guess about timing. With `g_lstop` the test is
                    // instead a launch counted after the stop was requested.
                    const uint64_t prep = g_t1.load() - g_t0.load();
                    const bool launch = g_l1.load() > g_l0.load();
                    if (prep > max_prep_ns) max_prep_ns = prep;
                    if (launch) ++launched;
                    if (g_r1.load()) ++window;
                    else if (g_lstop.load() != ~0ull ? g_l1.load() > g_lstop.load()
                                                     : launch && g_w1.load() - g_w0.load() > 5'000'000) ++stall;
                }
#if ECO_TLA_TRACE_ENABLED
                det_forked.store(true);
#endif
                const int st = waitChild(pid, 5000);
                if (st == -2) ++counts[31];
                else if (st >= 0 && WIFEXITED(st)) ++counts[WEXITSTATUS(st) & 31];
                else {
                    ++counts[30];
                    if (st >= 0 && WIFSIGNALED(st)) ++signals[WTERMSIG(st) & 63];
                }
            }
        });
    }
    /// Lets the host finish the fork it is on, if any, and joins the thread.
    void finish() { stop.store(true); th.join(); }
};

/// Prints the RESULT line of `ho`'s counts under the name `arm`, then a line for each signal that ended a child. The
/// driver reads the RESULT line, so its field names are fixed.
void printCounts(const char* arm, const Host& ho) {
    std::printf("RESULT arm=%s forks=%d clean=%d hang_tm=%d hang_drain=%d hang_heap=%d hang_atexit=%d "
                "hang_dtor=%d foreign_teardown=%d killed=%d abort_or_signal=%d other=%d\n",
                arm, ho.forks, ho.counts[kClean], ho.counts[kHangTm], ho.counts[kHangDrain],
                ho.counts[kHangHeap], ho.counts[kHangAtexit], ho.counts[kHangDtor], ho.counts[kForeignTeardown],
                ho.counts[31], ho.counts[30],
                ho.forks - ho.counts[kClean] - ho.counts[kHangTm] - ho.counts[kHangDrain] - ho.counts[kHangHeap] -
                    ho.counts[kHangAtexit] - ho.counts[kHangDtor] - ho.counts[kForeignTeardown] - ho.counts[31] -
                    ho.counts[30]);
    for (int s = 0; s < 64; ++s)
        if (ho.signals[s] != 0) std::printf("  children killed by signal %d (%s): %d\n", s, strsignal(s), ho.signals[s]);
}

// ---------------------------------------------------------------------------
// Trials. Each runs in its own process and returns its exit status. A trial's `seed` fixes
// the random choices of its threads, not their timing.
// ---------------------------------------------------------------------------
/// Runs the `mut` arm: about one step in 25, the mutator forks between pauses, and waits for the child. Returns 0 if
/// every child ended cleanly and the parent's heap verifies, and 1 otherwise.
///
/// The child runs 30 more minors, finishes the mark cycle, verifies its heap, and calls `exit`, which tears the heap
/// down.
int trialMut(uint64_t seed) {
    std::atexit(&markAtexitDone);
    Opts o;
    Allocator& a = initHeap(o);
    Heap hp(a, seed, o);
    std::mt19937_64 rng(seed * 7 + 1);
    int forks = 0, ok = 0;
    std::vector<int> bad(32, 0);
    for (int s = 0; s < 400; ++s) {
        hp.churn(o.alloc_per_step, 20);
        if (rng() % 25 == 0) {
            std::fflush(stdout);
            std::fflush(stderr);
            const pid_t pid = fork();
            if (pid < 0) die("fork");
            if (pid == 0) {
                signal(SIGALRM, onAlarm);
                armAlarm(3, 30);
                for (int k = 0; k < 30; ++k) { hp.churn(o.alloc_per_step, 10); a.minorGC(); }
                hp.finishCycle();
                if (!hp.verify()) _exit(4);
                armAlarm(4, 10);
                std::exit(kClean);
            }
            ++forks;
            const int st = waitChild(pid, 60000);
            if (st >= 0 && WIFEXITED(st) && WEXITSTATUS(st) == kClean) ++ok;
            else ++bad[st < 0 ? 31 : (WIFEXITED(st) ? WEXITSTATUS(st) & 31 : 30)];
        }
        a.minorGC();
    }
    hp.finishCycle();
    const bool parent_ok = hp.verify();
    std::printf("RESULT arm=mut forks=%d ok=%d bad=%d parent=%s\n", forks, ok, forks - ok,
                parent_ok ? "ok" : "BAD");
    for (int c = 0; c < 32; ++c)
        if (bad[c] != 0) std::printf("  child code %d: %d\n", c, bad[c]);
    return (ok == forks && parent_ok) ? 0 : 1;
}

/// Runs `host`, or `host-exit` if `full_exit`: the host forks at random while the mutator allocates and collects.
/// Prints how the children ended, which the driver judges, except that it ignores those counted as `other`. Returns 0
/// if the parent's heap verifies, and 1 otherwise.
int trialHost(uint64_t seed, bool full_exit) {
    std::atexit(&markAtexitDone);
    Opts o;
    Allocator& a = initHeap(o);
    Heap hp(a, seed, o);
    Host ho;
    ho.child = [&a, full_exit] {
        signal(SIGALRM, onAlarm);
        if (full_exit) {
            armAlarm(4, 3);
            std::exit(kClean);
        }
        probeAllocator(a);
    };
    ho.run(seed * 13 + 5);
    for (int s = 0; s < 300; ++s) { hp.churn(o.alloc_per_step, 15); a.minorGC(); }
    ho.finish();
    hp.finishCycle();
    printCounts(full_exit ? "host-exit" : "host", ho);
    return hp.verify() ? 0 : 1;
}

/// Runs `two-heap`: this thread is mutator A, a second thread is mutator B, and A forks between its own pauses while B
/// runs. The child probes the allocator, runs A's heap for ten minors, finishes its mark cycle, verifies it and calls
/// `exit`.
///
/// Prints how the children ended, which the driver judges, except that a child whose heap fails to verify is counted
/// only in `forks`, so the arm does not fail for it. Returns 0 if A's heap verifies in the parent, and 1 otherwise. B's
/// heap is never verified.
int trialTwoHeap(uint64_t seed) {
    std::atexit(&markAtexitDone);
    Opts o;
    o.old_pairs = 8000;
    Allocator& a = initHeap(o);
    a.allowMultipleMutators(true);        // The allocator allows one mutator unless told otherwise.
    std::atomic<bool> stop_b{false};
    std::atomic<bool> b_ready{false};
    std::thread b([&] {
        a.initThread();
        {
            Heap hb(a, seed + 99, o);
            b_ready.store(true);
            while (!stop_b.load()) { hb.churn(o.alloc_per_step, 12); a.minorGC(); }
            hb.finishCycle();
        }
        a.cleanupThread();
    });
    while (!b_ready.load()) std::this_thread::yield();
    Heap ha(a, seed, o);
    std::mt19937_64 rng(seed * 3 + 11);
    int forks = 0;
    std::vector<int> counts(32, 0);
    for (int s = 0; s < 250; ++s) {
        ha.churn(o.alloc_per_step, 15);
        if (rng() % 10 == 0) {
            std::fflush(stdout);
            std::fflush(stderr);
            const pid_t pid = fork();
            if (pid < 0) die("fork");
            if (pid == 0) {
                signal(SIGALRM, onAlarm);
                probeAllocator(a);
                armAlarm(3, 5);
                for (int k = 0; k < 10; ++k) { ha.churn(o.alloc_per_step, 0); a.minorGC(); }
                ha.finishCycle();
                if (!ha.verify()) _exit(4);
                armAlarm(4, 5);
                std::exit(kClean);
            }
            ++forks;
            const int st = waitChild(pid, 20000);
            ++counts[st == -2 ? 31 : (st >= 0 && WIFEXITED(st) ? WEXITSTATUS(st) & 31 : 30)];
        }
        a.minorGC();
    }
    stop_b.store(true);
    b.join();
    ha.finishCycle();
    std::printf("RESULT arm=two-heap forks=%d clean=%d hang_tm=%d hang_drain=%d hang_heap=%d "
                "hang_atexit=%d hang_dtor=%d killed=%d abort_or_signal=%d\n",
                forks, counts[kClean], counts[kHangTm], counts[kHangDrain], counts[kHangHeap],
                counts[kHangAtexit], counts[kHangDtor], counts[31], counts[30]);
    return ha.verify() ? 0 : 1;
}

/// Runs `relaunch`: the host forks at random while marking episodes run, slowed by big arrays, and each fork is
/// classified as `Host::window` and `Host::stall` describe. The children end at once.
///
/// Prints the counts, which the driver judges. The runtime refuses a launch once a fork has begun to stop the gangs, so
/// `window` is expected to be 0. Returns 0 if the parent's heap verifies, and 1 otherwise.
int trialRelaunch(uint64_t seed) {
    pthread_atfork(&prepLast, nullptr, nullptr);
    Opts o;
    o.big_arrays = 6;
    Allocator& a = initHeap(o);
    Heap hp(a, seed, o);
    // The first launch creates the gang, which `prepFirst` needs.
    while (!OA::hasBgGang(hp.og())) { hp.churn(o.alloc_per_step, 1); a.minorGC(); }
    g_gang = OA::bgGang(hp.og());
    pthread_atfork(&prepFirst, nullptr, nullptr);
#if ECO_TLA_TRACE_ENABLED
    // Record the launch count when the fork's stop request is made, so that `stall` need not be guessed from a wait.
    Elm::tlatrace::setProbe([](const char* where) {
        if (tl_host && std::strcmp(where, "m6.stopset") == 0) g_lstop.store(g_gang->stats().launches.load());
    });
    Elm::tlatrace::begin("{\"harness\":\"gc-fork-trace\",\"kind\":\"relaunch\"}", "m6.nothing.");
    gc::tla_m6 = true;
#endif
    Host ho;
    ho.classify = true;
    ho.min_us = 100;
    ho.max_us = 1500;
    ho.child = [] {};
    ho.run(seed * 17 + 3);
    for (int s = 0; s < 400; ++s) { hp.churn(60, 6); a.minorGC(); }
    ho.finish();
    hp.finishCycle();
    std::printf("RESULT arm=relaunch forks=%d launch_in_prepare=%d cr004_window=%d cr023_stall=%d "
                "max_prepare_ms=%.1f\n", ho.forks, ho.launched, ho.window, ho.stall,
                ho.max_prep_ns / 1e6);
    return hp.verify() ? 0 : 1;
}

/// Runs `tenure-storm`, or `tenure-storm-l3` if `l3`: the host forks at random while every minor hands a ring of new
/// pairs to the tenure collector, looking for a child left with a job that no thread will finish.
///
/// The child tests something only if the tenure collector was running when the fork's preparation ended (`g_r1`);
/// otherwise it ends cleanly at once. The runtime refuses launches during that preparation, so while it does, no
/// child gets further and the arm tests only the parent. A child that does get further:
/// - in `tenure-storm`, adopts the dead mutator's heap, runs two minors and verifies the values. This is outside
///   what a fork supports, and a fork in the middle of a pause can make it fail for other reasons, so the driver
///   counts only certain aborts of the collector's own checks.
/// - in `tenure-storm-l3`, with two collector threads, calls `exit`, which could hang on an object that a missing
///   thread had claimed.
///
/// Returns 0 if the parent's rooted values and ring verify, and 1 otherwise. Ends the trial with status 3 if the
/// gangs do not appear.
int trialStorm(uint64_t seed, bool l3) {
    std::atexit(&markAtexitDone);
    pthread_atfork(&prepLast, nullptr, nullptr);
    setenv("ECO_GC_HELPER_JITTER_US", "200", 1);
    Opts o;
    o.regions = true;
    o.conc = true;
    o.big_arrays = 6;
    o.blocks = 2;
    o.pool = false;                                // only the gangs are under test
    o.tenure_b = l3 ? 2 : 1;
    Allocator& a = initHeap(o);
    Heap hp(a, seed, o);
    RegionState* R = NurserySpaceTestAccess::region(hp.h->getNursery());
    if (R == nullptr) die("tenure-storm: no region nursery");
    // The collector is waited for first, so that it is normally made before the background mark gang. A fork stops the
    // gangs in the order they were made. If the runtime did not refuse launches meanwhile, the collector could then be
    // relaunched while the fork waits for the mark gang to stop.
    for (int k = 0; k < 400 && !R->collector; ++k) { hp.churn(50, 0); a.minorGC(); }
    if (!R->collector) die("tenure-storm: no tenure collector");
    g_gang = R->collector.get();
    for (int k = 0; k < 400 && !OA::hasBgGang(hp.og()); ++k) {
        hp.h->test_force_major_trigger_ = true;
        hp.churn(50, 0);
        a.minorGC();
    }
    if (!OA::hasBgGang(hp.og())) die("tenure-storm: no background mark gang");
    hp.finishCycle();
    pthread_atfork(&prepFirst, nullptr, nullptr);
    // The number of rooted pairs replaced before each minor, so that each one has survivors.
    constexpr int kRing = 2000;
    std::vector<std::unique_ptr<Root>> ring;
    std::vector<int64_t> ring_want(kRing, 0);
    for (int i = 0; i < kRing; ++i) ring.push_back(std::make_unique<Root>(a, alloc::allocInt(0)));
    ThreadLocalHeap* heap = hp.h;
    // Returns whether every pair of the ring holds the Int it was given.
    auto ringOk = [&a, &ring, &ring_want] {
        for (int i = 0; i < kRing; ++i) {
            void* t = a.resolve(ring[i]->h);
            if (t == nullptr || getHeader(t)->tag != Tag_Tuple2) return false;
            void* x = a.resolve(static_cast<Tuple2*>(t)->a.p);
            if (x == nullptr || getHeader(x)->tag != Tag_Int || static_cast<ElmInt*>(x)->value != ring_want[i])
                return false;
        }
        return true;
    };
    Host ho;
    ho.classify = true;
    ho.min_us = 50;
    ho.max_us = 500;
    ho.child = [&a, &hp, heap, l3, &ringOk] {
        if (!g_r1.load()) _exit(kClean);
        signal(SIGALRM, onAlarm);
        if (l3) {
            armAlarm(4, 3);
            std::exit(kClean);
        }
        AllocatorTestAccess::adoptThreadHeap(a, heap);
        armAlarm(3, 3);
        a.minorGC();
        a.minorGC();
        alarm(0);
        _exit(hp.verify() && ringOk() ? kClean : 4);
    };
    ho.run(seed * 37 + 11);
    for (int s = 0; s < 400; ++s) {
        for (int i = 0; i < kRing; ++i) {
            const int64_t v = static_cast<int64_t>(s) * kRing + i;
            Root x(a, alloc::allocInt(v));
            Root y(a, alloc::allocInt(-v));
            ring[i]->h = alloc::tuple2(alloc::boxed(x.h), alloc::boxed(y.h), 0);
            ring_want[i] = v;
        }
        a.minorGC();
    }
    ho.finish();
    hp.finishCycle();
    const bool ok = hp.verify() && ringOk();
    std::printf("RESULT arm=%s forks=%d window=%d launch_in_prepare=%d clean=%d fail=%d hang_heap=%d "
                "hang_atexit=%d hang_dtor=%d killed=%d abort_or_signal=%d parent=%s\n",
                l3 ? "tenure-storm-l3" : "tenure-storm", ho.forks, ho.window, ho.launched, ho.counts[kClean],
                ho.counts[4], ho.counts[kHangHeap], ho.counts[kHangAtexit], ho.counts[kHangDtor], ho.counts[31],
                ho.counts[30], ok ? "ok" : "BAD");
    return ok ? 0 : 1;
}

/// Runs `closing`, or `closing-early` if `early`, for up to 12 mark cycles, with children that end at once. Always
/// returns 0: the fault is an abort of this process in `closingFinish`, when the fork stops the episode that the
/// closing is finishing. The heap is not verified.
///
/// In `closing` the background members are asked to wait for the closing, to leave it marking to do, and the host forks
/// at random. In the first cycle the request comes after the minor that starts the cycle, so members that have already
/// begun to mark ignore it. Later cycles normally start with the request already made. In `closing-early` the mutator
/// asks for the fork just before the minor that does the closing, while the members may be inside a big array.
int trialClosing(uint64_t seed, bool early) {
    Opts o;
    o.old_pairs = early ? 20000 : 60000;
    o.big_arrays = early ? 6 : 0;
    o.slices = 4;
    Allocator& a = initHeap(o);
    Heap hp(a, seed, o);
    Host ho;
    ho.child = [] {};
    ho.on_signal = early;
    ho.min_us = 500;
    ho.max_us = 4000;
    ho.run(seed * 19 + 7);
    int cycles = 0;
    for (int s = 0; s < 400 && cycles < 12; ++s) {
        const bool was = hp.cycleActive();
        hp.churn(o.alloc_per_step, 1);
        if (!early && hp.cycleActive()) hp.og().test_bg_hold_.store(true);
        if (early && hp.cycleActive() && OA::cycleK(hp.og()) + 1 == o.slices) ho.go.store(true);
        a.minorGC();
        if (!early && hp.cycleActive()) hp.og().test_bg_hold_.store(true);
        if (was && !hp.cycleActive()) ++cycles;
    }
    ho.finish();
    std::printf("RESULT arm=%s forks=%d cycles=%d parent=survived\n", early ? "closing-early" : "closing",
                ho.forks, cycles);
    return 0;
}


#if ECO_TLA_TRACE_ENABLED
// ===========================================================================
// The trace build (gc-fork-trace) only.
//
// The runtime calls a probe, a function the harness sets, at named pause points. The `det-*`
// arms, except `det-cr031`, use it to hold one thread inside a window while another acts. Some
// of these points are inside locks that the other thread may need. The pauses at those have a
// time limit. "window=closed" in the RESULT line means that such a pause ran out or that the
// runtime refused a launch. It is taken to mean that the runtime kept the two threads apart, but
// a pause also runs out if the other thread is only slow. "window=closed" is the expected
// outcome in the arms that report it.
// ===========================================================================

/// The `det-*` arm a trial runs. The enumerators from `kDet13Start` to `kDet13L3Minor` are the `det-cr013-*` arms, in
/// an order that `is13` and `itemProbe` rely on.
///
/// - `kDetCr015`: the mutator is paused at a pause end, holding the allocator's mutex, and the host forks. The
///   child could find the mutex held by a thread it does not have.
/// - `kDetCr003`: the host is paused in the helper pool's fork handler, after the pool has drained, and the mutator
///   tries to post a job. The child could wait for a job that no thread will run.
/// - `kDetCr005`: the mutator is paused in `closingFinish` with the episode still running, and the host's fork asks
///   the episode to stop. The parent could abort on the episode's state.
/// - `kDetCr004`: the host is paused after its fork has stopped the background gangs and before it locks them, and
///   the mutator tries to launch the episode again. The fork could copy an episode as running.
/// - `kDetCr031`: the host forks between the mutator's minors, and the child calls `exit`. The child could tear down
///   the mutator's heap, which is not its own.
/// - `kDetCr032`: a thread is paused while it holds the survivor census's mutex, and the host forks. The child's
///   `exit` could wait for that mutex.
enum DetArm : int { kDetNone = 0, kDetCr015 = 1, kDetCr003 = 2, kDetCr005 = 3, kDetCr004 = 4,
                    kDet13Start = 5, kDet13StartExit, kDet13Copy, kDet13CopyScan, kDet13L3Exit, kDet13L3Minor,
                    kDetCr031, kDetCr032 };
/// The arm whose pause points are active, a `DetArm`.
std::atomic<int> g_det{kDetNone};
std::atomic<bool> g_det_fired{false};       ///< Set when the arm's pause point is taken, once per trial.
std::atomic<bool> g_det_mut_go{false};      ///< From the host to the mutator: act now.
std::atomic<bool> g_det_mut_done{false};    ///< From the mutator to the host: done.
std::atomic<bool> g_det_armed_post{false};  ///< `det-cr003`: from now on a post counts.
std::atomic<bool> g_det_posted{false};      ///< `det-cr003`: a post has been made since.
std::atomic<bool> g_det_stopset{false};     ///< `det-cr005`: the fork has asked the episode to stop.
Host* g_host = nullptr;                     ///< The trial's host, set before any pause point is active.
std::atomic<bool> g_det_arm_item{false};    ///< `det-cr013-*`: the collector may pause now.
std::atomic<bool> g_det_in_item{false};     ///< `det-cr013-*`: the collector is paused partway through an item.
std::atomic<bool> g_det_closed{false};      ///< A timed pause ran out or a launch was refused. Not for `det-cr013-*`.
thread_local bool tl_mut = false;           ///< `det-cr013-*`: the mutator, which may run the collector's code.
RegionState* g_R = nullptr;                 ///< `det-cr013-*`: the nursery's region state, owned by it.
const void* g_det_o = nullptr;              ///< `det-cr013-*`: the first object of `buildGraph`, before minor B.
const void* g_det_p = nullptr;              ///< The second, or null if there is none.

/// Waits, with no limit of its own, until `f` is set.
void spinUntil(const std::atomic<bool>& f) {
    while (!f.load()) std::this_thread::yield();
}
/// Waits until `f` is set, for at most `ms` milliseconds, and returns whether it was set. For a pause that may itself
/// be blocking the thread it waits for.
bool spinFor(const std::atomic<bool>& f, uint64_t ms) {
    const uint64_t end = nowNs() + ms * 1'000'000;
    while (!f.load()) {
        if (nowNs() > end) return false;
        std::this_thread::yield();
    }
    return true;
}

/// Returns whether `d` is one of the `det-cr013-*` arms.
bool is13(int d) { return d >= kDet13Start && d <= kDet13L3Minor; }
/// Returns the name of the pause point at which the collector stops in the `det-cr013-*` arm `d`: a start taken but not
/// copied, an object copied but the copy not published, a copy taken from the queue but not scanned, or, in the
/// concurrent engine, an object claimed but not copied.
const char* itemProbe(int d) {
    return d <= kDet13StartExit ? "m5.item.taken"
         : d == kDet13Copy      ? "m5.item.copied"
         : d == kDet13CopyScan  ? "m5.item.popped"
                                : "m5.l3.claimed";
}
/// Returns whether the object the collector has just copied is o, the object that p refers to, in `det-cr013-copy`.
///
/// The job may take the two starts in either order. The copy is o's if o is the start last taken, or if p already has
/// a copy, whose scan has then reached o. It must be called on the collector thread that runs the job.
bool copyIsO() {
    const region::TenureJob& J = g_R->job;
    const tenurework::SerialState& st = J.st;
    if (st.next_start > 0 && st.starts[st.next_start - 1] == g_det_o) return true;
    const char* p = static_cast<const char*>(g_det_p);
    if (p < J.base || p >= J.surv_top) return false;
    uint64_t* w = J.shadow + (static_cast<size_t>(p - J.base) >> J.shadow_shift);
    return tenurework::lookup(w, J.gen) != nullptr;
}

/// The probe callback: runs the part of the active arm that belongs to the pause point `where`, on the thread that
/// reached it, or returns at once if there is none.
void onProbe(const char* where) {
    const int d = g_det.load();
    // `m6.tm.held` and `m6.census.locked` fire under a lock the fork needs, and `m6.pool.drained` while the fork
    // holds locks the mutator needs, so these pauses have a limit.
    if (d == kDetCr015 && !tl_host && std::strcmp(where, "m6.tm.held") == 0 && !g_det_fired.exchange(true)) {
        g_host->go.store(true);                 // fork while the mutator holds `thread_mutex_`
        if (!spinFor(g_host->det_forked, 3000)) g_det_closed.store(true);
    } else if (d == kDetCr003 && tl_host && std::strcmp(where, "m6.pool.drained") == 0 &&
               !g_det_fired.exchange(true)) {
        g_det_mut_go.store(true);               // let the mutator post, between drain and lock
        if (!spinFor(g_det_mut_done, 3000)) g_det_closed.store(true);
    } else if (d == kDetCr003 && !tl_host && std::strcmp(where, "m6.post.cas") == 0 && g_det_armed_post.load()) {
        g_det_posted.store(true);
    } else if (d == kDetCr005 && !tl_host && std::strcmp(where, "m6.closing") == 0 &&
               !g_det_fired.exchange(true)) {
        g_host->go.store(true);                 // fork while the closing is about to join the episode
        spinUntil(g_det_stopset);
    } else if (d == kDetCr005 && tl_host && std::strcmp(where, "m6.stopset") == 0) {
        g_det_stopset.store(true);
    } else if (d == kDetCr004 && tl_host && std::strcmp(where, "m6.bg.stopped") == 0 &&
               !g_det_fired.exchange(true)) {
        g_det_mut_go.store(true);               // let the mutator launch before the gang is locked
        if (!spinFor(g_det_mut_done, 3000)) g_det_closed.store(true);
    } else if (is13(d) && tl_host && std::strcmp(where, "m6.bg.stopped") == 0 && !g_det_fired.exchange(true)) {
        g_det_mut_go.store(true);               // let the mutator run minor B
        spinFor(g_det_mut_done, 3000);
    } else if (is13(d) && !tl_host && !tl_mut && g_det_arm_item.load() && std::strcmp(where, itemProbe(d)) == 0 &&
               (d != kDet13Copy || copyIsO()) && !g_det_in_item.exchange(true)) {
        spinUntil(g_host->det_forked);          // stay mid-item until fork() has returned
    } else if (d == kDetCr032 && !tl_host && std::strcmp(where, "m6.census.locked") == 0 &&
               !g_det_fired.exchange(true)) {
        g_host->go.store(true);                 // fork while this thread holds the census mutex
        if (!spinFor(g_host->det_forked, 3000)) g_det_closed.store(true);
    } else if (d == kDetCr031 && tl_host && std::strcmp(where, "m6.tlh.dtor") == 0) {
        _exit(kForeignTeardown);                // the child's `exit` reached the mutator's heap
    }
}

/// Roots 200 new pairs, for good, so that later collections grow the old generation and page work posts jobs. It asks
/// for no mark cycle.
void growStep(Heap& hp) {
    for (int i = 0; i < 200; ++i) {
        Root x(hp.a, alloc::allocInt(i));
        hp.keep.push_back(std::make_unique<Root>(hp.a, alloc::tuple2(alloc::boxed(x.h), alloc::boxed(x.h), 0)));
        hp.want.push_back(-3);
    }
}

/// Runs one of the arms `det-cr003`, `det-cr004`, `det-cr005`, `det-cr015`, `det-cr031` and `det-cr032`, `which` being
/// its `DetArm`. The host forks while `onProbe` holds a thread paused, except in `det-cr031`, which pauses none.
///
/// Prints a RESULT line, which the driver judges. In the first four arms it returns 0 if it gets to the end, and
/// does not verify the heap. In the last two it returns 0 if the parent's heap verifies and 5 if not, and the line
/// also has `reached`. That is 1 in `det-cr031` if the fork returned in time, and in `det-cr032` if the pause point
/// was taken and one fork was made, even with the window reported closed.
int trialDet(int which, uint64_t seed) {
    if (which == kDetCr003) setenv("ECO_GC_HELPER_JITTER_US", "20000", 1);   // keep the posted job in flight
    const bool exit_arm = which == kDetCr031 || which == kDetCr032;
    if (exit_arm) std::atexit(&markAtexitDone);          // phase 5 begins when the other exit handlers are done
    // `main` may have turned the census off. The census reads its setting at its first use, which is still to come.
    if (which == kDetCr032) setenv("ECO_P1_CENSUS", "1", 1);
    Opts o;
    o.old_pairs = 4000;
    o.slices = 6;
    if (exit_arm) o.pool = false;
    // The mutator must try to relaunch the stopped episode while the host is paused. When this arm was tried with the
    // region nursery it saw no relaunch, for a reason that is not established, so it uses the semi-space nursery. What
    // it tests, that a held gang refuses a launch, belongs to the gang and not to the nursery.
    if (which == kDetCr004) o.regions = false;
    Allocator& a = initHeap(o);
    Heap hp(a, seed, o);
    Elm::tlatrace::setProbe(&onProbe);
    Elm::tlatrace::begin("{\"harness\":\"gc-fork-trace\",\"kind\":\"det\"}", "m6.nothing.");   // probes only
    gc::tla_m6 = true;
    Host ho;
    g_host = &ho;
    ho.on_signal = true;
    ho.child = [&a, which] {
        signal(SIGALRM, onAlarm);
        if (which == kDetCr015 || which == kDetCr003) probeAllocator(a);
        if (which == kDetCr031 || which == kDetCr032) {
            armAlarm(4, 3);                              // before the host's 5 s deadline
            std::exit(kClean);
        }
    };
    ho.run(seed * 23 + 1);
    g_det.store(which);
    int steps = 0;
    const char* what = "none";
    if (which == kDetCr015) {
        while (!g_det_fired.load() && steps < 3000) { growStep(hp); a.minorGC(); ++steps; }
        what = g_det_fired.load() ? "fork-under-thread-mutex" : "no-pause-end";
    } else if (which == kDetCr003) {
        ho.go.store(true);                                   // the host pauses once the pool has drained
        while (!g_det_mut_go.load()) { hp.churn(50, 0); a.minorGC(); ++steps; }
        g_det_armed_post.store(true);
        while (!g_det_posted.load() && steps < 3000) { growStep(hp); a.minorGC(); ++steps; }
        g_det_mut_done.store(true);                          // the host goes on to fork
        what = g_det_posted.load() ? "post-between-drain-and-lock" : "no-post";
    } else if (which == kDetCr005) {
        hp.h->test_force_major_trigger_ = true;
        for (; steps < 200; ++steps) {
            hp.churn(100, 0);
            // So that the episode may still run at the closing.
            if (hp.cycleActive()) hp.og().test_bg_hold_.store(true);
            a.minorGC();
            if (steps > 0 && !hp.cycleActive()) break;
        }
        what = "closing-without-abort";                      // the assertion, if it fired, has ended the trial
    } else if (which == kDetCr004) {
        hp.h->test_force_major_trigger_ = true;
        hp.churn(100, 0);
        a.minorGC();                                         // starts the cycle and launches the episode
        hp.og().test_bg_hold_.store(true);
        ho.go.store(true);                                   // the host pauses once the gangs are stopped
        spinUntil(g_det_mut_go);
        gc::GCBackgroundGang* g = OA::bgGang(hp.og());
        const uint64_t l0 = g->stats().launches.load();
        const uint64_t r0 = g->stats().fork_refusals.load();
        while (g->stats().launches.load() == l0 && g->stats().fork_refusals.load() == r0 && hp.cycleActive() &&
               steps < 100) {
            hp.churn(100, 0);
            a.minorGC();                                     // finds the episode stopped and tries to launch it again
            ++steps;
        }
        const bool relaunched = g->stats().launches.load() > l0 && g->running();
        if (ho.det_forked.load() || g->stats().fork_refusals.load() > r0) g_det_closed.store(true);
        hp.og().test_bg_hold_.store(false);                  // the relaunched member marks
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        g_det_mut_done.store(true);                          // the host goes on to fork
        spinUntil(ho.det_forked);
        ho.window = relaunched ? 1 : 0;
        what = relaunched ? "relaunch-between-stop-and-lock" : (g_det_closed.load() ? "relaunch-refused" : "no-relaunch");
    } else if (which == kDetCr031) {
        // A few minors put the heap's tables to use before the fork.
        int minors = 0;
        while (minors < 3) { hp.churn(50, 0); a.minorGC(); ++minors; ++steps; }
        ho.go.store(true);
        const bool forked = spinFor(ho.det_forked, 3000);
        what = forked ? "fork-between-minors" : "no-fork";
    } else if (which == kDetCr032) {
        // The census takes its mutex, and reaches its pause point, when objects are promoted.
        while (!g_det_fired.load() && steps < 3000) { hp.churn(50, 0); a.minorGC(); ++steps; }
        what = g_det_fired.load() ? "fork-under-census-mutex" : "no-census-record";
    }
    ho.finish();
    g_det.store(kDetNone);
    gc::tla_m6 = false;
    Elm::tlatrace::end("/dev/null");
    hp.finishCycle();
    if (exit_arm) {
        const bool reached = which == kDetCr031 ? std::strcmp(what, "fork-between-minors") == 0
                                                : g_det_fired.load() && ho.forks == 1;
        std::printf("RESULT arm=det what=%s reached=%d window=%s steps=%d forks=%d clean=%d hang_atexit=%d "
                    "hang_dtor=%d foreign_teardown=%d killed=%d abort_or_signal=%d\n",
                    what, reached ? 1 : 0, g_det_closed.load() ? "closed" : "open", steps, ho.forks, ho.counts[kClean],
                    ho.counts[kHangAtexit], ho.counts[kHangDtor], ho.counts[kForeignTeardown], ho.counts[31],
                    ho.counts[30]);
        return hp.verify() ? 0 : 5;
    }
    std::printf("RESULT arm=det what=%s steps=%d forks=%d clean=%d hang_tm=%d hang_drain=%d cr004_window=%d "
                "closed=%d window=%s\n",
                what, steps, ho.forks, ho.counts[kClean], ho.counts[kHangTm], ho.counts[kHangDrain], ho.window,
                g_det_closed.load() ? 1 : 0, g_det_closed.load() ? "closed" : "open");
    return 0;
}

// ---------------------------------------------------------------------------
// The det-cr013-* arms: a fork while the tenure collector is partway through an item. The
// child would inherit a job whose records say the item was taken, with no thread to finish it.
//
// Two minors matter. Minor A copies a small young graph into the survivor space. Minor B hands
// that space over to a tenure job and launches the collector. The host's fork is paused after it
// has stopped the gangs; the mutator then runs minor B, the collector is paused mid-item, and
// the fork goes on. A runtime that refuses minor B's launch closes the window.
// ---------------------------------------------------------------------------
/// Allocates the young graph of the `det-cr013-*` arm `which` and appends its roots to `g`. o and p are the objects of
/// the first two roots.
///
/// - start, start-exit: o and p are Ints with no references. The item at risk is a start that is never copied.
/// - copy: p refers to o, both rooted. At risk is a second copy of o.
/// - copy-scan: o and p are pairs that each refer to Ints of their own. At risk is a copy whose fields are never
///   followed.
/// - l3-exit, l3-minor: 64 roots refer to one pair. At risk is a wait for a claim whose owner is gone.
void buildGraph(Allocator& a, int which, std::vector<std::unique_ptr<Root>>& g) {
    using namespace alloc;
    // Adds a root holding `v`, and returns its value as read back from the root.
    auto root = [&](HPointer v) { g.push_back(std::make_unique<Root>(a, v)); return g.back()->h; };
    if (which == kDet13L3Exit || which == kDet13L3Minor) {
        Root x(a, allocInt(1301));
        Root y(a, allocInt(1302));
        root(tuple2(boxed(x.h), boxed(y.h), 0));
        for (int k = 1; k < 64; ++k) root(g[0]->h);
        return;
    }
    if (which == kDet13CopyScan) {
        Root q1(a, allocInt(1311));
        Root q2(a, allocInt(1312));
        Root i1(a, allocInt(1313));
        Root i2(a, allocInt(1314));
        root(tuple2(boxed(q1.h), boxed(i1.h), 0));
        root(tuple2(boxed(q2.h), boxed(i2.h), 0));
        return;
    }
    if (which == kDet13Copy) {
        Root z(a, allocInt(1321));
        HPointer o = root(allocInt(1322));
        root(tuple2(boxed(o), boxed(z.h), 0));
        return;
    }
    root(allocInt(1331));
    root(allocInt(1332));
}

/// Runs the `det-cr013-*` arm `which`. The child adopts the dead mutator's heap, runs two minors and verifies it, or
/// calls `exit` in the `-exit` arms.
///
/// Prints a RESULT line, which the driver judges. `reached=1` means that the collector was paused mid-item at the fork,
/// or that the window is reported closed. If the setup fails, the line says why, with `reached=0`, and the result is 0.
/// Otherwise returns 0 if the parent's heap verifies and its graph resolves, and 5 if not.
int trialDetCr013(int which, uint64_t seed) {
    std::atexit(&markAtexitDone);
    setenv("ECO_GC_HELPER_JITTER_US", "0", 1);    // no random delay before the collector starts
    const bool l3 = which == kDet13L3Exit || which == kDet13L3Minor;
    const bool exit_child = which == kDet13StartExit || which == kDet13L3Exit;
    Opts o;
    o.old_pairs = 2000;
    o.regions = true;
    o.conc = false;
    o.pool = false;
    o.tenure_b = l3 ? 2 : 1;
    Allocator& a = initHeap(o);
    Heap hp(a, seed, o);
    tl_mut = true;
    RegionState* R = NurserySpaceTestAccess::region(hp.h->getNursery());
    g_R = R;
    // Prints the RESULT line of a trial that could not be set up.
    auto notReached = [](const char* why) {
        std::printf("RESULT arm=det13 reached=0 why=%s\n", why);
        return 0;
    };
    if (R == nullptr) return notReached("no-regions");
    // The collector must exist before minor B: its constructor takes the gang registry's mutex, which the paused
    // host will hold. These minors also make the first graph old.
    for (int k = 0; k < 6 || (!R->collector && k < 200); ++k) { hp.churn(20, 0); a.minorGC(); }
    if (!R->collector) return notReached("no-collector");
    // Makes room in the nursery, so that building the graph should need no minor.
    a.minorGC();
    std::vector<std::unique_ptr<Root>> g;
    const uint64_t m0 = R->minor_seq;
    buildGraph(a, which, g);
    if (R->minor_seq != m0) return notReached("minor-during-build");
    a.minorGC();                                  // minor A
    g_det_o = AllocatorTestAccess::fromPointer(g[0]->h);
    g_det_p = g.size() > 1 ? AllocatorTestAccess::fromPointer(g[1]->h) : nullptr;
    Elm::tlatrace::setProbe(&onProbe);
    Elm::tlatrace::begin("{\"harness\":\"gc-fork-trace\",\"kind\":\"det13\"}", "m6.nothing.");   // probes only
    gc::tla_m6 = true;
    tenurework::tla_probes = true;
    Host ho;
    g_host = &ho;
    ho.on_signal = true;
    ThreadLocalHeap* heap = hp.h;
    ho.child = [&a, &hp, heap, exit_child] {
        signal(SIGALRM, onAlarm);
        if (exit_child) {
            armAlarm(4, 3);
            std::exit(kClean);
        }
        // Not something a fork supports: the child takes over the heap of a mutator it does not have. Its first minor
        // must finish a job that no thread is running.
        AllocatorTestAccess::adoptThreadHeap(a, heap);
        armAlarm(3, 3);                           // before the host's 5 s deadline
        a.minorGC();
        a.minorGC();
        alarm(0);
        _exit(hp.verify() ? kClean : 4);
    };
    ho.run(seed * 31 + 7);
    g_det.store(which);
    const uint64_t mb = R->minor_seq;
    const uint64_t r0 = R->collector->stats().fork_refusals.load();
    ho.go.store(true);                            // the host pauses once the gangs are stopped
    spinUntil(g_det_mut_go);
    g_det_arm_item.store(true);
    a.minorGC();                                  // minor B
    // Closed: the launch was refused, and the next minor will do the job, or the fork did not wait.
    const bool closed = ho.det_forked.load() || R->collector->stats().fork_refusals.load() > r0;
    const bool in_item = !closed && spinFor(g_det_in_item, 2000);
    const bool reached = closed || (in_item && R->minor_seq == mb + 1 && (!l3 || R->job.conc_parallel));
    const int job_state = static_cast<int>(R->job.state);
    const bool conc_par = R->job.conc_parallel;
    const size_t starts = R->job.st.starts.size();
    g_det_mut_done.store(true);                   // the host goes on to fork
    spinUntil(ho.det_forked);
    ho.finish();
    g_det.store(kDetNone);
    gc::tla_m6 = false;
    tenurework::tla_probes = false;
    Elm::tlatrace::end("/dev/null");
    for (int k = 0; k < 3; ++k) a.minorGC();      // merges the job in the parent
    bool graph_ok = true;
    for (auto& r : g) graph_ok = graph_ok && a.resolve(r->h) != nullptr;
    std::printf("RESULT arm=det13 reached=%d window=%s in_item=%d job_state=%d conc_parallel=%d starts=%zu "
                "forks=%d clean=%d fail=%d hang_heap=%d hang_atexit=%d hang_dtor=%d killed=%d "
                "abort_or_signal=%d\n",
                reached ? 1 : 0, closed ? "closed" : "open", in_item ? 1 : 0, job_state, conc_par ? 1 : 0, starts,
                ho.forks, ho.counts[kClean], ho.counts[4], ho.counts[kHangHeap], ho.counts[kHangAtexit],
                ho.counts[kHangDtor], ho.counts[31], ho.counts[30]);
    return (hp.verify() && graph_ok) ? 0 : 5;
}

/// Runs `gangs`: records the trace of one mark cycle of the real allocator with at most one fork, for a check against
/// a model of the gangs, and writes it to the file named by `ECO_TLA_TRACE_OUT`. If that is unset or empty, nothing is
/// written, which is not an error.
///
/// `argv[0]` is the arm's name, and six arguments must follow:
/// - the mode: `none` for no fork, `host` for a fork by the host, `mut-parent` or `mut-child` for a fork by the
///   mutator between pauses, whose parent or child goes on and writes the trace;
/// - the seed, which chooses the minor before which the fork is made, or in `host` mode asked for;
/// - the number of marking steps, at least 3;
/// - the number of threads that mark in the closing, the mutator included, 1 or 2;
/// - `bg_first` to configure the mark gang before the background gang is made, or `mark_first` to do it after;
/// - 1 to ask the background members to wait for the closing, to leave it marking to do, or 0. Members that have
///   already begun to mark ignore the request.
///
/// The exit status is 0 on success, 1 if the child of `mut-child` failed, 2 for bad arguments, and 3 if writing the
/// trace fails or the gang is missing. In `mut-child` it is the child that writes, so a failure to write gives 1, and
/// neither process returns from here.
int gangsTrace(int argc, char** argv) {
    if (argc != 7) {
        std::fprintf(stderr, "usage: gangs <none|host|mut-parent|mut-child> <seed> <T> <mark threads> "
                             "<bg_first|mark_first> <hold 0|1>\n");
        return 2;
    }
    const std::string mode = argv[1];
    const uint64_t seed = std::strtoull(argv[2], nullptr, 10);
    const unsigned T = static_cast<unsigned>(std::atoi(argv[3]));
    const unsigned mt = static_cast<unsigned>(std::atoi(argv[4]));
    const std::string order = argv[5];
    const bool hold = std::atoi(argv[6]) != 0;
    if ((mode != "none" && mode != "host" && mode != "mut-parent" && mode != "mut-child") || T < 3 ||
        (mt != 1 && mt != 2) || (order != "bg_first" && order != "mark_first")) {
        std::fprintf(stderr, "gangs: bad arguments\n");
        return 2;
    }
    Opts o;
    o.slices = T;
    o.mark_threads = mt;
    o.old_pairs = 3000;
    o.pool = false;
    // `order` changes only when the mark gang is configured. The fork handlers take the background gangs before the
    // mark gang in either case, so the trace's header always says "bg_first".
    if (order == "bg_first") gc::GCMarkGang::instance().configure(mt, 0);
    Allocator& a = initHeap(o);
    Heap hp(a, seed, o);
    Elm::tlatrace::nameThread("mut", -1);
    // A cycle that is not recorded creates the background gang.
    hp.h->test_force_major_trigger_ = true;
    do { hp.churn(100, 0); a.minorGC(); } while (hp.cycleActive());
    if (order == "mark_first") gc::GCMarkGang::instance().configure(mt, 0);
    gc::GCBackgroundGang* g = OA::bgGang(hp.og());
    if (g == nullptr) die("no background gang");
    std::mt19937_64 rng(seed);
    const int fork_step = 1 + static_cast<int>(rng() % std::max(1u, std::min(3u, T - 2)));
    char hdr[512];
    std::snprintf(hdr, sizeof hdr,
                  "{\"harness\":\"gc-fork-trace\",\"kind\":\"gangs\",\"mode\":\"%s\",\"seed\":%llu,\"T\":%u,"
                  "\"mark_threads\":%u,\"order\":\"%s\",\"forker\":\"%s\",\"side\":\"%s\",\"bgkey\":\"B%lld\","
                  "\"fgkey\":\"F%lld\",\"fork_step\":%d,\"hold\":%s}",
                  mode.c_str(), static_cast<unsigned long long>(seed), T, mt, "bg_first",
                  mode == "host" ? "host" : (mode == "none" ? "none" : "mut"),
                  mode == "mut-child" ? "child" : "parent",
                  static_cast<long long>(reinterpret_cast<uintptr_t>(g)),
                  static_cast<long long>(reinterpret_cast<uintptr_t>(&gc::GCMarkGang::instance())), fork_step,
                  hold ? "true" : "false");
    Host ho;
    ho.on_signal = true;
    ho.child = [] {};
    if (mode == "host") ho.run(seed * 29 + 3);
    Elm::tlatrace::begin(hdr, "minor,t0,t0end,launch,reap,relaunch,step,closing,handoff,stop,gang.,fork.");
    gc::tla_m6 = true;
    hp.h->test_force_major_trigger_ = true;
    bool in_child = false;
    pid_t child = -1;
    for (int k = 0; k < 400; ++k) {
        hp.churn(100, 0);
        // A closing that joins the episode releases the hold.
        if (hold && hp.cycleActive()) hp.og().test_bg_hold_.store(true);
        if (k == fork_step && mode == "host") ho.go.store(true);   // the host forks; the next pauses race it
        // The closing waits for the fork, so that no trace has the fork stop an episode that the closing is joining.
        if (mode == "host" && k >= static_cast<int>(T) && k >= fork_step && !ho.det_forked.load()) {
            // The hold is released first, so that no member the fork waits for is held back.
            hp.og().test_bg_hold_.store(false);
            spinUntil(ho.det_forked);
        }
        if (k == fork_step && (mode == "mut-parent" || mode == "mut-child")) {
            std::fflush(stdout);
            const pid_t pid = fork();                        // between pauses
            if (pid < 0) die("fork");
            if (pid == 0) {
                if (mode == "mut-parent") _exit(0);
                in_child = true;
            } else {
                child = pid;
                if (mode == "mut-child") {                   // the child writes the log
                    int st = 0;
                    waitpid(pid, &st, 0);
                    std::printf("gangs trace %s PASS (child: %d)\n", mode.c_str(), st);
                    _exit(WIFEXITED(st) && WEXITSTATUS(st) == 0 ? 0 : 1);
                }
            }
        }
        a.minorGC();
        if (k > 0 && !hp.cycleActive()) break;               // the handoff
    }
    if (mode == "host") ho.finish();
    if (child > 0 && !in_child) {
        int st = 0;
        waitpid(child, &st, 0);
    }
    gc::tla_m6 = false;
    if (!Elm::tlatrace::end(nullptr)) die("writing the trace");
    std::printf("gangs trace %s PASS%s\n", mode.c_str(), in_child ? " (child log)" : "");
    std::fflush(stdout);
    if (in_child) _exit(0);
    return 0;
}
#endif

// ---------------------------------------------------------------------------
// The driver: one process per trial, each with a deadline.
// ---------------------------------------------------------------------------
/// What a trial left behind.
struct TrialOut {
    int status = 0;           ///< The wait status, as `waitpid` gives it.
    bool timed_out = false;
    std::string out;          ///< What the trial and its children wrote to stdout and stderr.
};

/// Runs `body` in a new process, whose exit status is what `body` returns, and collects its output. The process leads a
/// group of its own, and the group is killed after `deadline_s` seconds. Before the deadline, the wait lasts until
/// every process that holds the output pipe has closed it, the trial's children included.
///
/// The caller should have only one thread, since the trial is a fork of it. Ends the program with status 3 if the pipe
/// or the fork fails.
TrialOut runTrial(const std::function<int()>& body, int deadline_s) {
    int fd[2];
    if (pipe(fd) != 0) die("pipe");
    std::fflush(stdout);
    std::fflush(stderr);
    const pid_t pid = fork();
    if (pid < 0) die("fork trial");
    if (pid == 0) {
        setpgid(0, 0);
        dup2(fd[1], 1);
        dup2(fd[1], 2);
        close(fd[0]);
        close(fd[1]);
        const int rc = body();
        std::fflush(stdout);
        std::fflush(stderr);
        _exit(rc);
    }
    close(fd[1]);
    TrialOut r;
    const uint64_t t_end = nowNs() + static_cast<uint64_t>(deadline_s) * 1'000'000'000ull;
    char buf[4096];
    for (;;) {
        pollfd p{fd[0], POLLIN, 0};
        const int n = poll(&p, 1, 200);
        if (n > 0) {
            const ssize_t k = read(fd[0], buf, sizeof buf);
            if (k <= 0) break;
            r.out.append(buf, static_cast<size_t>(k));
        }
        if (nowNs() > t_end) { r.timed_out = true; break; }
    }
    if (r.timed_out) kill(-pid, SIGKILL);
    waitpid(pid, &r.status, 0);
    if (r.timed_out) kill(-pid, SIGKILL);       // again, for any child made in the meantime
    close(fd[0]);
    return r;
}

/// Returns whether `s` contains `what`, on any line or part of one.
bool hasLine(const std::string& s, const char* what) { return s.find(what) != std::string::npos; }

/// Returns the number after `key` and an equals sign in the RESULT line `line`, or -1 if there is no such field. A
/// value that is not a number gives 0.
long fieldOf(const std::string& line, const char* key) {
    const std::string k = std::string(" ") + key + "=";
    const size_t p = line.find(k);
    return p == std::string::npos ? -1 : std::atol(line.c_str() + p + k.size());
}

#if ECO_TLA_TRACE_ENABLED
/// Runs `trials` trials of a `det-cr013-*`, `det-cr031` or `det-cr032` arm, `which` being its `DetArm`, with the seeds
/// `seed`, `seed` + 1 and so on, and prints a verdict for each and a summary.
///
/// A trial counts only if it exits 0, which means that the parent's heap verified, and says it reached its window or
/// found it closed. It has then reproduced the fault if its oracle holds: a certain message in the output, or a certain
/// end of the child. A closed window with a child that shows the fault counts as reproduced. Except in
/// `det-cr013-start-exit`, a child that ends badly in some other way does not count against the trial.
///
/// Returns the exit status: 4 if any trial missed its window; otherwise 3 if any trial failed or timed out, or if only
/// some reproduced the fault; 1 if all did; and 0 if none did.
int driverRegister(const std::string& arm, int which, int trials, uint64_t seed) {
    int hit = 0, miss = 0, closed = 0, not_reached = 0, errors = 0;
    for (int t = 0; t < trials; ++t) {
        const uint64_t s = seed + static_cast<uint64_t>(t);
        const TrialOut r = runTrial([which, s] { return is13(which) ? trialDetCr013(which, s) : trialDet(which, s); },
                                    120);
        std::string line;
        const size_t at = r.out.find("RESULT ");
        if (at != std::string::npos) line = r.out.substr(at, r.out.find('\n', at) - at);
        const bool reached = fieldOf(line, "reached") == 1;
        const bool win_closed = line.find(" window=closed") != std::string::npos;
        const char* oracle = "?";
        bool rep = false;
        switch (which) {
            case kDet13Start: oracle = "TV1: resolve found no forwarding"; rep = hasLine(r.out, oracle); break;
            case kDet13Copy: oracle = "TV3/TV4: forwarded objects != tenured"; rep = hasLine(r.out, oracle); break;
            case kDet13CopyScan:
                oracle = "TV6: a tenured copy has a young child after the merge";
                rep = hasLine(r.out, oracle);
                break;
            case kDet13StartExit: oracle = "child not clean"; rep = fieldOf(line, "clean") != fieldOf(line, "forks"); break;
            case kDet13L3Exit: oracle = "hang_dtor (code 15)"; rep = fieldOf(line, "hang_dtor") > 0; break;
            case kDet13L3Minor: oracle = "hang_heap (code 13)"; rep = fieldOf(line, "hang_heap") > 0; break;
            case kDetCr031: oracle = "foreign_teardown (code 16)"; rep = fieldOf(line, "foreign_teardown") > 0; break;
            case kDetCr032: oracle = "hang_atexit (code 14)"; rep = fieldOf(line, "hang_atexit") > 0; break;
        }
        const bool ok_exit = !r.timed_out && WIFEXITED(r.status) && WEXITSTATUS(r.status) == 0;
        const char* verdict;
        if (!ok_exit) { ++errors; verdict = r.timed_out ? "ERROR (timeout)" : "ERROR (trial failed)"; }
        else if (!reached) { ++not_reached; verdict = "NOT REACHED"; }
        else if (rep) { ++hit; verdict = "REPRODUCED"; }
        else if (win_closed) { ++closed; verdict = "window closed"; }
        else { ++miss; verdict = "not reproduced"; }
        std::printf("trial %d seed %llu: %s [oracle: %s] %s\n", t, static_cast<unsigned long long>(s), verdict,
                    oracle, line.c_str());
        if (g_backtrace || !ok_exit) {
            std::printf("  --- trial output (tail) ---\n%s\n",
                        r.out.substr(r.out.size() > 3000 ? r.out.size() - 3000 : 0).c_str());
        }
    }
    std::printf("SUMMARY arm=%s trials=%d reproduced=%d not_reproduced=%d window_closed=%d not_reached=%d "
                "errors=%d\n", arm.c_str(), trials, hit, miss, closed, not_reached, errors);
    if (not_reached > 0) return 4;
    if (errors > 0) return 3;
    if (hit == trials) return 1;
    if (hit == 0) return 0;
    return 3;
}
#endif

/// Runs `trials` trials of `arm`, with the seeds `seed`, `seed` + 1 and so on, prints a line for each and a summary
/// with the totals, where not 0, of the RESULT fields that `keys` lists, and returns the program's exit status. The
/// arms in `kRegisterArms` are left to `driverRegister`. An unknown `arm` gives 2, before any trial is run.
int driver(const std::string& arm, int trials, uint64_t seed) {
#if ECO_TLA_TRACE_ENABLED
    static const std::pair<const char*, int> kRegisterArms[] = {
        {"det-cr013-start", kDet13Start},       {"det-cr013-start-exit", kDet13StartExit},
        {"det-cr013-copy", kDet13Copy},         {"det-cr013-copy-scan", kDet13CopyScan},
        {"det-cr013-l3-exit", kDet13L3Exit},    {"det-cr013-l3-minor", kDet13L3Minor},
        {"det-cr031", kDetCr031},               {"det-cr032", kDetCr032}};
    for (const auto& ra : kRegisterArms)
        if (arm == ra.first) return driverRegister(arm, ra.second, trials, seed);
#endif
    std::function<int(uint64_t)> body;
    int deadline = 240;
    if (arm == "mut") body = [](uint64_t s) { return trialMut(s); };
    else if (arm == "host") body = [](uint64_t s) { return trialHost(s, false); };
    else if (arm == "host-exit") body = [](uint64_t s) { return trialHost(s, true); };
    else if (arm == "two-heap") body = [](uint64_t s) { return trialTwoHeap(s); };
    else if (arm == "relaunch") body = [](uint64_t s) { return trialRelaunch(s); };
    else if (arm == "closing") body = [](uint64_t s) { return trialClosing(s, false); };
    else if (arm == "closing-early") body = [](uint64_t s) { return trialClosing(s, true); };
    else if (arm == "tenure-storm") body = [](uint64_t s) { return trialStorm(s, false); };
    else if (arm == "tenure-storm-l3") body = [](uint64_t s) { return trialStorm(s, true); };
#if ECO_TLA_TRACE_ENABLED
    else if (arm == "det-cr015") body = [](uint64_t s) { return trialDet(kDetCr015, s); };
    else if (arm == "det-cr003") body = [](uint64_t s) { return trialDet(kDetCr003, s); };
    else if (arm == "det-cr005") body = [](uint64_t s) { return trialDet(kDetCr005, s); };
    else if (arm == "det-cr004") body = [](uint64_t s) { return trialDet(kDetCr004, s); };
#endif
    else return 2;
    // `aborted_cr005`: trials aborted by the assertion in `closingFinish` about the episode's state.
    int aborted_cr005 = 0, other_fail = 0, timeouts = 0;
    long cr013_aborts = 0;   // `tenure-storm*`: messages of the collector's checks TV1, TV3 and TV6
    const bool storm = arm == "tenure-storm" || arm == "tenure-storm-l3";
    long tot[17] = {0};
    const char* keys[] = {"forks=", "clean=", "hang_tm=", "hang_drain=", "hang_heap=", "hang_atexit=",
                          "hang_dtor=", "killed=", "abort_or_signal=", "launch_in_prepare=", "cr004_window=",
                          "cr023_stall=", "ok=", "bad=", " window=", "fail=", "closed="};
    const int nkeys = sizeof keys / sizeof keys[0];
    for (int t = 0; t < trials; ++t) {
        const uint64_t s = seed + static_cast<uint64_t>(t);
        const TrialOut r = runTrial([&body, s] { return body(s); }, deadline);
        const bool cr005 = WIFSIGNALED(r.status) && WTERMSIG(r.status) == SIGABRT &&
                           hasLine(r.out, "bg_ep_ == BgEpisode::Finished");
        std::string line;
        const size_t at = r.out.find("RESULT ");
        if (at != std::string::npos) line = r.out.substr(at, r.out.find('\n', at) - at);
        std::printf("trial %d seed %llu: %s%s%s\n", t, static_cast<unsigned long long>(s),
                    r.timed_out ? "TIMEOUT " : "",
                    cr005 ? "ABORT closingFinish assert(bg_ep_ == Finished) (CR-005) "
                          : (WIFSIGNALED(r.status) ? "SIGNAL " : ""),
                    line.c_str());
        if (storm) {
            for (const char* tv : {"FATAL: tenure: TV1:", "FATAL: tenure: TV3", "FATAL: tenure: TV6:", "TV1: resolve found no forwarding for"}) {
                for (size_t p = r.out.find(tv); p != std::string::npos; p = r.out.find(tv, p + 1)) ++cr013_aborts;
            }
        }
        if (g_backtrace) std::printf("  --- trial output ---\n%s\n", r.out.c_str());
        if (r.timed_out) ++timeouts;
        else if (cr005) ++aborted_cr005;
        else if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 0) {
            ++other_fail;
            std::printf("  --- trial output (tail) ---\n%s\n", r.out.substr(r.out.size() > 2000 ? r.out.size() - 2000 : 0).c_str());
        }
        for (int k = 0; k < nkeys; ++k) {
            const size_t p = line.find(keys[k]);
            if (p != std::string::npos) tot[k] += std::atol(line.c_str() + p + std::strlen(keys[k]));
        }
    }
    std::printf("SUMMARY arm=%s trials=%d timeouts=%d cr005_aborts=%d other_failures=%d", arm.c_str(), trials,
                timeouts, aborted_cr005, other_fail);
    for (int k = 0; k < nkeys; ++k)
        if (tot[k] != 0) std::printf(" %s%ld", keys[k], tot[k]);
    if (storm) std::printf(" cr013_tv_aborts=%ld", cr013_aborts);
    std::printf("\n");
    // In `tenure-storm`, a child's failure for another reason is not the fault looked for, so it is only printed.
    if (storm) {
        if (timeouts > 0 || other_fail > 0) return 3;
        return (cr013_aborts > 0 || (arm == "tenure-storm-l3" && tot[6] > 0)) ? 1 : 0;
    }
    if (arm == "mut") return (timeouts == 0 && other_fail == 0 && aborted_cr005 == 0) ? 0 : 1;
    if (arm == "closing" || arm == "closing-early" || arm == "det-cr005") return aborted_cr005 > 0 ? 1 : 0;
    // `tot[10]` counts episodes relaunched inside the window, and `tot[16]` trials that reported it closed.
    if (arm == "det-cr004") return tot[10] > 0 ? 1 : (tot[16] == trials ? 0 : 4);
    if (arm == "relaunch") return (tot[10] + tot[11] > 0) ? 1 : 0;
    // `host`, `host-exit`, `two-heap`, `det-cr015` and `det-cr003`: a child counted in a hang, killed or signal field
    // of the RESULT line is the fault. The line of the last two has only `hang_tm` and `hang_drain`.
    const long bad = tot[2] + tot[3] + tot[4] + tot[5] + tot[6] + tot[7] + tot[8];
    if (bad > 0 || timeouts > 0 || other_fail > 0) return 1;
    // These two are clean only if every trial reported its window closed.
    if ((arm == "det-cr015" || arm == "det-cr003") && tot[16] != trials) return 4;
    return 0;
}

}  // namespace

/// Runs the arm named by the first argument, with an optional number of trials (5 if absent) and first seed (1 if
/// absent), or the `gangs` recording. The exit status is the one the file comment describes.
int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <mut|host|host-exit|two-heap|relaunch|closing|closing-early> "
                             "[trials [seed]]\n  also: tenure-storm|tenure-storm-l3\n  trace build also: det-cr015|det-cr003|det-cr005|det-cr004, "
                             "det-cr013-{start,start-exit,copy,copy-scan,l3-exit,l3-minor}|det-cr031|det-cr032 "
                             "[trials [seed]]; gangs <mode> <seed> <T> <mark threads> <order>\n", argv[0]);
        return 2;
    }
    // The survivor census has a mutex and a fork handler of its own. It is turned off so that the arms exercise the
    // collector's fork handling alone; `det-cr032` turns it on again.
    if (std::getenv("FORK_HARNESS_CENSUS") == nullptr) setenv("ECO_P1_CENSUS", "0", 1);
#if ECO_TLA_TRACE_ENABLED
    if (std::strcmp(argv[1], "gangs") == 0) return gangsTrace(argc - 1, argv + 1);
#endif
    g_backtrace = std::getenv("FORK_HARNESS_BT") != nullptr;
    if (g_backtrace) {
        signal(SIGABRT, onAbort);
        signal(SIGSEGV, onAbort);
        signal(SIGBUS, onAbort);
    }
    const int trials = argc > 2 ? std::atoi(argv[2]) : 5;
    const uint64_t seed = argc > 3 ? std::strtoull(argv[3], nullptr, 10) : 1;
    const int rc = driver(argv[1], trials, seed);
    if (rc == 2) std::fprintf(stderr, "unknown arm %s\n", argv[1]);
    return rc;
}
