// Tests of Customs and Records too wide for their header to hold the kinds of all their slots.
//
// A slot's *kind* says how to read it: 0 a heap word, 1 an Int, 2 a Float, 3 a Char. An object's own kind word covers
// the first 24 slots of a Custom and the first 32 of a Record. The kinds of the rest are in K *extension words* after
// the last slot, 32 to a word, and `header.unboxed` holds K. Code that sizes, copies, scans, compares or prints such
// an object has to count those words. Code that does not goes wrong only for wide objects, so tests on narrow ones
// would not show it.
//
// Most tests use `buildWide`, which makes an object whose contents follow from its tag and field count alone, and
// `checkWideObj`, which works the same contents out again and compares every slot, kind and size. "Checks the contents"
// below means that check. The field counts used take in one slot in an extension word, exactly one full extension word,
// about 9 KiB, and the limits, 2040 fields for a Custom and 2047 for a Record. The objects hold boxed Ints in slots of
// kind 0. Each test opens a `G1SyntheticHeapScope`, which turns off some slot checks of `ECO_HEAP_VALIDATE` builds, but
// those checks do not look at the slots of the Customs and Records built here.
//
// In every configuration here an object of 1100 fields or more is a *YLOS* object: it is allocated outside the nursery,
// in the young large-object space, and is promoted without being moved. The collector copies only the narrower ones.
//
// What the tests establish:
//
// - Splitting: `splitPhysicalSlots` inverts "slots plus extension words", and refuses a total that no slot count gives.
// - Building: the contents are right just after `alloc::custom` and `alloc::record`.
// - Collection: the contents survive minors and majors, with serial minors and with parallel ones, in the YLOS, and
//   with a promotion age of 2 while half of the objects have been dropped.
// - Placement: a 9 KiB object goes to the YLOS although the configured nursery bounds would admit it.
// - Concurrent marking: a wide object that only a young tuple refers to keeps its contents through a mark cycle.
// - Permanent copy: `eco_caf_promote` copies the kind word, the extension words and the slots.
// - Equality of Customs: equal contents, one Int changed, and one boxed Int against a raw one.
// - Printing: a Custom of 30 fields and a Record of 40.
// - Limits: one field too many aborts, in the two `alloc` functions and in `eco_alloc_record`. POSIX only.
// - Narrow objects: those within the header's reach have no extension word.
//
// The checks of collection and placement counters are compiled only with `ENABLE_GC_STATS`. With `ECO_HEAP_VALIDATE`
// some of the collector's scans also check the extension words of each Custom and Record they reach.
//
// Among what is not tested: moving a wide object by compaction, `==` on Records, printing an object with more than one
// extension word, and `eco_alloc_custom` past the limit.

#include "WideObjectTest.hpp"
#include "../../runtime/src/allocator/RuntimeExports.h"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/AllocatorCommon.hpp"
#include "../../runtime/src/allocator/Heap.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../runtime/src/allocator/OldGenSpace.hpp"
#include "../../runtime/src/allocator/PermanentSpace.hpp"
#include "../../runtime/src/allocator/RootSet.hpp"
#include "../../runtime/src/allocator/ThreadLocalHeap.hpp"
#include "../../elm-kernel/src/KernelExports.h"
#include "../../elm-kernel/src/ExportHelpers.hpp"
#include "TestHelpers.hpp"
#include "../TestSuite.hpp"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
#if !defined(_WIN32)
#include <sys/wait.h>
#include <unistd.h>
#endif

using namespace Elm;
using namespace Elm::TestHelpers;

namespace {

/// The access to the old generation's private members that tests are given.
using OA = OldGenSpaceTestAccess;
/// Where a mark cycle's background marking is.
using BE = OldGenSpace::BgEpisode;

/// Returns how many slots have their kind in the object's own kind word: for a Custom if `isC`, else for a Record.
u32 capOf(bool isC) { return isC ? CUSTOM_HDR_SLOTS : RECORD_HDR_SLOTS; }

/// Returns the kinds of the `n` slots of a test object whose own kind word covers `cap` slots.
///
/// The kinds repeat 3, 2, 1, 0. On top of that, the slots on each side of the first two word boundaries (`cap - 1` and
/// `cap`, `cap + 31` and `cap + 32`) and the last slot are boxed, and the slots next to those are Int, Float or Char
/// unless they are among the boxed ones themselves. With one or two slots past `cap`, the extension word is therefore
/// 0; with more, the first extension word is not.
std::vector<u8> kindsPattern(u32 n, u32 cap) {
    std::vector<u8> k(n);
    for (u32 i = 0; i < n; ++i) k[i] = static_cast<u8>((i * 7 + 3) % 4);
    const u32 forced[] = {cap - 1, cap, cap + 31, cap + 32, n - 1};
    u8 nb = 1;
    for (u32 f : forced) {
        if (f >= n) continue;
        if (f > 0) { k[f - 1] = nb; nb = static_cast<u8>(nb % 3 + 1); }
        if (f + 1 < n) { k[f + 1] = nb; nb = static_cast<u8>(nb % 3 + 1); }
    }
    for (u32 f : forced)
        if (f < n) k[f] = 0;
    return k;
}

/// Returns what `buildWide` stores in slot `i` if its kind is `kind`: the Int `3 * i`, the Float `i + 0.5` or the Char
/// at `i % 26` in the alphabet. For kind 0 it returns zero bits, which stand for nothing.
Unboxable rawSlot(u32 i, u8 kind) {
    Unboxable u;
    u.i = 0;
    switch (kind) {
        case 1: u.i = static_cast<i64>(i) * 3; break;
        case 2: u.f = static_cast<f64>(i) + 0.5; break;
        case 3: u.i = 'a' + static_cast<i64>(i % 26); break;
        default: break;
    }
    return u;
}

/// Returns `p` in the form that the C functions of the runtime and the kernels take.
HPtr toHPtr(HPointer p) {
    HPtr h;
    std::memcpy(&h.bits, &p, sizeof(h.bits));
    return h;
}

/// Returns the 64 bits of `p`.
uint64_t bitsOf(HPointer p) {
    uint64_t b;
    std::memcpy(&b, &p, sizeof(b));
    return b;
}

/// Builds a Custom with constructor index 7 if `isC`, else a Record, with `n` fields of the kinds `kindsPattern` gives.
///
/// Slot `i` holds a new boxed Int `1000 + i` if its kind is 0, and otherwise what `rawSlot` returns. May collect. The
/// result is not rooted.
HPointer buildWide(bool isC, u32 n) {
    Allocator& a = Allocator::instance();
    const std::vector<u8> kinds = kindsPattern(n, capOf(isC));
    std::vector<HPointer> held(n);
    std::vector<u32> rooted;
    for (u32 i = 0; i < n; ++i) {
        if (kinds[i] != 0) continue;
        held[i] = alloc::allocInt(1000 + static_cast<i64>(i));
        a.getRootSet().addRoot(&held[i]);
        rooted.push_back(i);
    }
    std::vector<Unboxable> values(n);
    for (u32 i = 0; i < n; ++i) {
        if (kinds[i] == 0) values[i].p = held[i];
        else values[i] = rawSlot(i, kinds[i]);
    }
    HPointer h = isC ? alloc::custom(7, values, kinds) : alloc::record(values, kinds);
    for (u32 i : rooted) a.getRootSet().removeRoot(&held[i]);
    return h;
}

/// Fails the test by throwing a `std::runtime_error` that names the check, `where`, and what was wrong, `what`.
[[noreturn]] void failAt(const std::string& where, const std::string& what) {
    throw std::runtime_error("wide check (" + where + "): " + what);
}

/// Checks that the object at `obj` is what `buildWide(isC, n)` builds, and fails the test, naming `where`, if not.
///
/// It checks the tag, the field count, K, the size, the constructor index, the kind and value of every slot, and that
/// the unused bits of the last extension word, if there is one, are 0. `obj` must not be null. It may be on the heap or
/// in permanent space.
void checkWideObj(const void* obj, bool isC, u32 n, const std::string& where) {
    Allocator& a = Allocator::instance();
    const Header* h = static_cast<const Header*>(obj);
    const u32 cap = capOf(isC);
    const u32 K = extWords(n, cap);
    if (h->tag != (isC ? Tag_Custom : Tag_Record)) failAt(where, "tag");
    if (h->size != n) failAt(where, "header.size " + std::to_string(h->size) + " != " + std::to_string(n));
    if (h->unboxed != K) failAt(where, "header.unboxed " + std::to_string(h->unboxed) + " != K " + std::to_string(K));
    if (getObjectSize(const_cast<void*>(obj)) != 16 + 8 * size_t(n + K)) failAt(where, "getObjectSize");
    if (isC && static_cast<const Custom*>(obj)->ctor != 7) failAt(where, "ctor");
    const std::vector<u8> kinds = kindsPattern(n, cap);
    const Unboxable* vals = isC ? static_cast<const Custom*>(obj)->values : static_cast<const Record*>(obj)->values;
    for (u32 i = 0; i < n; ++i) {
        const u32 k = isC ? customSlotKind(static_cast<const Custom*>(obj), i)
                          : recordSlotKind(static_cast<const Record*>(obj), i);
        if (k != kinds[i]) failAt(where, "kind of slot " + std::to_string(i));
        if (k == 0) {
            void* child = a.resolve(vals[i].p);
            if (child == nullptr || getHeader(child)->tag != Tag_Int)
                failAt(where, "boxed slot " + std::to_string(i) + " is not an Int");
            if (static_cast<ElmInt*>(child)->value != 1000 + static_cast<i64>(i))
                failAt(where, "boxed slot " + std::to_string(i) + " value");
        } else {
            const Unboxable want = rawSlot(i, kinds[i]);
            if (std::memcmp(&vals[i], &want, 8) != 0) failAt(where, "raw slot " + std::to_string(i));
        }
    }
    if (K) {
        const u64* ext = isC ? customExtWords(static_cast<const Custom*>(obj))
                             : recordExtWords(static_cast<const Record*>(obj));
        const u32 used = (n - cap) - (K - 1) * SLOTS_PER_EXT_WORD;
        if (used < SLOTS_PER_EXT_WORD && (ext[K - 1] >> (2 * used)) != 0) failAt(where, "ext padding");
    }
}

/// Does what `checkWideObj` does for the object `hp` refers to, which must not be an embedded constant.
void checkWide(HPointer hp, bool isC, u32 n, const std::string& where) {
    void* obj = Allocator::instance().resolve(hp);
    if (obj == nullptr) failAt(where, "null");
    checkWideObj(obj, isC, n, where);
}

/// The arguments of `buildWide` for one object: a Custom or a Record, and its field count.
struct Spec { bool isC; u32 n; };
/// For Customs and then Records: one slot past the object's own kind word, one full extension word, an object of about
/// 9 KiB, and the most fields allowed.
const std::vector<Spec> kAllSpecs = {
    {true, 25}, {true, 56}, {true, 1100}, {true, 2040},
    {false, 33}, {false, 64}, {false, 1100}, {false, 2047},
};
/// Returns a name for the object `s` describes, such as "Custom 25", for failure messages.
std::string nameOf(const Spec& s) { return std::string(s.isC ? "Custom " : "Record ") + std::to_string(s.n); }

/// Builds the object for each of `specs` and stores them in `roots`, in the same order.
///
/// `roots` is resized first, and then each element is registered as a GC root by its address. So the vector must not be
/// resized or destroyed until the caller has called `unroot` on it.
void buildRooted(const std::vector<Spec>& specs, std::vector<HPointer>& roots) {
    Allocator& a = Allocator::instance();
    roots.assign(specs.size(), HPointer{});
    for (size_t s = 0; s < specs.size(); ++s) {
        roots[s] = buildWide(specs[s].isC, specs[s].n);
        a.getRootSet().addRoot(&roots[s]);
    }
}
/// Checks each of `roots` against the entry of `specs` at the same index, as `checkWide` does.
void checkAll(const std::vector<Spec>& specs, const std::vector<HPointer>& roots, const std::string& where) {
    for (size_t s = 0; s < specs.size(); ++s) checkWide(roots[s], specs[s].isC, specs[s].n, where + ", " + nameOf(specs[s]));
}
/// Removes every element of `roots` from the GC roots.
void unroot(std::vector<HPointer>& roots) {
    for (auto& r : roots) Allocator::instance().getRootSet().removeRoot(&r);
}

/// Allocates `n` Ints of 16 bytes and keeps none. The default number fills a 64 KiB nursery extent several times over,
/// so it causes minors under every configuration below except `wideRegion`, whose extents are 1 MiB.
void churn(int n = 20000) {
    for (int i = 0; i < n; ++i) (void)alloc::allocInt(0x5A5A0000 + i);
}

#if ENABLE_GC_STATS
/// Returns the number of minors so far, over every heap the process has had.
uint64_t minorCount() { return Allocator::instance().getCombinedStats().minor_gc_count; }
/// Returns the number of majors so far, counted in the same way.
uint64_t majorCount() { return Allocator::instance().getCombinedStats().major_gc_count; }
#else
// This build has no counters, and the assertions that would read them are compiled out.

/// Returns 0.
uint64_t minorCount() { return 0; }
/// Returns 0.
uint64_t majorCount() { return 0; }
#endif

/// Returns the calling thread's heap, which lasts until the next `initAllocator`. Null only if the thread has none.
ThreadLocalHeap* tlh(Allocator& a) { return AllocatorTestAccess::getThreadHeap(a); }
/// Returns the old generation of the calling thread's heap, which must exist. It lasts as long as that heap.
OldGenSpace& og(Allocator& a) { return tlh(a)->getOldGen(); }

/// Returns a configuration with a nursery of 64 KiB extents that cannot grow, and objects of 8 KiB and more counted as
/// large.
///
/// `divisor` becomes `large_ptr_nursery_divisor`; 0 sends every large object that can hold references to the YLOS.
/// Minors are serial: 0 threads means a number chosen from the available CPUs, but this nursery is below
/// `minor_parallel_min_bytes`. Setting `minor_lab_bytes` keeps `ECO_TEST_MINOR_THREADS` from changing that.
HeapConfig wideSmall(u32 divisor) {
    HeapConfig c;
    c.alloc_buffer_size = 32 * 1024;
    c.nursery_block_count = 4;
    c.nursery_max_block_count = 4;
    c.initial_old_gen_size = 256 * 1024;
    c.max_heap_size = 256ULL << 20;
    c.large_object_threshold = 8 * 1024;
    c.large_ptr_nursery_divisor = divisor;
    c.decommit_on_oldgen_release = false;
    c.gc_thread_mode = 0;
    c.gc_minor_threads = 0;
    c.minor_lab_bytes = 4096;
    c.validate();
    return c;
}
/// Returns `wideSmall(2)` with the fixed bound on large objects in the nursery at 64 KiB. Its two settings would admit
/// an object of up to 32 KiB; the old generation's largest size class, 8 KiB, still keeps it out.
HeapConfig wideNurseryLarge() {
    HeapConfig c = wideSmall(2);
    c.large_ptr_nursery_max_size = 64 * 1024;
    c.validate();
    return c;
}
/// Returns `wideSmall(2)` with four minor workers, and no size below which a minor has to be serial.
HeapConfig wideParallel() {
    HeapConfig c = wideSmall(2);
    c.old_gen_bitmap_alloc = true;
    c.gc_minor_threads = 4;
    c.minor_parallel_min_bytes = 0;
    c.validate();
    return c;
}
/// Returns a configuration for the region nursery with 1 MiB extents, a promotion age of 2, serial minors, and tenure
/// jobs that normally run on a collector thread beside the test.
HeapConfig wideRegion() {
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
    cfg.gc_minor_threads           = 1;
    cfg.minor_lab_bytes            = 4096;
    cfg.minor_parallel_min_bytes   = 0;
    cfg.nursery_regions            = 1;
    cfg.tenure_mode                = 2;
    cfg.tenure_help                = 1;
    cfg.tenure_help_threads        = 1;
    cfg.promotion_age              = 2;
    cfg.validate();
    return cfg;
}
/// Returns `wideSmall(0)` with concurrent mark cycles of 8 steps, one foreground marker and one background marker.
HeapConfig wideConc() {
    HeapConfig c = wideSmall(0);
    c.incremental_mark = true;
    c.incremental_mark_slices = 8;
    c.incremental_mark_min_slice_units = 64;
    c.conc_mark = 2;
    c.gc_mark_threads = 1;
    c.conc_mark_threads = 1;
    c.conc_mark_priority = 0;
    c.validate();
    return c;
}

/// Removes `ECO_GC_CONC_MARK` and `ECO_GC_CONC_MARK_THREADS` from the environment while it lives, and its destructor
/// puts back those that were set.
///
/// Whatever the process's first `Allocator::initialize` reads from them, `initAllocator` then installs the test's own
/// configuration, so they do not choose the mark mode of a test's heap. It must not be copied, because each copy would
/// restore the variables.
struct EnvGuard {
    std::string m, t;               ///< The saved values: of the mode, and of the thread count.
    bool hm = false, ht = false;    ///< Whether each of the two was set.
    /// Saves the two variables and removes them.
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

/// Runs minors until no mark cycle is active. Throws if one still is after about 100,000.
void runToHandoff(Allocator& a) {
    for (int g = 0; OA::cycleActive(og(a)); ++g) {
        if (g > 100000) throw std::runtime_error("cycle never handed off");
        a.minorGC();
    }
}
/// Finishes any running mark cycle, and then makes background markers wait before they mark, until `test_bg_hold_` is
/// cleared or they are told to stop. A cycle's closing step can clear it too, which is why a running cycle is finished
/// first.
void holdNextCycle(Allocator& a) {
    runToHandoff(a);
    og(a).test_bg_hold_.store(true);
}
/// Finishes any running mark cycle, and then runs a minor whose end starts a new one.
void startCycle(Allocator& a) {
    runToHandoff(a);
    tlh(a)->test_force_major_trigger_ = true;
    a.minorGC();
}
/// Waits until the background marking looks finished, and returns whether that happened within about `ms` milliseconds.
/// Also returns true, at once, if no background marking is running.
bool waitBackground(Allocator& a, int ms = 20000) {
    for (int i = 0; i < ms; ++i) {
        if (OA::bgEpisode(og(a)) != BE::Running || OA::bgFinishedApprox(og(a))) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}

#if ENABLE_GC_STATS
/// Returns the old generation's counters of large objects, which count promotions and frees in the YLOS. Valid while
/// the heap lives.
const LargePtrStats& ogLp(Allocator& a) { return og(a).getStats().lp; }
/// Returns the heap's own counters of large objects, which count placements. Valid while the heap lives.
const LargePtrStats& tlhLp(Allocator& a) { return tlh(a)->getStats().lp; }
#endif

#if !defined(_WIN32)
/// Runs `f` in a forked child, appends what the child writes to stderr to `err`, and returns the child's wait status,
/// as `waitpid` gives it.
///
/// The child exits with 0 if `f` returns. `f` must not throw, or the child would go on running the test program. Throws
/// if no pipe can be made.
template <class F> int runInChildCapture(F f, std::string& err) {
    int fds[2];
    if (pipe(fds) != 0) throw std::runtime_error("pipe failed");
    pid_t pid = fork();
    if (pid == 0) {
        close(fds[0]);
        dup2(fds[1], 2);
        close(fds[1]);
        f();
        _exit(0);
    }
    close(fds[1]);
    char buf[4096];
    ssize_t r;
    while ((r = read(fds[0], buf, sizeof buf)) > 0) err.append(buf, static_cast<size_t>(r));
    close(fds[0]);
    int st = 0;
    waitpid(pid, &st, 0);
    return st;
}

/// Returns whether the wait status `st` is that of a process killed by a signal, or that exited with a code but 0.
bool abnormal(int st) { return WIFSIGNALED(st) || (WIFEXITED(st) && WEXITSTATUS(st) != 0); }
#endif

/// Checks, for both kind-word sizes, that `splitPhysicalSlots` recovers the slots and the extension words from their
/// sum for 0 to 2047 slots, and that for each sum up to 2200 it succeeds exactly when some slot count gives that sum.
/// Also checks at compile time that the largest objects need 63 extension words.
void test_split_inverts() { G1SyntheticHeapScope g1Synthetic;
    for (u32 cap : {CUSTOM_HDR_SLOTS, RECORD_HDR_SLOTS}) {
        std::set<u32> image;
        for (u32 n = 0; n <= 2200; ++n) {
            const u32 W = n + extWords(n, cap);
            image.insert(W);
            if (n <= 2047) {
                u32 sn = 0, sk = 0;
                TEST_ASSERT(splitPhysicalSlots(W, cap, sn, sk));
                TEST_ASSERT(sn == n && sk == extWords(n, cap));
            }
        }
        for (u32 W = 0; W <= 2200; ++W) {
            u32 sn = 0, sk = 0;
            const bool ok = splitPhysicalSlots(W, cap, sn, sk);
            TEST_ASSERT(ok == (image.count(W) != 0));
            if (ok) TEST_ASSERT(sn + sk == W && sk == extWords(sn, cap));
        }
    }
    static_assert(extWords(CUSTOM_MAX_FIELDS, CUSTOM_HDR_SLOTS) == 63);
    static_assert(extWords(RECORD_MAX_FIELDS, RECORD_HDR_SLOTS) == 63);
}

/// Checks the contents of an object of every shape in `kAllSpecs` just after it is built.
void test_builders_round_trip() { G1SyntheticHeapScope g1Synthetic;
    initAllocator();
    for (const Spec& s : kAllSpecs) {
        HPointer h = buildWide(s.isC, s.n);
        checkWide(h, s.isC, s.n, "built " + nameOf(s));
    }
}

/// Checks the contents of every shape in `kAllSpecs` when built and after each of three minors, two majors and a last
/// minor. More minors run in between, during `churn`. `tag` names the scenario in failures.
///
/// Before the second major it asks for a compaction. At most that selects blocks: nothing here runs the slices that
/// would move objects. Statistics builds also check that at least three minors and two majors were counted.
void gcScenario(Allocator& a, const std::string& tag) {
    std::vector<HPointer> roots;
    buildRooted(kAllSpecs, roots);
    checkAll(kAllSpecs, roots, tag + " built");
    const uint64_t m0 = minorCount(), M0 = majorCount();
    for (int k = 0; k < 3; ++k) {
        churn();
        a.minorGC();
        checkAll(kAllSpecs, roots, tag + " minor " + std::to_string(k));
    }
    a.majorGC();
    checkAll(kAllSpecs, roots, tag + " major");
    OA::scheduleCompaction(og(a));
    a.majorGC();
    checkAll(kAllSpecs, roots, tag + " compaction");
    churn();
    a.minorGC();
    checkAll(kAllSpecs, roots, tag + " final minor");
#if ENABLE_GC_STATS
    TEST_ASSERT(minorCount() >= m0 + 3);
    TEST_ASSERT(majorCount() >= M0 + 2);
#else
    (void)m0; (void)M0;
#endif
    unroot(roots);
}

/// Runs `gcScenario` with serial minors.
void test_serial_gc() { G1SyntheticHeapScope g1Synthetic; gcScenario(initAllocator(wideSmall(2)), "serial"); }

/// Runs `gcScenario` with four minor workers. Statistics builds also check that at least one minor ran in parallel.
void test_parallel_minor() { G1SyntheticHeapScope g1Synthetic;
    auto& a = initAllocator(wideParallel());
    gcScenario(a, "parallel");
#if ENABLE_GC_STATS
    TEST_ASSERT(tlh(a)->getNursery().getStats().pmin.minors_parallel > 0);
#endif
}

/// Checks that wide objects go to the YLOS, that each has left it, promoted, after three rounds of `churn` and a minor,
/// and that the contents are right after each round and after a major.
///
/// Statistics builds also check that at least three objects were placed in the YLOS and at least one was promoted
/// there.
void test_ylos_forced() { G1SyntheticHeapScope g1Synthetic;
    auto& a = initAllocator(wideSmall(0));
#if ENABLE_GC_STATS
    const uint64_t ylos0 = tlhLp(a).ylos_allocs, inplace0 = ogLp(a).ylos_promoted_in_place;
#endif
    const std::vector<Spec> specs = {{true, 1100}, {true, 2040}, {false, 2047}};
    std::vector<HPointer> roots(specs.size());
    for (size_t s = 0; s < specs.size(); ++s) {
        roots[s] = buildWide(specs[s].isC, specs[s].n);
        a.getRootSet().addRoot(&roots[s]);
        TEST_ASSERT(og(a).isYoungLarge(a.resolve(roots[s])));
    }
    for (int k = 0; k < 3; ++k) {
        churn();
        a.minorGC();
        checkAll(specs, roots, "YLOS minor " + std::to_string(k));
    }
    for (auto& r : roots) TEST_ASSERT(!og(a).isYoungLarge(a.resolve(r)));
    a.majorGC();
    checkAll(specs, roots, "YLOS major");
#if ENABLE_GC_STATS
    TEST_ASSERT(tlhLp(a).ylos_allocs >= ylos0 + 3);
    TEST_ASSERT(ogLp(a).ylos_promoted_in_place >= inplace0 + 1);
#endif
    unroot(roots);
}

/// Checks that a Custom and a Record of about 9 KiB are kept out of the nursery although the configured bounds would
/// admit them, and that their contents are right after each of three minors and a major.
///
/// They are kept out because they are larger than the old generation's largest size class, 8 KiB. Statistics builds
/// also check that at least two objects were placed in the YLOS.
void test_nursery_large() { G1SyntheticHeapScope g1Synthetic;
    auto& a = initAllocator(wideNurseryLarge());
#if ENABLE_GC_STATS
    const uint64_t y0 = tlhLp(a).ylos_allocs;
#endif
    const std::vector<Spec> specs = {{true, 1100}, {false, 1100}};
    std::vector<HPointer> roots(specs.size());
    for (size_t s = 0; s < specs.size(); ++s) {
        roots[s] = buildWide(specs[s].isC, specs[s].n);
        a.getRootSet().addRoot(&roots[s]);
        TEST_ASSERT(!a.isInNursery(a.resolve(roots[s])));
    }
#if ENABLE_GC_STATS
    TEST_ASSERT(tlhLp(a).ylos_allocs >= y0 + 2);
#endif
    for (int k = 0; k < 3; ++k) {
        churn();
        a.minorGC();
        checkAll(specs, roots, "nursery-large minor " + std::to_string(k));
    }
    a.majorGC();
    checkAll(specs, roots, "nursery-large major");
    unroot(roots);
}

/// Checks the contents of wide objects under `wideRegion`, after a first minor, after each of five more and after a
/// major.
///
/// There are three each of four shapes. After the first minor the Records of 64 fields and the Customs of 1100 are
/// dropped, so that later collections meet dead wide objects, in the nursery and in the YLOS, that have survived a
/// minor. What becomes of those is not checked. Statistics builds also check that at least four minors were counted and
/// that something was tenured.
void test_region_k2() { G1SyntheticHeapScope g1Synthetic;
    auto& a = initAllocator(wideRegion());
#if ENABLE_GC_STATS
    const auto& rg = tlh(a)->getNursery().getStats().rg;
    const uint64_t minors0 = rg.minors, tenured0 = rg.tenured;
#endif
    const std::vector<Spec> base = {{true, 56}, {false, 64}, {false, 1100}, {true, 1100}};
    std::vector<Spec> specs;
    for (int j = 0; j < 3; ++j) specs.insert(specs.end(), base.begin(), base.end());
    std::vector<HPointer> roots;
    buildRooted(specs, roots);
    churn();
    a.minorGC();
    checkAll(specs, roots, "region age 1");
    // When a minor merges a tenure job's results, the gaps between live objects in an ageing nursery extent become
    // filler, and a dead YLOS object of an ageing generation has its references cleared. The first depends on the sizes
    // of the live objects, and the second on the slot kinds of the dead one.
    std::vector<Spec> keepSpecs;
    std::vector<HPointer> keep;
    keep.reserve(specs.size());
    for (size_t s = 0; s < specs.size(); ++s) {
        if (s % 2 == 0) { keepSpecs.push_back(specs[s]); keep.push_back(roots[s]); }
    }
    unroot(roots);
    for (auto& r : keep) a.getRootSet().addRoot(&r);
    for (int k = 0; k < 5; ++k) {
        churn();
        a.minorGC();
        checkAll(keepSpecs, keep, "region minor " + std::to_string(k));
    }
    a.majorGC();
    checkAll(keepSpecs, keep, "region major");
#if ENABLE_GC_STATS
    TEST_ASSERT(rg.minors >= minors0 + 4);
    TEST_ASSERT(rg.tenured > tenured0);
#endif
    unroot(keep);
}

/// Checks the contents of a Custom of 2040 fields, reachable only through a young tuple, across a concurrent mark
/// cycle: after some minors with the background marker told to wait, after the cycle has ended, and after a major.
///
/// It checks that a cycle started, but not that a background marker ran, nor that it was still waiting at the first of
/// those checks. Statistics builds also check that a major was counted, which the explicit one alone satisfies.
void test_conc_mark_wide_ylos() { G1SyntheticHeapScope g1Synthetic;
    EnvGuard env;
    auto& a = initAllocator(wideConc());
    const uint64_t M0 = majorCount();
    HPointer w = buildWide(true, 2040);
    TEST_ASSERT(og(a).isYoungLarge(a.resolve(w)));
    HPointer t;
    {
        StackRootRangeGuard sg(&w, 1, 1);
        t = alloc::tuple2(alloc::boxed(w), alloc::unboxedInt(42), 0x4);   // the mask makes the second slot an Int
    }
    a.getRootSet().addRoot(&t);   // `w` itself is no longer rooted
    auto wOf = [&]() { return static_cast<Tuple2*>(a.resolve(t))->a.p; };
    holdNextCycle(a);
    startCycle(a);
    TEST_ASSERT(OA::cycleActive(og(a)));
    churn();
    a.minorGC();
    checkWide(wOf(), true, 2040, "conc held");
    og(a).test_bg_hold_.store(false);
    TEST_ASSERT(waitBackground(a));
    runToHandoff(a);
    checkWide(wOf(), true, 2040, "conc after handoff");
    a.majorGC();
    checkWide(wOf(), true, 2040, "conc after STW major");
#if ENABLE_GC_STATS
    TEST_ASSERT(majorCount() > M0);
#else
    (void)M0;
#endif
    a.getRootSet().removeRoot(&t);
}

/// Checks that `eco_caf_promote` returns a copy of a wide Record and of a wide Custom with the right contents, that the
/// second word (kinds and, in a Custom, constructor index) and the extension words are those of the original, and that
/// the original is unchanged.
///
/// It does not check that the boxed Ints were copied too. It fails if `ECO_CAF_PERMANENT` is set to a value that starts
/// with 0, which turns promotion off.
void test_caf_permanent_copy() { G1SyntheticHeapScope g1Synthetic;
    initAllocator();
    // Static because `eco_caf_promote` registers the slot as a root when it declines to promote a heap value.
    static uint64_t slots[2] = {0, 0};
    const std::vector<Spec> specs = {{false, 64}, {true, 56}};
    for (size_t s = 0; s < specs.size(); ++s) {
        HPointer h = buildWide(specs[s].isC, specs[s].n);
        Allocator::instance().getRootSet().addRoot(&h);
        const uint64_t bits = bitsOf(h);
        const uint64_t out = eco_caf_promote(bits, &slots[s]);
        TEST_ASSERT(out != bits);
        const void* copy = reinterpret_cast<const void*>(out);   // a permanent object's word is its address
        checkWideObj(copy, specs[s].isC, specs[s].n, "permanent copy " + nameOf(specs[s]));
        const u32 K = extWords(specs[s].n, capOf(specs[s].isC));
        const void* orig = Allocator::instance().resolve(h);
        TEST_ASSERT(std::memcmp(static_cast<const char*>(copy) + 8, static_cast<const char*>(orig) + 8, 8) == 0);
        const u64* ce = specs[s].isC ? customExtWords(static_cast<const Custom*>(copy))
                                     : recordExtWords(static_cast<const Record*>(copy));
        const u64* oe = specs[s].isC ? customExtWords(static_cast<const Custom*>(orig))
                                     : recordExtWords(static_cast<const Record*>(orig));
        TEST_ASSERT(std::memcmp(ce, oe, size_t(K) * 8) == 0);
        checkWide(h, specs[s].isC, specs[s].n, "original after promote " + nameOf(specs[s]));
        Allocator::instance().getRootSet().removeRoot(&h);
    }
}

/// Returns whether Elm's `==` finds `x` and `y` equal.
bool elmEqual(HPointer x, HPointer y) {
    return Elm_Kernel_Utils_equal(toHPtr(x), toHPtr(y)).toBits() ==
           Elm::Kernel::Export::encodeBoxedBool(true);
}

/// Checks `==` on two Customs of 2040 fields: equal when built alike, unequal when one Int whose kind is in an
/// extension word differs, equal when it is put back, and equal when a boxed Int in one is a raw Int of the same value
/// in the other.
void test_equality() { G1SyntheticHeapScope g1Synthetic;
    auto& a = initAllocator();
    const u32 n = CUSTOM_MAX_FIELDS;
    HPointer x = buildWide(true, n);
    a.getRootSet().addRoot(&x);
    HPointer y = buildWide(true, n);
    a.getRootSet().addRoot(&y);
    TEST_ASSERT(elmEqual(x, y));
    const std::vector<u8> kinds = kindsPattern(n, CUSTOM_HDR_SLOTS);
    Custom* cy = static_cast<Custom*>(a.resolve(y));
    u32 lastInt = 0;
    for (u32 i = 0; i < n; ++i) if (kinds[i] == 1) lastInt = i;
    TEST_ASSERT(lastInt >= CUSTOM_HDR_SLOTS);
    cy->values[lastInt].i += 1;
    TEST_ASSERT(!elmEqual(x, y));
    cy->values[lastInt].i -= 1;
    TEST_ASSERT(elmEqual(x, y));
    // Turn the last boxed slot into a raw Int of the same value. Its kind bits are 0, so setting the low one gives 1.
    u32 lastBoxed = 0;
    for (u32 i = CUSTOM_HDR_SLOTS; i < n; ++i) if (kinds[i] == 0) lastBoxed = i;
    TEST_ASSERT(lastBoxed >= CUSTOM_HDR_SLOTS);
    const u32 r = lastBoxed - CUSTOM_HDR_SLOTS;
    customExtWordsMut(cy)[r / SLOTS_PER_EXT_WORD] |= u64{1} << (2 * (r % SLOTS_PER_EXT_WORD));
    TEST_ASSERT(customSlotKind(cy, lastBoxed) == 1);
    cy->values[lastBoxed].i = 1000 + static_cast<i64>(lastBoxed);
    TEST_ASSERT(elmEqual(x, y));
    a.getRootSet().removeRoot(&y);
    a.getRootSet().removeRoot(&x);
}

/// Returns what `eco_print_value` prints for `v`.
std::string printed(HPointer v) {
    std::ostringstream out;
    void* prev = eco_set_output_stream(&out);
    eco_print_value(toHPtr(v));
    eco_set_output_stream(prev);
    return out.str();
}

/// Returns the text that slot `i` of a `buildWide` object should print as, if its kind is `kind`.
std::string expectedSlot(u32 i, u8 kind) {
    char buf[64];
    switch (kind) {
        case 0: std::snprintf(buf, sizeof buf, "%lld", 1000LL + i); break;
        case 1: std::snprintf(buf, sizeof buf, "%lld", 3LL * i); break;
        case 2: std::snprintf(buf, sizeof buf, "%g", static_cast<double>(i) + 0.5); break;
        default: std::snprintf(buf, sizeof buf, "'%c'", static_cast<int>('a' + i % 26)); break;
    }
    return buf;
}

/// Checks the exact text `eco_print_value` prints for a Custom of 30 fields and a Record of 40, each with one extension
/// word. It does not call the kernel function behind `Debug.toString`.
void test_debug_to_string() { G1SyntheticHeapScope g1Synthetic;
    initAllocator();
    {
        const u32 n = 30;
        const std::vector<u8> k = kindsPattern(n, CUSTOM_HDR_SLOTS);
        std::string want = "Ctor7 ";
        for (u32 i = 0; i < n; ++i) want += (i ? " " : "") + expectedSlot(i, k[i]);
        HPointer h = buildWide(true, n);
        TEST_ASSERT(printed(h) == want);
    }
    {
        const u32 n = 40;
        const std::vector<u8> k = kindsPattern(n, RECORD_HDR_SLOTS);
        std::string want = "{ ";
        for (u32 i = 0; i < n; ++i)
            want += (i ? ", " : "") + std::string("f") + std::to_string(i) + " = " + expectedSlot(i, k[i]);
        want += " }";
        HPointer h = buildWide(false, n);
        TEST_ASSERT(printed(h) == want);
    }
}

/// Checks that `body`, run in a forked child, ends it abnormally with the wide-object limit message on stderr. On
/// Windows it does nothing.
void expectLimitAbort(void (*body)()) {
#if defined(_WIN32)
    (void)body;
#else
    std::string err;
    const int st = runInChildCapture(body, err);
    TEST_ASSERT(abnormal(st));
    TEST_ASSERT(err.find("exceeds the wide-object limit") != std::string::npos);
#endif
}

/// Checks that a Custom of 2041 fields and a Record of 2048 made by the `alloc` functions, and a Record of 2048 made by
/// `eco_alloc_record`, end the process with the limit message. Checks nothing on Windows.
void test_release_abort_past_limits() { G1SyntheticHeapScope g1Synthetic;
    expectLimitAbort([] {
        initAllocator();
        std::vector<Unboxable> v(CUSTOM_MAX_FIELDS + 1);
        for (auto& u : v) u.i = 1;
        (void)alloc::custom(0, v, std::vector<u8>(v.size(), 1));
    });
    expectLimitAbort([] {
        initAllocator();
        std::vector<Unboxable> v(RECORD_MAX_FIELDS + 1);
        for (auto& u : v) u.i = 1;
        (void)alloc::record(v, std::vector<u8>(v.size(), 1));
    });
    expectLimitAbort([] {
        initAllocator();
        (void)eco_alloc_record(RECORD_MAX_FIELDS + 1, 0);
    });
}

/// Checks the field count, K and the size of Customs of 1 to 24 fields and Records of 1 to 32, all Ints: K is 0, and
/// the size is 16 bytes and 8 for each field. Also checks that `wideByteSize` gives that size.
void test_small_unchanged() { G1SyntheticHeapScope g1Synthetic;
    initAllocator();
    for (u32 n = 1; n <= RECORD_HDR_SLOTS; ++n) {
        for (bool isC : {true, false}) {
            if (isC && n > CUSTOM_HDR_SLOTS) continue;
            std::vector<Unboxable> v(n);
            for (auto& u : v) u.i = 5;
            HPointer h = isC ? alloc::custom(1, v, std::vector<u8>(n, 1)) : alloc::record(v, std::vector<u8>(n, 1));
            void* obj = Allocator::instance().resolve(h);
            TEST_ASSERT(getHeader(obj)->size == n);
            TEST_ASSERT(getHeader(obj)->unboxed == 0);
            TEST_ASSERT(getObjectSize(obj) == 16 + 8 * size_t(n));
            TEST_ASSERT(wideByteSize(isC ? Tag_Custom : Tag_Record, n) == 16 + 8 * size_t(n));
        }
    }
}

} // namespace

void registerWideObjectTests(Testing::TestSuite& suite) {
    suite.add(Testing::TestCase("wide: splitPhysicalSlots inverts n + extWords", test_split_inverts));
    suite.add(Testing::TestCase(
        "wide: builders and accessors round-trip (Custom 25/56/1100/2040, Record 33/64/1100/2047)",
        test_builders_round_trip));
    suite.add(Testing::TestCase("wide: survive serial minors, promotion, major and compaction", test_serial_gc));
    suite.add(Testing::TestCase("wide: parallel minor", test_parallel_minor));
    suite.add(Testing::TestCase("wide: YLOS forced (1100/2040/2047 fields)", test_ylos_forced));
    suite.add(Testing::TestCase("wide: large placement above the uniform cap is YLOS (D3)", test_nursery_large));
    suite.add(Testing::TestCase(
        "wide: region mode with concurrent tenuring and promotion_age 2 (CR-038 zap path)", test_region_k2));
    suite.add(Testing::TestCase("wide: concurrent mark t0 snapshot over a wide YLOS", test_conc_mark_wide_ylos));
    suite.add(Testing::TestCase("wide: CAF permanent copy", test_caf_permanent_copy));
    suite.add(Testing::TestCase("wide: equality", test_equality));
    suite.add(Testing::TestCase("wide: Debug.toString", test_debug_to_string));
    suite.add(Testing::TestCase("wide: release abort past limits", test_release_abort_past_limits));
    suite.add(Testing::TestCase("wide: small objects unchanged", test_small_unchanged));
}
