// The garbage collector does much of its work on other threads: background markers trace the old generation between
// pauses, several workers can copy survivors in a minor collection, tenure collectors promote objects while the program
// runs, and a helper pool discards and populates pages. A data race between two of them may damage nothing in any one
// run. This program drives the real allocator with those threads on, built so that ThreadSanitizer (TSan) can report
// such races. It is the `main` of two executables of a standalone CMake project (CMakeLists.txt here), which build it
// with assertions and `ECO_HEAP_VALIDATE` on.
//
// The words used below. A *minor* collects the nursery, where objects are born, and a *major* the old generation. A
// *mark cycle* is a major's marking spread over several minors: it starts with a snapshot in one pause (*t0*), takes
// one step at the end of each of a set number of later minors, and ends in the pause of the minor after those (the
// *handoff*), unless it is finished early. An *episode* is one run of the background markers within a cycle. An
// explicit major, by contrast, does all its marking in one pause. The *region nursery* is the default nursery, and the
// *semi-space nursery* the alternative. A *YLOS* object is a large object with references that is still young; it lives
// in the old generation's address space and is never moved.
//
// The fixture is `scenario`: one thread allocates, collects and checks, for a number of steps. It keeps an old
// population of (Int, Int) pairs, replaces some of them with young pairs, adds large strings, and forces a mark cycle
// every so many steps, unless one is running, so that minors run while the background markers do. `Knobs` adds other
// things. Stack walking is stubbed out in these builds, so every value the driver holds across a collection is in the
// `RootSet` or rooted by the function it is passed to. The driver boxes Ints on purpose, which compiled programs never
// do.
//
// `gc-heap-tsan` is the TSan build. What it runs depends on its first argument:
//
//   - none: eleven scenarios, all on the region nursery, then the `ylos-sweep` arm with its defaults. The eleven cover
//     serial minors and minors that may use three or four workers, one and four tenure collectors and promotion ages 1
//     to 3. The last two add the helper pool and the families of `buildFamily`. A first argument that is not listed
//     here does the same.
//   - `pool` or `ylos`: `armMain`.
//   - `lbaba`: `lbabaMain`.
//   - `promo`, `ylos-sweep`, `cr012` and the `det-cr0...` names: the other source files, as `main` shows.
//
// `gc-heap-trace` is built instead with `-DECO_TLA_TRACE=ON`, without TSan. It records the collector's events, to be
// replayed against the TLA+ models under test/tla. `gc-heap-trace cycle <name>` runs one of `kTraceScenarios`; `tiny`,
// `promo` and `tenure` run the other source files. Anything else prints a usage message and exits with status 2.
//
// What a run establishes:
//
//   - The allocator's own validators, which abort, and TSan, in its build, report nothing. TSan's reports do not stop
//     the PASS line from being printed, so its output or the exit status must be looked at too.
//   - Every `verify_every` steps, each kept pair still holds the Int expected of it, which is an old pair's number or
//     the step in which a replacement was made, and each live family passes `checkFamily`. A failure prints a message
//     and exits with status 1.
//
// Among what is not tested: the contents of the large strings and of the short strings in the replacement pairs; the
// second Int of an old pair; and whether the threads really overlapped. The counters that show the overlap, such as
// episodes, parallel minors and pool jobs, are printed and not checked. The TSan build does not fork.
#include "Allocator.hpp"
#include "GCHelperPool.hpp"
#include "HeapHelpers.hpp"
#include "OldGenSpace.hpp"
#include "PageWork.hpp"
#include "ThreadLocalHeap.hpp"
#include "TlaTrace.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <random>
#include <vector>
#if ECO_TLA_TRACE_ENABLED
#include <cstring>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include "GCHelperPool.hpp"

/// Runs the trace build's `tiny` arm (tiny_graph.cpp), which records every marking decision on a heap of at most eight
/// objects. `argv[0]` is the arm's name. Returns the exit status.
int tinyGraphMain(int argc, char** argv);
/// Runs the trace build's `promo` arm (promo_sweep.cpp), which records one parallel minor that promotes objects while a
/// lazy sweep is pending. `argv[0]` is the arm's name. Returns the exit status.
int promoTraceMain(int argc, char** argv);
/// Runs the trace build's `tenure` arm (tiny_tenure.cpp), which records tenure jobs and pauses on a heap of at most
/// eight objects. `argv[0]` is the arm's name. Returns the exit status.
int tinyTenureMain(int argc, char** argv);
#endif

#if ECO_FORBID_PRIMITIVE_BOXES
/// A variable whose initialiser permits boxed Ints in this process. The runtime otherwise aborts when one is made, and
/// this driver makes them on purpose, in both builds.
static const bool g_unitTestPermitsBoxes = (eco_primitive_boxes_permitted = true);
#endif

using namespace Elm;

namespace {
/// Prints `w` to stderr as a failure and exits with status 1. `w` must not be null.
[[noreturn]] void fail(const char* w) {
    std::fprintf(stderr, "heap_driver FAIL: %s\n", w);
    std::exit(1);
}
/// A heap reference registered as a root of the calling thread's heap, from construction until destruction.
///
/// A collection that moves the object updates `h`, and `h` may be assigned at any time. The `Allocator` must outlive
/// the `Root`. Do not copy one: the copy would not be registered, although its destructor would remove it.
struct Root {
    Allocator& a;
    HPointer h;
    /// Roots `v`. Does not allocate on the Elm heap.
    Root(Allocator& al, HPointer v) : a(al), h(v) { a.getRootSet().addRoot(&h); }
    ~Root() { a.getRootSet().removeRoot(&h); }
};
/// Returns the value of the boxed Int that `hp` refers to, and fails the run if it refers to another kind of object.
/// `hp` must not be an embedded constant.
i64 intOf(Allocator& a, HPointer hp) {
    void* o = a.resolve(hp);
    if (!o || getHeader(o)->tag != Tag_Int) fail("expected an Int");
    return static_cast<ElmInt*>(o)->value;
}

/// What one `scenario` does beyond its positional arguments. The defaults are those of the first nine scenarios of the
/// default run. An `..._every` of 0 turns its feature off, except for `cycle_every` and `verify_every`, which must not
/// be 0. An `..._at` is the remainder of the step number at which the feature acts.
struct Knobs {
    int steps = 900;
    int cycle_every = 40;               ///< Force a mark cycle at such a step, unless one is running.
    int old_pairs = 60000;              ///< Old pairs built. One in 16 is kept.
    int fork_every = 0, fork_at = 0;    ///< Fork if a cycle is running. Trace build only.
    /// Whether to have launches of the background markers refused, as they are while a fork is in progress. It is done
    /// for the minor right after each fork, which could otherwise launch them again, and for the minor that starts
    /// every second forced cycle, once the markers exist. Trace build only.
    bool refuse = false;
    int major_every = 0, major_at = 0;  ///< Run an explicit major if a cycle is running. Trace build only.
    double finish_fraction = 0;         ///< `incremental_mark_finish_fraction`; 0 keeps the default.
    /// 60 KiB Bytes values allocated and dropped in each step. The memory of one found dead during a cycle is freed at
    /// the handoff, and a cycle that has put off enough of that ends early.
    int churn_bodies = 0;
    float global_fraction = 0;          ///< `major_gc_global_pressure_fraction`; 0 keeps the default.
    size_t max_heap_mb = 0;             ///< `max_heap_size` in MiB; 0 means 512.
    /// The name to record the scenario's cycle events under, or null to record nothing. Not owned; it must last for the
    /// call. Trace build only.
    const char* trace = nullptr;
    /// Whether to run the helper pool with two threads (`gc_thread_mode` 2), so that its discard and populate jobs can
    /// run beside the background markers and parallel minors.
    bool pool = false;
    int ylos_every = 0;                 ///< Build a family (`buildFamily`) in every such step.
    int cycle_at = 0;                   ///< The remainder that goes with `cycle_every`.
    int idle_major_every = 0, idle_major_at = 0;   ///< Run an explicit major, whether or not a cycle is running.
    /// Allocate a large string in every such step and drop it in the next. Its body is 8 bytes smaller than an Array of
    /// `ylos_len` elements.
    int lb_every = 0;
    /// In every such step from step 8 on, make a young pair the only holder, apart from its root, of an old pair. Both
    /// are dropped in the next step, for which the value must be above 1.
    int doom_every = 0;
    size_t ylos_len = 0;                ///< The number of elements in each family's Array; 0 picks it at random.
    int verify_every = 25;              ///< Check the kept values and the families in every such step.
};

/// The number of parents in a family, each a root of its own.
///
/// A parallel minor visits the roots on one worker and then deals the objects found there to all of them in turn.
/// With eight separate roots, several workers can therefore reach one Array in the same minor. Parents joined in a
/// tree under one root would tend to stay with one worker, which shares its private work only now and then.
constexpr int kFamilyParents = 8;
/// The number of families alive at once. A new one replaces the oldest.
constexpr size_t kFamilyRing = 16;
/// The roots of one family of objects around a large Array, and what its contents must be. `buildFamily` describes the
/// objects.
struct Family {
    std::vector<std::unique_ptr<Root>> parents;   ///< Empty when there is no family in this slot.
    int64_t serial = 0;                           ///< The number that identifies the family and determines its Ints.
    size_t len = 0;                               ///< The number of elements in the Array.
    bool chained = false;                         ///< Whether element 0 is the previous family's Array.
};
/// Returns the value of the young Int at element `i` of the Array of family `serial`. There are eight per family.
i64 familyInt(int64_t serial, size_t i) { return serial * 16 + static_cast<i64>(i % 8); }
/// Returns whether element `i` of a family's Array is a kept pair, old or a replacement. Element 0 is one only in an
/// unchained family.
bool familyOld(size_t i) { return i % 3 == 0; }
/// Returns the index in `keep`, below `n`, of the pair that `buildFamily` uses for element `i` of the Array of family
/// `serial`, where `familyOld(i)` holds. `n` must not be 0.
size_t familyOldIndex(int64_t serial, size_t i, size_t n) {
    return (static_cast<size_t>(serial) * 7919 + i) % n;
}

/// Builds a family and replaces the contents of `parents` with the roots of its parents. Allocates, so it can collect.
///
/// A family is an Array of `len` references under `kFamilyParents` young pairs, each of the Array and the Int
/// `serial`. Every third element, from element 0, is one of the first `tuples` entries of `keep`, all of which must
/// be pairs. The others are eight young boxed Ints, `familyInt`. If `chained`, element 0 is `prev_array`, the
/// previous family's Array, instead of a pair, which gives a reference from one YLOS object to another. `prev_array`
/// must be a current reference or an embedded constant even if `chained` is false, because it is rooted either way. It
/// may be stale after the call.
///
/// Boxed Ints in an Array of references break a rule that the validators check on objects in the nursery, and in a
/// serial semi-space minor on YLOS objects too. So the Array must be large enough to be a YLOS object, over 8 KiB as
/// `scenario` sets up the heap, and families are for the region nursery.
void buildFamily(Allocator& a, int64_t serial, size_t len, bool chained, HPointer prev_array,
                 const std::vector<std::unique_ptr<Root>>& keep, size_t tuples,
                 std::vector<std::unique_ptr<Root>>& parents) {
    Root prev(a, prev_array);
    std::vector<std::unique_ptr<Root>> young;
    for (size_t j = 0; j < 8; ++j)
        young.push_back(std::make_unique<Root>(a, alloc::allocInt(familyInt(serial, j))));
    std::vector<HPointer> e(len);   // Nothing may collect between the fill and the Array: these are not roots.
    for (size_t i = 0; i < len; ++i) {
        if (i == 0 && chained) e[i] = prev.h;
        else if (familyOld(i)) e[i] = keep[familyOldIndex(serial, i, tuples)]->h;
        else e[i] = young[i % 8]->h;
    }
    Root arr(a, alloc::arrayFromPointers(e));
    parents.clear();
    for (int p = 0; p < kFamilyParents; ++p) {
        Root n(a, alloc::allocInt(serial));
        parents.push_back(std::make_unique<Root>(
            a, alloc::tuple2(alloc::boxed(arr.h), alloc::boxed(n.h), 0)));
    }
}

/// Returns the family parent that `r` holds, and fails the run if it is not a pair. The pointer is valid until the next
/// collection.
Tuple2* familyParent(Allocator& a, const Root& r) {
    void* o = a.resolve(r.h);
    if (!o || getHeader(o)->tag != Tag_Tuple2) fail("a family parent changed");
    return static_cast<Tuple2*>(o);
}

/// Returns the Array of `f`, taken from its first parent. `f` must have parents. The result is not rooted.
HPointer familyArray(Allocator& a, const Family& f) {
    return familyParent(a, *f.parents[0])->a.p;
}

/// Checks a family, and fails the run if anything differs. `f` must have parents.
///
/// Every parent must hold the same Array and the family's serial number, and the Array must have the right length. Each
/// young Int must have its value. An element taken from the kept pairs, or the previous family's Array, is only checked
/// to be a pair or an Array.
void checkFamily(Allocator& a, const Family& f) {
    void* arr = nullptr;
    for (const auto& r : f.parents) {
        Tuple2* t = familyParent(a, *r);
        void* x = a.resolve(t->a.p);
        if (arr == nullptr) arr = x;
        if (x == nullptr || x != arr) fail("a family's parents disagree on its Array");
        if (intOf(a, t->b.p) != f.serial) fail("a family parent changed");
    }
    const ElmArray* A = static_cast<const ElmArray*>(arr);
    if (A->header.tag != Tag_Array || A->length != f.len) fail("a family Array changed");
    for (size_t i = 0; i < f.len; ++i) {
        void* o = a.resolve(A->elements[i].p);
        if (o == nullptr) fail("a family element vanished");
        const uint32_t tag = getHeader(o)->tag;
        if (i == 0 && f.chained) {
            if (tag != Tag_Array) fail("a family's previous Array changed");
        } else if (familyOld(i)) {
            if (tag != Tag_Tuple2) fail("a family's old element changed");
        } else if (intOf(a, A->elements[i].p) != familyInt(f.serial, i)) {
            fail("a family's young element changed");
        }
    }
}

#if ECO_TLA_TRACE_ENABLED
/// Forks, and waits for the child, which exits at once. The fork's prepare handlers stop every running background
/// episode in this process. Fails the run if the fork fails or the child does not exit with status 0.
void forkNow() {
    const pid_t pid = fork();
    if (pid < 0) fail("fork");
    if (pid == 0) _exit(0);
    int st = 0;
    if (waitpid(pid, &st, 0) != pid || !WIFEXITED(st) || WEXITSTATUS(st) != 0) fail("fork child");
}
#endif

/// Runs one scenario on a freshly reset heap, checks it, and prints its counters.
///
/// `bg` is the number of background markers and `slices` the number of steps a mark cycle is spread over. `minor` is
/// the most workers that a minor may use; above 1 the nursery is eight times larger, to leave room for the buffers each
/// worker copies into. `regions` chooses the region nursery, with `collectors` threads for tenure jobs beside the
/// program, and the semi-space nursery if false; `collectors` and `age`, the promotion age, then have no effect. More
/// than one collector shares a tenure job only if the age is 1. The same `seed` makes the same allocations, but the
/// threads' timing varies.
///
/// Each step, in this order: allocates 300 young pairs of a short string and the step number, about one in 64 of which
/// replaces a kept value; does most of what `kn` asks for; asks for a mark cycle if one is due and none is running; and
/// runs a minor. A fork comes just before that minor. A `major_every` major comes just after it, and then the checks.
/// Other minors and cycles happen too, when the heap's own triggers call for them. Every ninth step also adds a large
/// string that is kept until a pair replaces it.
///
/// The process's first scenario fixes the size of the heap's reservation, so a later one can lower `max_heap_size` but
/// not raise it.
void scenario(unsigned bg, unsigned slices, uint64_t seed, unsigned minor = 1,
              bool regions = true, unsigned collectors = 1, unsigned age = 1,
              const Knobs& kn = Knobs{}) {
    HeapConfig cfg;
    cfg.alloc_buffer_size = 32 * 1024;
    cfg.nursery_block_count = minor > 1 ? 64 : 8;
    cfg.nursery_max_block_count = minor > 1 ? 64 : 8;
    cfg.gc_minor_threads = minor;
    cfg.minor_lab_bytes = 4096;
    cfg.minor_parallel_min_bytes = 0;
    cfg.initial_old_gen_size = 256 * 1024;
    cfg.max_heap_size = 512ULL << 20;
    cfg.large_object_threshold = 8 * 1024;
    cfg.decommit_on_oldgen_release = false;
    cfg.gc_thread_mode = 0;
    cfg.incremental_mark = true;
    cfg.incremental_mark_slices = slices;
    cfg.incremental_mark_min_slice_units = 64;
    cfg.gc_mark_threads = 2;
    cfg.conc_mark = 2;
    cfg.conc_mark_threads = bg;
    cfg.conc_mark_priority = 0;
    cfg.conc_mark_assist_lag = 1;
    cfg.nursery_regions = 0;
    if (regions) {
        cfg.nursery_regions = 1;
        cfg.tenure_mode = 2;
        cfg.tenure_collector_threads = collectors;
        cfg.tenure_help_threads = 0;
        cfg.promotion_age = age;
    }
    if (kn.finish_fraction > 0) cfg.incremental_mark_finish_fraction = kn.finish_fraction;
    if (kn.global_fraction > 0) cfg.major_gc_global_pressure_fraction = kn.global_fraction;
    if (kn.max_heap_mb > 0) cfg.max_heap_size = kn.max_heap_mb << 20;
    if (kn.pool) {
        // A released extent is discarded as early as the next pause end, so it can be taken for reuse while its discard
        // job is still outstanding. The commit-ahead window is small but not off, so that populate jobs can be posted
        // too.
        cfg.gc_thread_mode = 2;
        cfg.gc_helper_threads = 2;
        cfg.decommit_on_oldgen_release = true;
        cfg.decommit_delay_syncs = 0;
        cfg.decommit_delay_majors = 1;
        cfg.commit_ahead_bytes = 1 << 20;
    }
    // This has no effect on the families' Arrays: an object over 8 KiB, the largest size class, never goes to the
    // nursery, so they are YLOS objects in both nurseries.
    if (kn.ylos_every > 0 && !regions) cfg.large_ptr_nursery_max_size = 12 * 1024;
    cfg.validate();
    auto& a = Allocator::instance();
    a.initialize(cfg);
    AllocatorTestAccess::reset(a, &cfg);
    a.initThread();
    ThreadLocalHeap* h = AllocatorTestAccess::getThreadHeap(a);
    std::mt19937_64 rng(seed);
    // `want[k]` says what `keep[k]` holds. From 0 up it is an old pair, and this is its first Int. -1 is a large
    // string. -1000000 - s is a pair made in step s, with s as its second Int.
    std::vector<std::unique_ptr<Root>> keep;
    std::vector<i64> want;
    for (int i = 0; i < kn.old_pairs; ++i) {
        Root x(a, alloc::allocInt(i));
        Root y(a, alloc::allocInt(-i));
        HPointer t = alloc::tuple2(alloc::boxed(x.h), alloc::boxed(y.h), 0);
        if (i % 16 == 0) { keep.push_back(std::make_unique<Root>(a, t)); want.push_back(i); }
    }
    const size_t tuples = keep.size();   // These entries always hold pairs; the later ones can be strings.
    std::vector<Family> fams(kFamilyRing);
    std::mt19937_64 frng(seed * 7919 + 1);   // For the families only, so that they leave the other choices as they are.
    int64_t serial = 0;
    uint64_t fam_ylos = 0, fam_large = 0;
    // Each in turn is the target of one young pair (`x_slot`), and is dropped together with it one step later.
    std::vector<std::unique_ptr<Root>> doomed;
    if (kn.doom_every > 0)
        for (int i = 0; i < 4096; ++i)
            doomed.push_back(std::make_unique<Root>(
                a, alloc::tuple2(alloc::unboxedInt(i), alloc::unboxedInt(-i), 0x3)));
    std::unique_ptr<Root> lb_slot, x_slot;   // The dying string of `lb_every`, the young pair of `doom_every`.
    size_t doom_next = 0;
#if ECO_TLA_TRACE_ENABLED
    if (kn.trace != nullptr) {
        // The recording must not start in the middle of a cycle.
        while (OldGenSpaceTestAccess::cycleActive(h->getOldGen())) a.minorGC();
        char hdr[256];
        std::snprintf(hdr, sizeof hdr,
                      "{\"harness\":\"gc-heap-trace\",\"kind\":\"cycle\",\"scenario\":\"%s\","
                      "\"T\":%u,\"bg\":%u,\"minor\":%u,\"regions\":%s}",
                      kn.trace, slices, bg, minor, regions ? "true" : "false");
        tlatrace::begin(hdr, "minor,major,t0,t0end,launch,relaunch,step,reap,stop,pressure,join,"
                             "finish,assist,closing,handoff");
    }
#endif
    uint64_t cycles = 0;
    for (int step = 0; step < kn.steps; ++step) {
        for (int i = 0; i < 300; ++i) {
            const size_t len = 1 + rng() % 50;
            std::vector<u16> buf(len, static_cast<u16>('a' + i % 26));
            Root s(a, alloc::allocString(buf.data(), len));
            Root n(a, alloc::allocInt(step));
            HPointer t = alloc::tuple2(alloc::boxed(s.h), alloc::boxed(n.h), 0);
            if (rng() % 64 == 0) {
                const size_t k = rng() % keep.size();
                keep[k]->h = t;
                want[k] = -1000000 - step;
            }
        }
        // Each is dead at once. A minor that finds one dead during a cycle leaves its memory to the handoff.
        for (int i = 0; i < kn.churn_bodies; ++i) (void)a.allocLargeByteBuffer(nullptr, 60 * 1024);
        if (step % 9 == 0) {
            std::vector<u16> big(5000, 'L');
            keep.push_back(std::make_unique<Root>(a, alloc::allocString(big.data(), big.size())));
            want.push_back(-1);
        }
        // The last period's string, young pair and old pair die here, just before the major that can free them.
        if (kn.lb_every && step % kn.lb_every == 1) lb_slot.reset();
        if (kn.doom_every && step % kn.doom_every == 1) {
            x_slot.reset();
            if (doom_next) doomed[doom_next - 1].reset();
        }
        if (kn.idle_major_every && step % kn.idle_major_every == kn.idle_major_at) a.majorGC();
        if (kn.ylos_every > 0 && step % kn.ylos_every == 0) {
            ++serial;
            const bool large = frng() % 8 == 0;
            const size_t len = kn.ylos_len ? kn.ylos_len
                             : large ? 4100 + frng() % 1900    // Over 32 KiB: a large block of its own.
                                     : 1030 + frng() % 2600;   // 8 to 29 KiB: part of a block for large objects.
            Family& prev = fams[static_cast<size_t>(serial - 1) % kFamilyRing];
            const bool chained = serial % 4 != 0 && !prev.parents.empty();
            // Not rooted here. `buildFamily` roots it before it allocates.
            const HPointer pa = chained ? familyArray(a, prev) : alloc::unit();
            Family& f = fams[static_cast<size_t>(serial) % kFamilyRing];
            f.parents.clear();
            buildFamily(a, serial, len, chained, pa, keep, tuples, f.parents);
            f.serial = serial;
            f.len = len;
            f.chained = chained;
            if (large) ++fam_large;
            if (h->getOldGen().isYoungLarge(a.resolve(familyArray(a, f)))) ++fam_ylos;
        }
        // After the next step's major has freed the string's body, a new family's Array may be given its address.
        if (kn.lb_every && step % kn.lb_every == 0) {
            std::vector<u16> lb(4 * kn.ylos_len + 4, u'l');
            lb_slot = std::make_unique<Root>(a, alloc::allocString(lb.data(), lb.size()));
        }
        // By step 8 the doomed pairs are old and no longer move, so the word read here cannot go stale in `allocInt`.
        if (kn.doom_every && step >= 8 && step % kn.doom_every == 0 && doom_next < doomed.size())
            x_slot = std::make_unique<Root>(
                a, alloc::tuple2(alloc::boxed(doomed[doom_next++]->h), alloc::boxed(alloc::allocInt(step)), 0));
        if (step % kn.cycle_every == kn.cycle_at && !OldGenSpaceTestAccess::cycleActive(h->getOldGen())) {
            h->test_force_major_trigger_ = true;
            ++cycles;
        }
        gc::GCBackgroundGang* held = nullptr;   // The markers to refuse launches of during this minor, if any.
#if ECO_TLA_TRACE_ENABLED
        if (kn.fork_every > 0 && step % kn.fork_every == kn.fork_at &&
            OldGenSpaceTestAccess::cycleActive(h->getOldGen())) {
            forkNow();
            if (kn.refuse) held = OldGenSpaceTestAccess::bgGang(h->getOldGen());   // Refuses any launch after a fork.
        }
        if (kn.refuse && h->test_force_major_trigger_ && cycles % 2 == 0)
            held = OldGenSpaceTestAccess::bgGang(h->getOldGen());   // Refuses the launch at t0. Null before any launch.
#endif
        if (held != nullptr) held->setForkHoldForTesting(true);
        a.minorGC();
        if (held != nullptr) held->setForkHoldForTesting(false);
#if ECO_TLA_TRACE_ENABLED
        if (kn.major_every > 0 && step % kn.major_every == kn.major_at &&
            OldGenSpaceTestAccess::cycleActive(h->getOldGen())) {
            a.majorGC();
        }
#endif
        // This step's family, which may lie where the dead string's body was, soon after a minor first visits it.
        if (kn.lb_every && step % kn.lb_every == 1 && kn.ylos_every > 0) {
            const Family& f = fams[static_cast<size_t>(serial) % kFamilyRing];
            if (!f.parents.empty()) checkFamily(a, f);
        }
        if (step % kn.verify_every == 0) {
            for (size_t k = 0; k < keep.size(); ++k) {
                void* o = a.resolve(keep[k]->h);
                if (!o) fail("a rooted value vanished");
                if (want[k] >= 0) {
                    Tuple2* t = static_cast<Tuple2*>(o);
                    if (intOf(a, t->a.p) != want[k]) fail("a rooted value changed");
                } else if (want[k] <= -1000000) {
                    Tuple2* t = static_cast<Tuple2*>(o);
                    if (intOf(a, t->b.p) != -(want[k] + 1000000)) fail("a replaced value changed");
                }
            }
            for (const Family& f : fams)
                if (!f.parents.empty()) checkFamily(a, f);
        }
    }
    while (OldGenSpaceTestAccess::cycleActive(h->getOldGen())) a.minorGC();
#if ECO_TLA_TRACE_ENABLED
    if (kn.trace != nullptr && !tlatrace::end(nullptr)) fail("writing the trace");
#endif
    const ConcMarkStats& cm = h->getOldGen().getStats().cm;
    if (regions) {
        const RegionTenureStats& rg = h->getNursery().getStats().rg;
        std::printf("region scenario collectors=%u age=%u: minors %llu, tenured %llu, late %llu, par runs %llu, "
                    "marked %llu, zapped %llu\n",
                    collectors, age, (unsigned long long)rg.minors, (unsigned long long)rg.tenured,
                    (unsigned long long)rg.late, (unsigned long long)rg.par_runs,
                    (unsigned long long)rg.age_marked, (unsigned long long)rg.zapped);
    }
    std::printf("heap scenario B=%u T=%u minor=%u: %llu forced cycles ok (episodes %llu, refused %llu, bg units %llu, "
                "assists %llu, closings with work %llu, early done %llu, parallel minors %llu)\n", bg, slices, minor,
                (unsigned long long)cycles, (unsigned long long)cm.episodes_launched,
                (unsigned long long)cm.episodes_refused,
                (unsigned long long)cm.bg_units, (unsigned long long)cm.assists,
                (unsigned long long)cm.closings_with_work, (unsigned long long)cm.done_k_hist[0],
                (unsigned long long)h->getNursery().getStats().pmin.minors_parallel);
    if (kn.ylos_every > 0) {
        for (const Family& f : fams)
            if (!f.parents.empty()) checkFamily(a, f);
        const LargePtrStats& lh = h->getStats().lp;
        const LargePtrStats& ln = h->getNursery().getStats().lp;
        const LargePtrStats& lo = h->getOldGen().getStats().lp;
        std::printf("  ylos: %lld families (%llu YLOS at birth, %llu large blocks); large allocs: nursery %llu, "
                    "YLOS %llu; reach calls %llu, scans %llu; promoted in place %llu, freed at a minor %llu, "
                    "retired at a major %llu\n",
                    (long long)serial, (unsigned long long)fam_ylos, (unsigned long long)fam_large,
                    (unsigned long long)lh.nursery_allocs, (unsigned long long)lh.ylos_allocs,
                    (unsigned long long)ln.ylos_reach_calls, (unsigned long long)ln.ylos_scans,
                    (unsigned long long)lo.ylos_promoted_in_place, (unsigned long long)lo.ylos_freed_minor,
                    (unsigned long long)lo.ylos_retired_major);
    }
    if (kn.pool && a.pageWork() != nullptr) {
        const gc::PageWorkCounters& pc = a.pageWork()->counters();
        const gc::GCHelperPool::Stats& ps = gc::GCHelperPool::instance().stats();
        std::printf("  pool: released %llu extents, discard jobs %llu (%llu extents), cancelled %llu, "
                    "populate jobs %llu (supported %d), waits: reuse %llu, release %llu, slot %llu; "
                    "process pool: posts %llu, stalls %llu (outside a pause %llu)\n",
                    (unsigned long long)pc.released_extents, (unsigned long long)pc.discard_jobs,
                    (unsigned long long)pc.discard_posted_extents, (unsigned long long)pc.cancelled_extents,
                    (unsigned long long)pc.populate_jobs, pc.populate_supported ? 1 : 0,
                    (unsigned long long)pc.reuse_waits, (unsigned long long)pc.release_waits,
                    (unsigned long long)pc.slot_full_waits, (unsigned long long)ps.posts.load(),
                    (unsigned long long)ps.stall_count.load(), (unsigned long long)ps.stall_outside_pause.load());
        // How blocks were acquired by requests that may not wait for an outstanding discard job.
        std::printf("  nowait: pending reuses %llu KiB, skipped %llu extents, fresh %llu KiB, cap fallbacks %llu; "
                    "process pool stall_max %.1f ms; old-gen hiwater %llu KiB\n",
                    (unsigned long long)(pc.nowait_pending_reuse_bytes >> 10),
                    (unsigned long long)pc.nowait_skipped_extents,
                    (unsigned long long)(pc.nowait_fresh_bytes >> 10),
                    (unsigned long long)pc.nowait_fallback_waits, ps.stall_max_ns.load() / 1e6,
                    (unsigned long long)(a.getOldGenCommitHighWaterBytes() >> 10));
    }
}
#if ECO_TLA_TRACE_ENABLED
/// A named scenario of the trace build: the arguments it passes to `scenario`. The seed, the number of tenure
/// collectors and the promotion age are the same for all.
struct TraceScenario {
    const char* name;   ///< The name given on the command line. A string constant.
    unsigned bg, slices, minor;
    bool regions;
    Knobs kn;
};
/// Returns the knobs the trace scenarios start from: shorter than the TSan scenarios, with a cycle due every 20
/// steps, a fork `fork_at` steps after each of those and an explicit major at steps whose remainder by 60 is
/// `major_at`.
///
/// The fork and the major happen only if a cycle is running at that step. The fork then stops any background markers
/// still at work, and the major finishes the cycle at once.
Knobs traceKnobs(int fork_at, int major_at) {
    Knobs k;
    k.steps = 200;
    k.cycle_every = 20;
    k.old_pairs = 60000;
    k.fork_every = 20;
    k.fork_at = fork_at;
    k.major_every = 60;
    k.major_at = major_at;
    return k;
}
/// Returns knobs for a heap so small that the old generation comes near its cap, which starts cycles on its own account
/// and can make a running one finish early.
Knobs pressureKnobs() {
    Knobs k = traceKnobs(3, 37);
    k.max_heap_mb = 20;   // Chosen so that some cycles, but not all, finish early.
    k.global_fraction = 0.4f;
    k.finish_fraction = 0.7;
    return k;
}
/// Returns knobs that drop large bodies quickly on a heap with plenty of room, so that cycles finish early because of
/// the frees they have put off and not because the old generation is nearly full. Both kinds of early finish are
/// recorded as the same event, `pressure`.
Knobs deferredKnobs() {
    Knobs k = traceKnobs(3, 37);
    k.churn_bodies = 16;
    return k;
}
/// Returns knobs under which some launches of the background markers are refused, both at t0 and after a fork, as
/// `Knobs::refuse` describes.
Knobs refuseKnobs() {
    Knobs k = traceKnobs(2, 23);
    k.refuse = true;
    return k;
}
/// The scenarios that `gc-heap-trace cycle` can run. The name says what sets each apart; all but `region-b2` use the
/// semi-space nursery.
const TraceScenario kTraceScenarios[] = {
    {"legacy-b2", 2, 4, 1, false, traceKnobs(2, 23)},
    {"legacy-b4-t8", 4, 8, 1, false, traceKnobs(1, 25)},
    {"parminor-b2", 2, 4, 4, false, traceKnobs(3, 41)},
    {"region-b2", 2, 4, 4, true, traceKnobs(2, 43)},
    {"pressure-b2", 2, 8, 1, false, pressureKnobs()},
    {"deferred-b2", 2, 8, 1, false, deferredKnobs()},
    {"refuse-b2", 2, 4, 1, false, refuseKnobs()},
};

/// Runs the arm of the trace build that `argv` names, and returns the exit status: 2, after a usage message, if it
/// names none. A failed check exits at once with status 1.
///
/// `cycle` writes its recording to the file named by `ECO_TLA_TRACE_OUT`, and nowhere if that is unset.
int traceMain(int argc, char** argv) {
    tlatrace::nameThread("mut", -1);
    if (argc >= 3 && std::strcmp(argv[1], "cycle") == 0) {
        for (const TraceScenario& s : kTraceScenarios) {
            if (std::strcmp(s.name, argv[2]) != 0) continue;
            Knobs kn = s.kn;
            kn.trace = s.name;
            scenario(s.bg, s.slices, 11, s.minor, s.regions, 1, 1, kn);
            std::printf("heap_driver trace %s PASS\n", s.name);
            return 0;
        }
    }
    if (argc >= 2 && std::strcmp(argv[1], "tiny") == 0) return tinyGraphMain(argc - 1, argv + 1);
    if (argc >= 2 && std::strcmp(argv[1], "promo") == 0) return promoTraceMain(argc - 1, argv + 1);
    if (argc >= 2 && std::strcmp(argv[1], "tenure") == 0) return tinyTenureMain(argc - 1, argv + 1);
    std::fprintf(stderr, "usage: gc-heap-trace cycle <name> | tiny <seed> ... | tenure <seed> ...\n  cycle scenarios:");
    for (const TraceScenario& s : kTraceScenarios) std::fprintf(stderr, " %s", s.name);
    std::fprintf(stderr, "\n");
    return 2;
}
#endif
}  // namespace

#if ECO_TLA_TRACE_ENABLED
/// Runs the trace build, as `traceMain` describes.
int main(int argc, char** argv) { return traceMain(argc, argv); }
#else
/// Runs the `promo` arm (promo_sweep.cpp): parallel promotion while a lazy sweep is pending. `argv[0]` is the arm's
/// name. Returns the exit status.
int promoSweepMain(int argc, char** argv);
/// Runs the `ylos-sweep` arm (ylos_sweep.cpp): parallel minors of a semi-space nursery that sweep on demand while they
/// age young large objects. `argv[0]` is the arm's name. Returns the exit status.
int ylosSweepMain(int argc, char** argv);
/// Runs one of `det-cr014-live`, `det-cr001` and `det-cr002` (promo_sweep.cpp), named by `argv[0]`. Each puts two
/// threads into one particular pair of accesses to the old generation's state. Returns 0, 3 if the pair was not
/// reached, or 2 for another name.
int promoDetMain(int argc, char** argv);
/// Runs `det-cr019` (ylos_sweep.cpp), which was made to have one thread sweep over a young large object while another
/// promotes it. Such objects now lie in blocks that are not swept, so it says that this cannot happen and returns 0, or
/// 3 if its setup fails.
int ylosDetMain(int argc, char** argv);
/// Runs `cr012` (cr012_two_heap.cpp), in which two mutators share one allocator, a use that has to be opted into.
/// `argv[1]` is the case, `a` or `e`. Returns 0, 3 if the case was not reached, or 2 for another case.
int cr012Main(int argc, char** argv);
namespace {
/// The arguments of one entry of `kDefaultList`, as `scenario` takes them.
struct ListEntry {
    unsigned bg, slices;
    uint64_t seed;
    unsigned minor;
    bool regions;
    unsigned collectors, age;
};
/// The first nine scenarios of the default run, for `armMain`. `main` writes them out again, so the two must be kept
/// alike by hand.
const ListEntry kDefaultList[] = {
    {2, 4, 1, 1, true, 1, 1}, {4, 16, 2, 1, true, 1, 1}, {3, 8, 3, 1, true, 1, 1},
    {2, 4, 4, 4, true, 1, 1}, {4, 16, 5, 3, true, 1, 1},
    {2, 4, 6, 4, true, 1, 1},  {2, 4, 7, 4, true, 4, 1},
    {2, 4, 8, 4, true, 1, 2},  {2, 4, 9, 4, true, 1, 3},
};
/// Runs `gc-heap-tsan pool|ylos [jitter_us [first [count]]]` and returns 0. A failed check exits with status 1.
///
/// It runs the entries of `kDefaultList` from index `first`, at most `count` of them, by default all, with a new family
/// every second step. `pool` also turns the helper pool on; the families' Arrays, once promoted and dead, give a major
/// blocks to release and so the pool pages to discard. If the range holds no entry it still prints PASS.
///
/// A `jitter_us` other than 0 sets `ECO_GC_HELPER_JITTER_US`, which makes the collector's threads sleep for a random
/// time up to that many microseconds before their work, to vary the timing. The allocator reads it when it is first
/// initialised. With 0 the variable is left as it was.
int armMain(int argc, char** argv) {
    const bool pool = std::strcmp(argv[1], "pool") == 0;
    if (argc > 2 && std::strcmp(argv[2], "0") != 0) setenv("ECO_GC_HELPER_JITTER_US", argv[2], 1);
    const size_t n = sizeof kDefaultList / sizeof kDefaultList[0];
    const size_t first = argc > 3 ? std::strtoull(argv[3], nullptr, 10) : 0;
    const size_t count = argc > 4 ? std::strtoull(argv[4], nullptr, 10) : n;
    Knobs kn;
    kn.pool = pool;
    kn.ylos_every = 2;
    for (size_t k = first; k < n && k < first + count; ++k) {
        const ListEntry& e = kDefaultList[k];
        scenario(e.bg, e.slices, e.seed, e.minor, e.regions, e.collectors, e.age, kn);
    }
    std::printf("heap_driver %s PASS\n", argv[1]);
    return 0;
}
/// Runs `gc-heap-tsan lbaba [jitter_us [seed0]]` and returns 0. A failed check exits with status 1.
///
/// The sixteen scenarios look for two faults in which the collector trusts an address after its object has died:
///
///   - A minor notes the bodies of the large strings that its survivors hold, by address. If the string dies, an
///     explicit major frees the body, and a new young large Array gets the address, the note must not make the next
///     minor take the Array for one already visited, or its young elements would be lost. The family check would show
///     that.
///   - A young pair dies while it refers to an old pair that also dies, and an explicit major frees the old one. The
///     snapshot of the next mark cycle visits the young objects still in the nursery and must not follow the dead one's
///     reference. The validators would show that.
///
/// So in every third step a large string and, from step 9 on, such a pair are made, and in the next they are dropped, a
/// major runs, a new family is built and its first minor is followed by a check. A cycle is due every two to four
/// steps, and is forced if none is running, after the major when both fall in one step. The runs cover promotion ages 1
/// and 2, one to four background markers and two Array lengths. At 4500 elements the string's body and the Array each
/// take a large block of their own. At 1600 they are placed in separate sets of shared blocks, so the Array can get the
/// body's address only if the whole block is given back in between. Nothing checks that an address was reused.
///
/// `jitter_us` is as for `armMain`. The runs are seeded from `seed0`, 1 by default, upwards.
int lbabaMain(int argc, char** argv) {
    if (argc > 2 && std::strcmp(argv[2], "0") != 0) setenv("ECO_GC_HELPER_JITTER_US", argv[2], 1);
    const uint64_t seed0 = argc > 3 ? std::strtoull(argv[3], nullptr, 10) : 1;
    uint64_t n = 0;
    for (unsigned age : {1u, 2u}) {
        for (unsigned bg = 1; bg <= 4; ++bg) {
            for (size_t len : {size_t{1600}, size_t{4500}}) {
                Knobs kn;
                kn.steps = 600;
                kn.old_pairs = 20000;
                kn.cycle_every = 2 + static_cast<int>(n % 3);
                kn.cycle_at = 1 % kn.cycle_every;
                kn.idle_major_every = 3;
                kn.idle_major_at = 1;
                kn.lb_every = kn.doom_every = 3;
                kn.ylos_every = 1;
                kn.ylos_len = len;
                kn.verify_every = 3;
                std::printf("lbaba run %llu: age %u, B %u, ylos_len %zu\n", (unsigned long long)n, age, bg, len);
                std::fflush(stdout);
                scenario(bg, 4, seed0 + n++, /*minor=*/1, /*regions=*/true, 1, age, kn);
            }
        }
    }
    std::printf("heap_driver lbaba PASS\n");
    return 0;
}
}  // namespace
/// Runs the arm that the first argument names, or the default run if it names none, and returns the exit status. The
/// file comment lists the arms. A misspelt name therefore starts the default run, unless it begins with `det-cr0`.
int main(int argc, char** argv) {
    // promo [seed [rounds [workers [jitter_us [exact [sweep_bytes [tail]]]]]]]
    if (argc >= 2 && std::strcmp(argv[1], "promo") == 0) return promoSweepMain(argc - 1, argv + 1);
    if (argc >= 2 && (std::strcmp(argv[1], "pool") == 0 || std::strcmp(argv[1], "ylos") == 0))
        return armMain(argc, argv);
    if (argc >= 2 && std::strcmp(argv[1], "lbaba") == 0) return lbabaMain(argc, argv);
    // ylos-sweep [seed [rounds [workers [jitter_us [age [sweep_bytes]]]]]]
    if (argc >= 2 && std::strcmp(argv[1], "ylos-sweep") == 0) return ylosSweepMain(argc - 1, argv + 1);
    // det-cr014-live, det-cr001 {rf|wf} {inloop|tail}, det-cr002, det-cr019 {t1first|t2first}, cr012 {a|e}. These
    // return 0 or 3; a TSan report replaces the exit status with TSan's own. The second test catches every other
    // det-cr0 name.
    if (argc >= 2 && std::strcmp(argv[1], "det-cr019") == 0) return ylosDetMain(argc - 1, argv + 1);
    if (argc >= 2 && std::strncmp(argv[1], "det-cr0", 7) == 0) return promoDetMain(argc - 1, argv + 1);
    if (argc >= 2 && std::strcmp(argv[1], "cr012") == 0) return cr012Main(argc - 1, argv + 1);
    // Serial minors.
    scenario(2, 4, 1);
    scenario(4, 16, 2);
    scenario(3, 8, 3);
    // Minors that may use several workers.
    scenario(2, 4, 4, 4);
    scenario(4, 16, 5, 3);
    // The same with other seeds, then with four tenure collectors, which can share a tenure job.
    scenario(2, 4, 6, 4, /*regions=*/true, /*collectors=*/1);
    scenario(2, 4, 7, 4, /*regions=*/true, /*collectors=*/4);
    // Objects that survive two or three minors before they are promoted, so that a tenure job also marks the ones that
    // stay in the nursery, and the merge clears those found dead.
    scenario(2, 4, 8, 4, /*regions=*/true, /*collectors=*/1, /*age=*/2);
    scenario(2, 4, 9, 4, /*regions=*/true, /*collectors=*/1, /*age=*/3);
    // The helper pool and the families together.
    Knobs pool_ylos;
    pool_ylos.pool = true;
    pool_ylos.ylos_every = 2;
    scenario(2, 4, 10, 4, /*regions=*/true, 1, 1, pool_ylos);
    scenario(2, 4, 11, 4, /*regions=*/true, 1, 1, pool_ylos);
    // The only part of the default run on the semi-space nursery.
    {
        char a0[] = "ylos-sweep";
        char* av[] = {a0, nullptr};
        if (const int rc = ylosSweepMain(1, av)) return rc;
    }
    std::printf("heap_driver PASS\n");
    return 0;
}
#endif
