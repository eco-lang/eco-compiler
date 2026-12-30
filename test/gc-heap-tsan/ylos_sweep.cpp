// Two arms of `gc-heap-tsan` for one data race on the header of a young large object. The race is between two workers
// of a parallel minor collection. One ages or promotes the object, writing its header under the lock for young large
// objects (`ylos_mu_`). The other, in need of a cell, runs a slice of the lazy sweep under the promotion lock
// (`promo_mu_`), and the sweep reads an object's header to step over it. Neither lock covers both accesses.
//
// A young large object (YLOS, below) is one that is placed in old-generation address space while it is still young,
// because it is large. It ages like a nursery object but never moves.
//
// Neither arm reaches that race in the present runtime. Every young large object made here gets a cell in a
// large-object-space (LOS) block, and the lazy sweep walks no such block. Both header accesses are also relaxed atomic
// ones, which ThreadSanitizer (TSan) does not report as a race with each other. So a clean run is not evidence about
// the race. What the arms still do is run the collector on this shape of heap, under TSan and with heap validation on.
//
//   gc-heap-tsan ylos-sweep [seed [rounds [workers [jitter_us [age [sweep_bytes]]]]]]
//   gc-heap-tsan det-cr019 {t1first|t2first}
//
// `ylos-sweep` is random, and is also the last scenario of the default run, with its default arguments. `det-cr019`
// orders two threads by hand, and is described above `ylosDetMain`. Both use the heap that `ylosConfig` describes.
//
// The values `ylos-sweep` works on:
//   - The population: 256 small old leaves, kept for the whole run.
//   - Trees: Tuple2 nodes over random leaves, three or four levels deep. Only a tree's root is rooted, so the workers
//     find the rest of it through the root and can share the work.
//   - Families: an Array of 2,096 to 4,008 bytes, always a YLOS, whose elements are population leaves and eight young
//     `Just n` values. Eight Tuple2 parents refer to it, joined by a Tuple2 tree under one root.
//
// Each round:
//   (1) finishes the last round's sweep, drops its families and trees, and runs `age` minors with a new batch of trees
//       before each, so that the first minor after the major already promotes trees;
//   (2) builds 24 families;
//   (3) runs a stop-the-world major, which marks the Arrays and leaves a lazy sweep pending unless its own first slice
//       finishes the sweep;
//   (4) runs six minors, with a new batch of trees before each. A worker that finds no free cell for a promotion
//       sweeps, if a sweep is pending. The first `age` of these minors age the Arrays and the next one promotes them.
//
// What `ylos-sweep` checks, after each minor of step (4):
//   - every tree still has its depth and its Tuple2 nodes, and each leaf passes `leafOk`;
//   - a family's parents all refer to one Array, which has its tag and length, and each parent keeps its number;
//   - an Array's young elements are the exact values they were built with, and its old ones pass `leafOk`;
//   - every population leaf passes `leafOk`.
// A failed check prints a message and exits with 1. A TSan report makes the exit code 66.
//
// Among what is not tested: which leaf a slot holds, since `leafOk` accepts any well-formed one, and the contents of
// String leaves. The summary line counts the young Arrays that lay ahead of the sweep at a minor's start, and those the
// sweep passed during that minor, which is what the race needs. Nothing checks these counts, and both are 0 while the
// Arrays are in LOS blocks.
#include "Allocator.hpp"
#include "HeapHelpers.hpp"
#include "OldGenSpace.hpp"
#include "ThreadLocalHeap.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <random>
#include <vector>

using namespace Elm;

namespace {

/// Prints `w` and the number `v` to stderr as a failure of the `ylos-sweep` arm, and exits with 1.
[[noreturn]] void failY(const char* w, long long v = -1) {
    std::fprintf(stderr, "ylos_sweep FAIL: %s %lld\n", w, v);
    std::exit(1);
}

/// A registered root holding one heap word, `h`, from construction until destruction.
///
/// The collector updates `h` when the value moves. The allocator must outlive the root. A `YRoot` must not be copied,
/// which nothing prevents: it is the address of its own `h` that is registered, and a copy's would not be.
struct YRoot {
    Allocator& a;
    HPointer h;
    YRoot(Allocator& al, HPointer v) : a(al), h(v) { a.getRootSet().addRoot(&h); }
    ~YRoot() { a.getRootSet().removeRoot(&h); }
};

/// An offset added to the Int in each `Just` built here and to the first Int of each tuple leaf, so that a check can
/// tell them from stray small ones.
constexpr int64_t kTag = 0x7110000;

/// Returns `Just v`, with `v` held raw in its field. A GC point.
///
/// The Arrays refer to these values from boxed slots, where an Int in a heap object of its own is not allowed.
HPointer justInt(i64 v) { return alloc::custom1(0, alloc::unboxedInt(v), 1); }
/// Returns whether `o`, which must not be null, is a `Just` holding a raw Int, and sets `v` to that Int if it is.
/// Otherwise `v` is unchanged.
bool justIntValue(const void* o, i64& v) {
    const Custom* c = static_cast<const Custom*>(o);
    if (c->header.tag != Tag_Custom || c->header.size != 1 || c->ctor != 0 || (c->unboxed & 0x3) != 1) return false;
    v = c->values[0].i;
    return true;
}

/// Returns a new small leaf made from `id`: for `kind` 0 a `Just`, for 1 a Tuple2 and for 2 a Tuple3, all of raw Ints,
/// and for any other a String of 1 to 13 equal letters. `id` must not be negative. A GC point.
HPointer leaf(int kind, int64_t id) {
    switch (kind) {
        case 0: return justInt(kTag + id);
        case 1: return alloc::tuple2(alloc::unboxedInt(kTag + id), alloc::unboxedInt(id), 0x5);
        case 2: return alloc::tuple3(alloc::unboxedInt(kTag + id), alloc::unboxedInt(id),
                                     alloc::unboxedInt(-id), 0x15);
        default: {
            const size_t len = 1 + static_cast<size_t>(id % 13);
            std::vector<u16> buf(len, static_cast<u16>('a' + id % 26));
            return alloc::allocString(buf.data(), len);
        }
    }
}

/// Returns whether `o`, which must not be null, is a value that `leaf` could have made, as far as it is checked.
///
/// The fields of a tuple must agree with each other, and the number in a `Just` must be at least `kTag`. Any String
/// passes. It does not tell which leaf `o` is.
bool leafOk(void* o) {
    const Header* h = getHeader(o);
    switch (h->tag) {
        case Tag_Custom: {
            i64 v = 0;
            return justIntValue(o, v) && v >= kTag;
        }
        case Tag_Tuple2: return static_cast<Tuple2*>(o)->a.i == kTag + static_cast<Tuple2*>(o)->b.i;
        case Tag_Tuple3: {
            const Tuple3* t = static_cast<Tuple3*>(o);
            return t->a.i == kTag + t->b.i && t->c.i == -t->b.i;
        }
        case Tag_String: return true;
        default: return false;
    }
}

/// Returns a new full binary tree of Tuple2 nodes, `depth` levels of them, over leaves of random kinds. Each leaf takes
/// the next id from `next`. The result is not rooted. A GC point.
HPointer tree(int depth, int64_t& next, std::mt19937_64& rng) {
    if (depth == 0) return leaf(static_cast<int>(rng() % 4), next++);
    HPointer l = tree(depth - 1, next, rng);
    YRoot keep_l(Allocator::instance(), l);
    HPointer r = tree(depth - 1, next, rng);
    return alloc::tuple2(alloc::boxed(keep_l.h), alloc::boxed(r), 0);
}

/// Fails the run unless `p` is a tree as `tree` builds with this `depth`, each of whose leaves passes `leafOk`.
void checkTree(Allocator& a, HPointer p, int depth) {
    void* o = a.resolve(p);
    if (!o) failY("a tree node vanished", depth);
    if (depth > 0) {
        if (getHeader(o)->tag != Tag_Tuple2) failY("a tree node changed", depth);
        checkTree(a, static_cast<Tuple2*>(o)->a.p, depth - 1);
        checkTree(a, static_cast<Tuple2*>(o)->b.p, depth - 1);
    } else if (!leafOk(o)) {
        failY("a tree leaf changed", getHeader(o)->tag);
    }
}

/// The levels of Tuple2 nodes above a family's parents, its root included.
constexpr int kDepth = 3;
/// The number of parents that refer to a family's Array.
constexpr int kParents = 1 << kDepth;

/// One family: a rooted tree of Tuple2 parents that all refer to the same Array.
struct Fam {
    std::unique_ptr<YRoot> root;
    int64_t serial = 0;   ///< The family's number, from which the values in it are made.
    size_t len = 0;       ///< The length of its Array, in elements.
    int age = 0;          ///< Not used.
};

/// Returns the number in the young value at index `i` of the Array of family `serial`. It repeats every eight indexes.
i64 famInt(int64_t serial, size_t i) { return kTag + serial * 16 + static_cast<i64>(i % 8); }

/// Builds family `serial` with an Array of `len` elements, and returns its root, which is not rooted. A GC point.
///
/// Every third element, from index 0, is a leaf of `olds`, which must not be empty. Each other element, at index `i`,
/// is number `i % 8`, counted from 0, of the family's own eight young `Just` values.
HPointer buildFam(Allocator& a, int64_t serial, size_t len, const std::vector<std::unique_ptr<YRoot>>& olds) {
    std::vector<std::unique_ptr<YRoot>> young;
    for (size_t j = 0; j < 8; ++j) young.push_back(std::make_unique<YRoot>(a, justInt(famInt(serial, j))));
    std::vector<HPointer> e(len);   // not rooted: no GC point may come between the fill and the Array
    for (size_t i = 0; i < len; ++i)
        e[i] = (i % 3 == 0) ? olds[(static_cast<size_t>(serial) * 7919 + i) % olds.size()]->h : young[i % 8]->h;
    YRoot arr(a, alloc::arrayFromPointers(e));
    std::vector<std::unique_ptr<YRoot>> level;
    for (int p = 0; p < kParents; ++p) {
        YRoot n(a, justInt(kTag + serial));
        level.push_back(std::make_unique<YRoot>(a, alloc::tuple2(alloc::boxed(arr.h), alloc::boxed(n.h), 0)));
    }
    while (level.size() > 1) {
        std::vector<std::unique_ptr<YRoot>> up;
        for (size_t k = 0; k + 1 < level.size(); k += 2)
            up.push_back(std::make_unique<YRoot>(
                a, alloc::tuple2(alloc::boxed(level[k]->h), alloc::boxed(level[k + 1]->h), 0)));
        level.swap(up);
    }
    return level[0]->h;
}

/// Appends to `out` the Tuple2 parents of the family tree `p`, which has `depth` levels above them. Fails the run if a
/// node on the way is not a Tuple2. The pointers are good until the next collection.
void famParents(Allocator& a, HPointer p, int depth, std::vector<Tuple2*>& out) {
    void* o = a.resolve(p);
    if (!o || getHeader(o)->tag != Tag_Tuple2) failY("a family node changed", depth);
    Tuple2* t = static_cast<Tuple2*>(o);
    if (depth == 0) { out.push_back(t); return; }
    famParents(a, t->a.p, depth - 1, out);
    famParents(a, t->b.p, depth - 1, out);
}

/// Returns the address of the Array of `f`, after checking that all its parents refer to it.
///
/// If `full`, also checks each parent's number, the Array's tag and length, and its elements: the young ones exactly,
/// the old ones with `leafOk`. A failed check ends the run. The address is good while the family is reachable if the
/// Array is a YLOS, which does not move, and otherwise until the next collection.
void* famArray(Allocator& a, const Fam& f, bool full) {
    std::vector<Tuple2*> ps;
    famParents(a, f.root->h, kDepth, ps);
    void* arr = nullptr;
    for (Tuple2* t : ps) {
        void* x = a.resolve(t->a.p);
        if (arr == nullptr) arr = x;
        if (x == nullptr || x != arr) failY("a family's parents disagree", f.serial);
        i64 v = 0;
        if (full && (!justIntValue(a.resolve(t->b.p), v) || v != kTag + f.serial))
            failY("a family parent changed", f.serial);
    }
    if (!full) return arr;
    const ElmArray* A = static_cast<const ElmArray*>(arr);
    if (A->header.tag != Tag_Array || A->length != f.len) failY("a family Array changed", f.serial);
    for (size_t i = 0; i < f.len; ++i) {
        void* o = a.resolve(A->elements[i].p);
        if (o == nullptr) failY("a family element vanished", f.serial);
        if (i % 3 == 0) {
            if (!leafOk(o)) failY("a family's old element changed", f.serial);
        } else {
            i64 v = 0;
            if (!justIntValue(o, v) || v != famInt(f.serial, i)) failY("a family's young element changed", f.serial);
        }
    }
    return arr;
}

/// Returns the heap both arms use, with `workers` minor-collection threads (0 lets the runtime choose), promotion age
/// `age` and lazy-sweep slices of `sweep_bytes` bytes.
///
/// Its blocks are small, so that a sweep has several to walk. Every Array of a family is a YLOS. A parallel minor
/// sweeps nothing before it starts to copy, and while a sweep is pending a worker sweeps before it takes a new block,
/// so the sweeping done in such a minor falls to its workers.
HeapConfig ylosConfig(unsigned workers, unsigned age, size_t sweep_bytes) {
    HeapConfig cfg;
    cfg.alloc_buffer_size = 4096;
    cfg.large_object_threshold = 2048;         // also the largest size class
    cfg.large_ptr_nursery_divisor = 0;         // no large object goes to the nursery
    cfg.nursery_block_count = 64;              // 128 KiB in each semi-space
    cfg.nursery_max_block_count = 64;
    cfg.gc_minor_threads = workers;
    cfg.minor_lab_bytes = 4096;
    cfg.minor_parallel_min_bytes = 0;          // no minor is too small to be parallel
    cfg.initial_old_gen_size = 64 * 1024;       // a low floor, so that dead blocks can be released
    cfg.max_heap_size = 64ULL << 20;
    cfg.decommit_on_oldgen_release = false;
    cfg.gc_thread_mode = 0;
    cfg.incremental_mark = false;              // majors stop the world: the sweep starts at a known point
    // The semi-space nursery. Its minors promote, and so can sweep; a minor of the region nursery never promotes.
    cfg.nursery_regions = 0;
    cfg.promotion_age = age;
    cfg.small_class_heap_budget_bytes = 0;     // sweep before taking a new block
    cfg.minor_sweep_divisor = 0;               // no sweep slice before the workers start
    cfg.demote_live_fraction = 0.5;
    cfg.sweep_work_budget = cfg.initial_sweep_budget = sweep_bytes;
    cfg.max_sweep_bytes_per_alloc = cfg.max_sweep_bytes_hard = sweep_bytes;
    cfg.panic_sweep_slice_bytes = sweep_bytes;
    return cfg;
}

}  // namespace

/// Runs the `ylos-sweep` arm, which the file comment describes, and returns 0. A failed check exits instead.
///
/// `argv[0]` is the arm's name, and the arguments after it are optional. They are the seed (1 if not given), the rounds
/// (12), the workers (4), the jitter in microseconds (none), the promotion age (2) and the sweep slice in bytes (1024).
/// The jitter is set as `ECO_GC_HELPER_JITTER_US` in the environment, unless it is `0`. The other numbers count as 0
/// if they do not parse, so a mistyped number of rounds runs none and still passes. An age outside 1 to 3, or a sweep
/// slice of 0, makes `HeapConfig::validate` throw, which nothing here catches.
int ylosSweepMain(int argc, char** argv) {
    const uint64_t seed = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 1;
    const int rounds = argc > 2 ? std::atoi(argv[2]) : 12;
    const unsigned workers = argc > 3 ? static_cast<unsigned>(std::atoi(argv[3])) : 4;
    if (argc > 4 && std::strcmp(argv[4], "0") != 0) setenv("ECO_GC_HELPER_JITTER_US", argv[4], 1);
    const unsigned age = argc > 5 ? static_cast<unsigned>(std::atoi(argv[5])) : 2;
    const size_t sweep_bytes = argc > 6 ? std::strtoull(argv[6], nullptr, 10) : 1024;
    const int families = 24, trees = 24, minors = 6;

    HeapConfig cfg = ylosConfig(workers, age, sweep_bytes);
    cfg.validate();
    auto& a = Allocator::instance();
    a.initialize(cfg);
    AllocatorTestAccess::reset(a, &cfg);
    a.initThread();
    ThreadLocalHeap* h = AllocatorTestAccess::getThreadHeap(a);
    OldGenSpace& og = h->getOldGen();
    std::mt19937_64 rng(seed);

    std::vector<std::unique_ptr<YRoot>> olds;       // the old population
    std::deque<std::pair<std::unique_ptr<YRoot>, int>> young;   // young trees and their depth
    std::vector<Fam> fams;
    int64_t next = 1, serial = 0;
    uint64_t sweeping_minors = 0, exposed = 0, walked = 0, walked_minors = 0, ylos_at_birth = 0;
    auto youngTrees = [&]() {
        for (int i = 0; i < trees; ++i) {
            const int d = 3 + static_cast<int>(rng() % 2);
            young.emplace_back(std::make_unique<YRoot>(a, tree(d, next, rng)), d);
        }
        // A batch is promoted by its (age + 1)-th minor. Keeping age + 2 batches keeps each one reachable until then,
        // so every minor of step (4) has a batch to promote.
        while (young.size() > static_cast<size_t>(trees) * (age + 2)) young.pop_front();
    };
    auto checkAll = [&]() {
        for (const auto& [r, d] : young) checkTree(a, r->h, d);
        for (const Fam& f : fams) famArray(a, f, true);
        for (const auto& r : olds)
            if (!a.resolve(r->h) || !leafOk(a.resolve(r->h))) failY("an old value changed");
    };
    for (int i = 0; i < 256; ++i) olds.push_back(std::make_unique<YRoot>(a, leaf(static_cast<int>(rng() % 4), next++)));
    for (unsigned m = 0; m <= age; ++m) a.minorGC();
    for (int round = 0; round < rounds; ++round) {
        // (1) The dropped values that are in the old generation are found dead by the next major. A single-class block
        //     then left partly live, but at most half, can be demoted to a mixed one, which the lazy sweep has to walk.
        OldGenSpaceTestAccess::driveSweepToCompletion(og);
        fams.clear();
        young.clear();
        //     A batch needs `age` minors before the one that promotes it.
        for (unsigned m = 0; m < age; ++m) {
            youngTrees();
            a.minorGC();
        }
        youngTrees();
        // (2) The families.
        for (int k = 0; k < families; ++k) {
            ++serial;
            const size_t len = 260 + rng() % 240;   // 2096-4008 bytes
            Fam f;
            f.root = std::make_unique<YRoot>(a, buildFam(a, serial, len, olds));
            f.serial = serial;
            f.len = len;
            if (og.isYoungLarge(famArray(a, f, false))) ++ylos_at_birth;
            fams.push_back(std::move(f));
        }
        // (3) The major.
        a.majorGC();
        // (4) Minors that promote trees, while the sweep is pending if the major left it so.
        for (int m = 0; m < minors; ++m) {
            youngTrees();
            const bool sweeping = OldGenSpaceTestAccess::gcPhase(og) == GCPhase::Sweeping;
            std::vector<void*> ahead;   // young Arrays the sweep has still to reach; they do not move
            if (sweeping) {
                ++sweeping_minors;
                for (const Fam& f : fams) {
                    void* arr = famArray(a, f, false);
                    const BlockId id = OldGenSpaceTestAccess::blockOf(og, arr);
                    if (og.isYoungLarge(arr) && id.valid() && OldGenSpaceTestAccess::sweepWillReach(og, id, arr))
                        ahead.push_back(arr);
                }
                exposed += ahead.size();
            }
            a.minorGC();
            uint64_t w = 0;
            for (void* arr : ahead) {
                const BlockId id = OldGenSpaceTestAccess::blockOf(og, arr);
                if (OldGenSpaceTestAccess::gcPhase(og) != GCPhase::Sweeping ||
                    !OldGenSpaceTestAccess::sweepWillReach(og, id, arr))
                    ++w;
            }
            walked += w;
            if (w > 0) ++walked_minors;
            checkAll();
        }
    }
    const LargePtrStats& lh = h->getStats().lp;
    const LargePtrStats& ln = h->getNursery().getStats().lp;
    const LargePtrStats& lo = og.getStats().lp;
    std::printf("ylos_sweep seed %llu: %d rounds, %u workers, age %u, sweep slice %zu: parallel minors %llu, "
                "minors with a pending sweep %llu; families %lld (YLOS at birth %llu); young YLOS ahead of the "
                "sweep at a minor's start %llu, of which the sweep walked in that minor %llu (in %llu minors); "
                "reach calls %llu, promoted in place %llu, YLOS allocs %llu, PASS\n",
                static_cast<unsigned long long>(seed), rounds, workers, age, sweep_bytes,
                static_cast<unsigned long long>(h->getNursery().getStats().pmin.minors_parallel),
                static_cast<unsigned long long>(sweeping_minors), static_cast<long long>(serial),
                static_cast<unsigned long long>(ylos_at_birth), static_cast<unsigned long long>(exposed),
                static_cast<unsigned long long>(walked), static_cast<unsigned long long>(walked_minors),
                static_cast<unsigned long long>(ln.ylos_reach_calls),
                static_cast<unsigned long long>(lo.ylos_promoted_in_place),
                static_cast<unsigned long long>(lh.ylos_allocs));
    return 0;
}

#include "DetHandshake.hpp"

#include <string>
#include <sys/mman.h>
#include <thread>

/// Runs the `det-cr019` arm: the race of the file comment as one pair of accesses, by two threads in a fixed order.
/// Returns 0 if both accesses happened, or if a sweep is pending but Y (below) is in an LOS block, which no sweep
/// walks. Otherwise returns `det::kNotReached`. It prints which.
///
/// `argv[1]` is `t2first` for the second thread to go first; anything else, or nothing, means `t1first`.
///
/// In the present runtime the run ends before the threads start. The Array Y is found to be in an LOS block, which no
/// sweep walks, so the arm prints "route RETIRED" and returns 0. The rest runs only if Y is in a block that the sweep
/// walks. Then the setup sweeps until Y is the next live object. T1 promotes Y in place, which writes its header, as a
/// minor would under `ylos_mu_`. T2 promotes a cell of a size class with none free, so it sweeps, under `promo_mu_`,
/// and reads Y's header to step over it. Only relaxed atomics order the two, so TSan sees no ordering between them.
///
/// The printed line, not the result, shows whether both accesses happened. TSan is what reports a race, with exit code
/// 66. No value is checked.
int ylosDetMain(int argc, char** argv) {
    using OA = OldGenSpaceTestAccess;
    const bool t1first = !(argc > 1 && std::strcmp(argv[1], "t2first") == 0);
    const std::string arm = std::string("det-cr019 ") + (t1first ? "t1first" : "t2first");
    auto notReached = [&](const char* why) {
        std::printf("%s: NOT REACHED: %s\n", arm.c_str(), why);
        std::fflush(stdout);
        return det::kNotReached;
    };
    HeapConfig cfg = ylosConfig(2, 2, 8);
    cfg.gc_minor_threads = 1;   // serial minors, so that the setup places objects the same way each run
    cfg.validate();
    auto& a = Allocator::instance();
    a.initialize(cfg);
    AllocatorTestAccess::reset(a, &cfg);
    a.initThread();
    ThreadLocalHeap* h = AllocatorTestAccess::getThreadHeap(a);
    OldGenSpace& og = h->getOldGen();
    // (1) A population of leaves, promoted by the third minor.
    std::vector<std::unique_ptr<YRoot>> olds;
    int64_t next = 1;
    for (int i = 0; i < 256; ++i) olds.push_back(std::make_unique<YRoot>(a, leaf(i % 4, next++)));
    for (int m = 0; m < 3; ++m) a.minorGC();
    // (2) D, a large String. Its body, which holds no references, is allocated ahead of Y.
    std::vector<u16> dchars(1450, u'd');
    YRoot D(a, alloc::allocString(dchars.data(), dchars.size()));
    // (3) Y, a YLOS Array of 3,088 bytes. All its elements are old, so it has no young children.
    std::vector<HPointer> e;
    for (size_t i = 0; i < 384; ++i) e.push_back(olds[i % olds.size()]->h);
    YRoot Yr(a, alloc::arrayFromPointers(e));
    void* Y = a.resolve(Yr.h);
    if (!og.isYoungLarge(Y)) return notReached("Y is not a YLOS object at birth");
    // (4) A major marks Y. The steps below need it to leave a lazy sweep pending.
    a.majorGC();
    Y = a.resolve(Yr.h);
    const BlockId idY = OA::blockOf(og, Y);
    if (!og.isYoungLarge(Y)) return notReached("Y is not young after the major");
    if (OA::gcPhase(og) != GCPhase::Sweeping) return notReached("no sweep pending after the major");
    if (idY.valid() && og.isLosBlock(idY)) {
        // No sweep walks an LOS block, so no sweep can read Y's header.
        std::printf("%s: route RETIRED: Y lives in an LOS block, never swept\n", arm.c_str());
        std::fflush(stdout);
        return 0;
    }
    if (!idY.valid() || !OA::sweepWillReach(og, idY, Y)) return notReached("the sweep will not reach Y");
    // Whether the next block the sweep walks is Y's, and Y the first object marked in it from the sweep's position on.
    // The sweep clears the mark of each object it steps over.
    const BlockTable& bt = OA::getBlockTable(og);
    auto nextLiveIsY = [&]() {
        const size_t pos0 = OA::getSweepBufferIndex(og);
        size_t pos = pos0;
        while (pos < bt.size() && bt.meta(bt.idAt(pos)).fully_swept) ++pos;
        if (pos >= bt.size() || bt.idAt(pos) != idY) return false;
        char* start = bt.info(idY).start;
        const char* cur = OA::getSweepCursor(og);
        const size_t from = static_cast<size_t>(((pos == pos0 && cur) ? cur : start) - start) / 8;
        size_t len = 0;
        const uint8_t* bits = OA::getMarkBitsForBlock(og, idY, &len);
        for (size_t b = from; (b >> 3) < len; ++b)
            if ((bits[b >> 3] >> (b & 7)) & 1u) return b == static_cast<size_t>(static_cast<char*>(Y) - start) / 8;
        return false;
    };
    for (int g = 0; !nextLiveIsY(); ++g) {
        if (g > 5000 || OA::gcPhase(og) != GCPhase::Sweeping || !OA::sweepWillReach(og, idY, Y))
            return notReached("the pre-sweep passed Y or never reached it");
        OA::lazySweep(og, NUM_SIZE_CLASSES, 8);
    }
    // The largest class with no free cell listed, no block queued and no current block, so that T2 cannot be served
    // without a sweep. A free cell in the lists above the classes in use could be split to serve T2, so those lists
    // must be empty.
    size_t c = OA::numSizeClasses(og);
    while (c-- > 0) {
        if (OA::getFreeList(og, c) == nullptr && OA::partialQueueLength(og, c) == 0 &&
            !OA::cursorBlock(og, c).valid())
            break;
    }
    if (c >= OA::numSizeClasses(og)) return notReached("no empty size class");
    for (size_t k = OA::numSizeClasses(og); k < NUM_SIZE_CLASSES; ++k)
        if (OA::getFreeList(og, k)) return notReached("a mixed-only class has a free cell (split rung)");
    // This assumes that TSan remembers only a few accesses for each 8 bytes, so that the setup's accesses to Y's header
    // could push out the one that a report needs. Mapping the page again at the same address is meant to make TSan
    // forget them, and copying the bytes back leaves one access by this thread. The page's contents do not change.
    {
        const size_t pg = 4096;
        char* page = reinterpret_cast<char*>(reinterpret_cast<uintptr_t>(Y) & ~(uintptr_t)(pg - 1));
        std::vector<char> save(page, page + pg);
        if (mmap(page, pg, PROT_READ | PROT_WRITE, MAP_FIXED | MAP_PRIVATE | MAP_ANONYMOUS, -1, 0) != page)
            return notReached("re-mapping Y's page failed");
        std::memcpy(page, save.data(), pg);
    }
    // (5) The two accesses.
    auto& ctx = og.promoCtx();
    og.beginParallelPromotion(ctx, 2);
    std::atomic<int> step{0};
    void* p2 = nullptr;
    const size_t csz = OA::classToSize(c);
    std::thread t1([&] {
        if (!t1first) det::waitFor(step, 1);
        og.promoteYoungLarge(Y);   // takes no lock itself
        if (t1first) det::post(step, 1);
    });
    std::thread t2([&] {
        if (t1first) det::waitFor(step, 1);
        p2 = og.allocatePromotion(ctx.w[1], csz, false);   // sweeps over Y
        if (!t1first) det::post(step, 1);
    });
    t1.join();
    t2.join();
    if (p2) {
        std::memset(p2, 0, csz);
        getHeader(p2)->tag = Tag_ByteBuffer;
        getHeader(p2)->size = static_cast<u32>(csz - sizeof(ByteBuffer));
    }
    const bool promoted = !og.isYoungLarge(Y);
    const bool passed = !OA::sweepWillReach(og, idY, Y);
    og.endParallelPromotion(ctx);
    og.recomputeYoungLargeBounds();
    if (!p2) return notReached("T2's promotion failed");
    if (!promoted) return notReached("Y is still young");
    if (!passed) return notReached("T2's sweep did not pass Y");
    std::printf("%s: REACHED (T2's sweep stepped over Y while T1 promoted it in place, class %zu)\n",
                arm.c_str(), csz);
    return det::kClean;
}
