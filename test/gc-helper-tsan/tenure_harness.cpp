// Tests the core of the tenure job, `TenureWork.hpp`, without the allocator. A tenure job copies nursery survivors to
// the old generation, normally on a collector thread while Elm code carries on, so a mistake in it can show up as a
// data race, as an object copied twice or not at all, or as a result that depends on when the job was stopped. This
// program runs the job's exact engine over a synthetic heap, on the runtime's own `GCBackgroundGang` with one member,
// and checks the results against a trace of its own. Races are found only by building it with ThreadSanitizer: the
// program does not look for them itself, and a run is good when it exits with 0 and ThreadSanitizer has reported
// nothing.
//
// The synthetic heap is made of 8-byte words. An object is
//     word 0    a header: the tag in bits 0..4 (1 a node, 2 a list cell), the age in bit 8, the number of slots in
//               bits 32..63;
//     word 1    an id, unique within one built heap;
//     word 2..  the slots. A list cell has two, its head and then its tail.
// A slot holds 0 (null), an odd number (a constant) or the address of an object. Each object lives in one of these
// arenas:
//     tenuring  the objects the job is to copy, if they are reachable;
//     fresh     the mutator's newest objects. Their slots into the tenuring arena are heal slots: slots outside it
//               that must be redirected to the copies once the job is done;
//     old       objects of the old generation, which stay where they are;
//     YLOS      young large objects, which never move, but which the job must follow to the objects they refer to;
//     ageing    survivors younger than the tenuring ones. The job copies none of them. It marks those reachable from
//               its age starts, records each run of unmarked ones as a zap span, and adds the marked ones' slots into
//               the tenuring arena to the heal slots.
// The copies go to an arena of their own. Each job has a generation number, and a shadow entry per tenuring object
// says whether that object has been copied in that generation, and where to.
//
// The tests, all run by `main`, are:
//   - Stop and resume, on six heaps. A run that is never stopped gives the reference. The job is then run again with a
//     stop after every 1, 7 and 1000 items, resumed alternately on the gang's thread and the main thread. Every run
//     must pass `verify`, and must place its copies at the same sequence of addresses as the reference.
//   - Concurrent reader, on ten heaps. A second thread reads the headers and ids of the tenuring and ageing objects and
//     the fresh objects' heal slots while the gang runs the job. The job must finish and pass `verify`.
//   - Storm, 10,000 jobs unless the first argument gives another number. About half are told to stop, most at once and
//     the rest after a sleep for which a random 0 to 49 microseconds is asked, and any job left unfinished is finished
//     on the main thread. After each job no tenuring object's shadow entry may be BUSY in that job's generation, and
//     the number of forwarded objects must equal the engine's own count of copies.
// Heaps built from an even seed have ageing objects, the others have none.
//
// `verify` checks that the objects copied, and the young large objects reached, are those reachable from the starts
// and heal slots; that the forwarded objects number as many as the engine's count of copies; that each copy has its
// original's id; that no copy refers to the tenuring arena, and that a slot which did now refers to the child's copy;
// that no tenuring object's shadow entry is BUSY in the job's generation; and, for ageing objects, the number marked,
// which of them the zap spans cover, and the number of heal slots added.
//
// Among what is not tested:
//   - claiming shadow entries (`claim`, `waitPublished`). The exact engine never claims, so the checks for BUSY entries
//     cannot meet one left by a claim;
//   - in the storm, whether the right objects were copied, and anything about the ageing objects;
//   - the header of a copy, and, beyond their not referring to the tenuring arena, those of its slots whose originals
//     did not refer to it;
//   - that two runs with the same addresses put the same object at each: objects of equal size could be exchanged;
//   - that the reader, or the storm's stop, really overlaps the job;
//   - more than one ageing extent, ageing young large objects, young large objects reached before the job starts,
//     breadth-first order, constructor bits in a slot, and the abort for a child that is too young.
//
// Run as `tiny <seed> <jobs> <nten> <nfresh> <nold> <nylos> <nf> <stop %> <pace us>`, the program instead runs jobs
// over very small heaps, and in place of the merge that a real collection would do, rewrites the slots of the reached
// young large objects and the heal slots. In a trace build (`ECO_TLA_TRACE`, without ThreadSanitizer) it records the
// engine's events and its own, for checking against the TLA+ model of the tenure job, in the file named by
// `$ECO_TLA_TRACE_OUT`. If that variable is unset or empty, no file is written and the run can still pass. In other
// builds the same jobs run and nothing is recorded.

#include "GCHelperPool.hpp"
#include "TenureWork.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <sys/mman.h>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using namespace Elm;
namespace tw = Elm::tenurework;
#if ECO_TLA_TRACE_ENABLED
namespace tlatrace = Elm::tlatrace;
#endif

/// Prints `what` with the values `a` and `b`, whose meaning depends on `what`, and ends the process with status 1.
///
/// On the thread of a running gang it prints the message and then hangs, because `std::exit` runs
/// `GCBackgroundGang::stopAllAtExit`, which waits for the running episode. `Env::copy`, when the arena is full, and
/// `Env::abortYoungChild` can call it there.
[[noreturn]] static void fail(const char* what, uint64_t a = 0, uint64_t b = 0) {
    std::fprintf(stderr, "tenure_harness FAIL: %s (%llu, %llu)\n", what, (unsigned long long)a,
                 (unsigned long long)b);
    std::exit(1);
}

namespace {

/// The tags of the synthetic objects: a node, with any number of slots, and a list cell, with a head and a tail.
constexpr uint64_t kNode = 1, kCons = 2;
/// Returns the header of an object with tag `tag`, `n` slots and age 1.
inline uint64_t mkHeader(uint64_t tag, uint64_t n) { return tag | (1ull << 8) | (n << 32); }
/// Returns the tag in header `h`.
inline uint64_t hTag(uint64_t h) { return h & 31; }
/// Returns the number of slots in header `h`.
inline uint64_t hN(uint64_t h) { return h >> 32; }

/// A contiguous block of memory from which objects are allocated by advancing an offset.
///
/// `base` is null until `init`, and `top` is the number of bytes allocated so far. The memory is never unmapped.
struct Arena {
    char* base = nullptr;
    size_t cap = 0;
    size_t top = 0;
    /// Maps `bytes` bytes of zeroed memory for the arena, or fails the run. Call it once per arena, on one thread at a
    /// time.
    ///
    /// The whole block lies below 2^43, because a shadow entry has room only for such addresses.
    void init(size_t bytes) {
        static uintptr_t hint = 0x0400000000ull;   // 16 GiB, chosen to be in the low range TSan lets a program map
        void* p = MAP_FAILED;
        for (int tries = 0; tries < 256 && p == MAP_FAILED; ++tries) {
            p = mmap(reinterpret_cast<void*>(hint), bytes, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
            hint += (bytes + (1ull << 30)) & ~((1ull << 30) - 1);
        }
        if (p == MAP_FAILED || reinterpret_cast<uintptr_t>(p) + bytes > (1ull << 43)) fail("mmap");
        base = static_cast<char*>(p);
        cap = bytes;
        top = 0;
    }
    /// Allocates `words` words and returns the first, or fails the run if the arena is full. The memory is zero, and
    /// belongs to the caller until `reset`.
    uint64_t* alloc(size_t words) {
        if (top + words * 8 > cap) fail("arena full", top, cap);
        uint64_t* p = reinterpret_cast<uint64_t*>(base + top);
        top += words * 8;
        return p;
    }
    /// Returns whether `p` is in the part of the arena allocated so far.
    bool has(const void* p) const {
        const char* q = static_cast<const char*>(p);
        return q >= base && q < base + top;
    }
    /// Frees everything in the arena and zeroes it, so that the next allocations are at the same addresses again.
    void reset() {
        std::memset(base, 0, top);
        top = 0;
    }
};

/// Returns the slot word `w` as the address of an object. The result can be dereferenced only if `isPtr(w)`, and while
/// that object's arena is not reset.
inline uint64_t* obj(uint64_t w) { return reinterpret_cast<uint64_t*>(static_cast<uintptr_t>(w)); }
/// Returns whether the slot word `w` is an object's address, that is, neither null nor an odd constant.
inline bool isPtr(uint64_t w) { return w != 0 && (w & 7) == 0; }

/// The synthetic heap: the arenas, the objects in each, and the shadow entries and mark bits a job works on.
///
/// It is set up once with `init`, then filled by `build` or `buildTiny`. Filling it again reuses the same memory, so
/// every object pointer and slot address taken before is then stale.
struct Heap {
    /// The arenas. `dst` holds the copies; the file comment describes the others.
    Arena ten, fresh, old, ylos, dst, age;
    /// One shadow entry per 8-byte word of `ten`. Never cleared after `init`, so a job meets entries left by earlier
    /// generations, as it would in the runtime.
    std::vector<uint64_t> shadow;
    std::vector<uint64_t*> ten_objs, fresh_objs, old_objs, ylos_objs, age_objs;
    std::vector<uint64_t> age_bits;       ///< The job's mark bits, one per 8-byte word of `age`.
    uint32_t gen = 0;                     ///< The generation of the current job.
    std::mt19937_64 rng;

    /// Maps the arenas and creates the shadow entries and mark bits, all zero.
    void init() {
        ten.init(64ull << 20);
        fresh.init(16ull << 20);
        old.init(4ull << 20);
        ylos.init(4ull << 20);
        dst.init(96ull << 20);
        age.init(8ull << 20);
        shadow.assign((64ull << 20) / 8, 0);
        age_bits.assign((8ull << 20) / 8 / 64, 0);
    }
    /// Returns a random value for a slot: usually a tenuring object, less often null, a constant, an old object or a
    /// young large object, and a fresh object only if `allow_fresh` is set. An arena with no objects yet is passed over
    /// in favour of the choices after it, and the result is null if there is nothing to choose.
    uint64_t pickTarget(bool allow_fresh) {
        const uint64_t r = rng() % 100;
        if (r < 8) return 0;
        if (r < 14) return (rng() % 1000) * 2 + 1;   // odd = a constant
        if (r < 20 && !old_objs.empty()) return reinterpret_cast<uint64_t>(old_objs[rng() % old_objs.size()]);
        if (r < 24 && !ylos_objs.empty()) return reinterpret_cast<uint64_t>(ylos_objs[rng() % ylos_objs.size()]);
        if (allow_fresh && r < 30 && !fresh_objs.empty())
            return reinterpret_cast<uint64_t>(fresh_objs[rng() % fresh_objs.size()]);
        if (!ten_objs.empty()) return reinterpret_cast<uint64_t>(ten_objs[rng() % ten_objs.size()]);
        return 0;
    }
    /// Replaces the contents of the heap with a random one decided by `seed`, and moves on to the next generation. The
    /// same seed gives the same objects at the same addresses.
    ///
    /// The heap has 200 old objects; 20,000 to 29,999 tenuring nodes of 0 to 8 slots, which may share children and
    /// form cycles; three lists of 10,000 tenuring cells; 40 young large objects of 1 to 30 slots; for an even seed,
    /// 6,000 ageing objects of 0 to 4 slots; and 3,000 fresh objects of 1 to 4 slots. Old objects refer to nothing. No
    /// object refers to a fresh one, and only ageing objects refer to ageing ones.
    void build(uint64_t seed) {
        rng.seed(seed);
        ten.reset(); fresh.reset(); old.reset(); ylos.reset(); dst.reset(); age.reset();
        ten_objs.clear(); fresh_objs.clear(); old_objs.clear(); ylos_objs.clear(); age_objs.clear();
        uint64_t id = 1;
        for (int i = 0; i < 200; ++i) {
            uint64_t* o = old.alloc(3);
            o[0] = mkHeader(kNode, 1); o[1] = id++; o[2] = 0;
            old_objs.push_back(o);
        }
        // The nodes' slots are filled in once every tenuring object exists, so that they can form cycles.
        const int nodes = 20000 + static_cast<int>(rng() % 10000);
        for (int i = 0; i < nodes; ++i) {
            const uint64_t k = rng() % 9;
            uint64_t* o = ten.alloc(2 + k);
            o[0] = mkHeader(kNode, k); o[1] = id++;
            for (uint64_t j = 0; j < k; ++j) o[2 + j] = 0;
            ten_objs.push_back(o);
        }
        // Every third cell has a constant as its head, the others a tenuring node.
        for (int c = 0; c < 3; ++c) {
            uint64_t* prev = nullptr;
            for (int i = 0; i < 10000; ++i) {
                uint64_t* o = ten.alloc(4);
                o[0] = mkHeader(kCons, 2); o[1] = id++;
                o[2] = (i % 3 == 0) ? 7 : reinterpret_cast<uint64_t>(ten_objs[rng() % nodes]);
                o[3] = 0;
                if (prev) prev[3] = reinterpret_cast<uint64_t>(o);
                prev = o;
                ten_objs.push_back(o);
            }
        }
        for (int i = 0; i < 40; ++i) {
            const uint64_t k = 1 + rng() % 30;
            uint64_t* y = ylos.alloc(2 + k);
            y[0] = mkHeader(kNode, k); y[1] = id++;
            ylos_objs.push_back(y);
        }
        for (uint64_t* y : ylos_objs)
            for (uint64_t j = 0; j < hN(y[0]); ++j) y[2 + j] = pickTarget(false);
        for (int i = 0; i < nodes; ++i) {
            uint64_t* o = ten_objs[i];
            for (uint64_t j = 0; j < hN(o[0]); ++j) o[2 + j] = pickTarget(false);
        }
        if (seed % 2 == 0) {
            for (int i = 0; i < 6000; ++i) {
                const uint64_t k = rng() % 5;
                uint64_t* o = age.alloc(2 + k);
                o[0] = mkHeader(kNode, k); o[1] = id++;
                age_objs.push_back(o);
            }
            for (uint64_t* o : age_objs) {
                for (uint64_t j = 0; j < hN(o[0]); ++j) {
                    const uint64_t r = rng() % 10;
                    o[2 + j] = r < 4 ? reinterpret_cast<uint64_t>(age_objs[rng() % age_objs.size()])
                                     : pickTarget(false);
                }
            }
        }
        for (int i = 0; i < 3000; ++i) {
            const uint64_t k = 1 + rng() % 4;
            uint64_t* f = fresh.alloc(2 + k);
            f[0] = mkHeader(kNode, k); f[1] = id++;
            for (uint64_t j = 0; j < k; ++j) f[2 + j] = pickTarget(false);
            fresh_objs.push_back(f);
        }
        ++gen;
    }
};

#if ECO_TLA_TRACE_ENABLED
// In a trace an object is named by a number, as in the model: 100 + i for the tenuring object with index i, 200 + i
// for a fresh one, 300 + i for an old one, 400 + i for a young large one, and 1000 + n for the n-th copy of the whole
// run, counting from 1. A null or constant slot is 0. With more than 100 objects of a kind two objects can have the
// same number, and nothing checks for that.

/// The heap being traced, or null when no tiny run has set it. Not owned; it must outlive the trace.
Heap* g_trace_heap = nullptr;
/// The size in words of every object of the tiny heap.
size_t g_tiny_words = 0;
/// The number of the latest copy made at each address. The gang's thread and the main thread both use it, one at a
/// time.
std::unordered_map<const void*, int64_t> g_copy_id;
/// The number of copies made so far in the whole run.
int64_t g_copies = 0;

/// Returns the index of the tiny object at `p` among those of arena `a`, which must hold it.
int64_t tinyIndex(const Arena& a, const void* p) {
    return static_cast<int64_t>((static_cast<const char*>(p) - a.base) / static_cast<std::ptrdiff_t>(g_tiny_words * 8));
}
/// Returns the number that names the object at `p` in the trace, 0 for null, or -1 if `p` is not an object of the
/// traced heap or a copy. `g_trace_heap` must be set.
int64_t traceObjId(const void* p) {
    if (p == nullptr) return 0;
    Heap& h = *g_trace_heap;
    if (h.ten.has(p)) return 100 + tinyIndex(h.ten, p);
    if (h.fresh.has(p)) return 200 + tinyIndex(h.fresh, p);
    if (h.old.has(p)) return 300 + tinyIndex(h.old, p);
    if (h.ylos.has(p)) return 400 + tinyIndex(h.ylos, p);
    auto it = g_copy_id.find(p);
    return it != g_copy_id.end() ? it->second : -1;
}
#endif

/// The heap side that `tenurework::SerialEngine` asks for, over the synthetic heap. That class says what each function
/// must do; the comments here say what is particular to this heap.
///
/// It refers to the heap and to `layout` without owning them, and must not outlive them.
struct Env {
    Heap& h;
    std::vector<uintptr_t>* layout = nullptr;   ///< Where `copy` appends each copy's address; null to record nothing.
    /// Returns the object that slot word `w` refers to, or null for a null or a constant.
    void* target(uint64_t w) const { return isPtr(w) ? obj(w) : nullptr; }
    /// Returns the slot word for `o` with the constructor bits, 43 to 52, of `old`. No slot of this heap has any set.
    uint64_t word(uint64_t old, const void* o) const {
        return reinterpret_cast<uint64_t>(o) | (old & (0x3FFULL << 43));
    }
    /// Returns whether `p` is in the tenuring arena.
    bool inTenuring(const void* p) const { return h.ten.has(p); }
    /// Returns whether `p` is in the young large objects' arena.
    bool ylosMaybe(const void* p) const { return h.ylos.has(p); }
    /// Returns whether `p` is in the fresh arena, which nothing the job follows should refer to.
    bool youngElsewhere(const void* p) const { return h.fresh.has(p); }
    /// Returns the shadow entry of the tenuring object `o`, valid while the heap exists.
    uint64_t* shadow(const void* o) const {
        return &h.shadow[static_cast<size_t>(static_cast<const char*>(o) - h.ten.base) >> 3];
    }
    /// Returns the generation of the current job.
    uint32_t gen() const { return h.gen; }
    /// Returns the size of `o` in bytes, from its header.
    size_t sizeOf(const void* o) const { return (2 + hN(*static_cast<const uint64_t*>(o))) * 8; }
    /// Copies the `size` bytes of `o` to the next free place in the copies' arena, with age 0, and returns the copy,
    /// which is valid until that arena is reset. Fails the run if the arena is full.
    void* copy(const void* o, size_t size) {
        uint64_t* d = h.dst.alloc(size / 8);
        std::memcpy(d, o, size);
        d[0] &= ~(1ull << 8);
        if (layout) layout->push_back(reinterpret_cast<uintptr_t>(d));
        ECO_TLA_TRACE_ONLY(if (g_trace_heap != nullptr) g_copy_id[d] = 1000 + ++g_copies;)
        return d;
    }
    /// Calls `f` with the address of each slot of `o`, whatever the slot holds.
    template <class F> void forEachChildSlot(void* o, F&& f) {
        uint64_t* p = static_cast<uint64_t*>(o);
        for (uint64_t j = 0; j < hN(p[0]); ++j) f(&p[2 + j]);
    }
    /// Returns the tail slot of `o` if it is a list cell, else null. The slot is part of `o`.
    uint64_t* consTail(void* o) const {
        uint64_t* p = static_cast<uint64_t*>(o);
        return hTag(p[0]) == kCons ? &p[3] : nullptr;
    }
    /// Returns the head slot of `o` if it is a list cell, else null. The slot is part of `o`, and may hold a constant,
    /// which `target` then ignores.
    uint64_t* consHead(void* o) const {
        uint64_t* p = static_cast<uint64_t*>(o);
        return hTag(p[0]) == kCons ? &p[2] : nullptr;
    }
    /// Fails the run: a followed object refers to a fresh one.
    [[noreturn]] void abortYoungChild(const void*, const void*) const { fail("young child (TV6)"); }

    // The mark and sweep phases. The whole ageing arena is one ageing extent, with index 0.

    /// Returns 0 if `p` is in the ageing arena, else -1.
    int ageIndex(const void* p) const { return h.age.has(p) ? 0 : -1; }
    /// Sets the mark bit of the ageing object `o`, and returns whether it was clear.
    bool markAge(int, const void* o) const {
        const size_t g = static_cast<size_t>(static_cast<const char*>(o) - h.age.base) >> 3;
        uint64_t& w = h.age_bits[g >> 6];
        const uint64_t m = uint64_t{1} << (g & 63);
        if (w & m) return false;
        w |= m;
        return true;
    }
    /// Returns whether the mark bit of the ageing object `o` is set.
    bool isMarkedAge(int, const void* o) const {
        const size_t g = static_cast<size_t>(static_cast<const char*>(o) - h.age.base) >> 3;
        return (h.age_bits[g >> 6] >> (g & 63)) & 1;
    }
    /// Returns the start of the ageing arena.
    char* ageBase(unsigned) const { return h.age.base; }
    /// Returns the end of the allocated part of the ageing arena.
    char* ageTop(unsigned) const { return h.age.base + h.age.top; }
    /// Returns false: this heap has no ageing young large objects.
    bool ageYlosMaybe(const void*) const { return false; }
    /// Returns the ageing arena's mark bits, valid while the heap exists.
    const uint64_t* ageBits(unsigned) const { return h.age_bits.data(); }
};

/// Sets `st` up for a new job over `h`, with random choices decided by `seed`. `st` then refers to objects and slots of
/// `h`, so it is of use only until `h` is built again.
///
/// The starts are 50 tenuring objects, possibly repeated. The heal slots are all the fresh objects' slots into the
/// tenuring arena, and every young large object is in the snapshot, none yet reached. If `h` has ageing objects, 40 of
/// them, possibly repeated, are the age starts. The ageing arena's mark bits are cleared. The test hooks in `st` are
/// left alone.
void makeJob(Heap& h, tw::SerialState& st, uint64_t seed) {
    std::mt19937_64 r(seed);
    st.starts.clear();
    st.heal.clear();
    for (int i = 0; i < 50; ++i) st.starts.push_back(h.ten_objs[r() % h.ten_objs.size()]);
    for (uint64_t* f : h.fresh_objs)
        for (uint64_t j = 0; j < hN(f[0]); ++j)
            if (h.ten.has(obj(f[2 + j]))) st.heal.push_back(&f[2 + j]);
    st.ylos.clear();
    std::vector<uint64_t*> ys = h.ylos_objs;
    std::sort(ys.begin(), ys.end());
    for (uint64_t* y : ys)
        st.ylos.push_back(tw::YlosEntry{reinterpret_cast<const char*>(y),
                                        reinterpret_cast<const char*>(y) + (2 + hN(y[0])) * 8});
    st.reached.assign(st.ylos.size(), 0);
    st.age_starts.clear();
    st.n_age = 0;
    std::fill(h.age_bits.begin(), h.age_bits.end(), 0);
    if (!h.age_objs.empty()) {
        for (int i = 0; i < 40; ++i) st.age_starts.push_back(h.age_objs[r() % h.age_objs.size()]);
        st.n_age = 1;
    }
    st.clearProgress();
}

/// Checks the result of the finished job `st` against a trace of `h` made here, failing the run at the first
/// difference, then rewrites every heal slot to refer to the copy, failing if there is none. Call it once per job, with
/// no other thread using `h` or `st`: the trace reads the heal slots as they were before the rewriting.
///
/// Ageing objects are checked by the number marked, by the zap spans, and by the number of heal slots added, not by
/// which slots those are. The trace that decides which young large objects should have been reached does not count
/// references from ageing objects, which the engine does follow; the check therefore relies on such an object being
/// reachable in another way too.
void verify(Heap& h, tw::SerialState& st) {
    if (st.n_age != 0) {
        std::unordered_set<uint64_t*> areach;
        std::vector<uint64_t*> as;
        for (void* s : st.age_starts) if (areach.insert(static_cast<uint64_t*>(s)).second) as.push_back(static_cast<uint64_t*>(s));
        size_t heal_expect = 0;
        while (!as.empty()) {
            uint64_t* o = as.back();
            as.pop_back();
            for (uint64_t j = 0; j < hN(o[0]); ++j) {
                const uint64_t w = o[2 + j];
                if (!isPtr(w)) continue;
                if (h.age.has(obj(w))) { if (areach.insert(obj(w)).second) as.push_back(obj(w)); }
                else if (h.ten.has(obj(w))) ++heal_expect;
            }
        }
        if (st.age_marked != areach.size()) fail("(i) marked != reachable ageing objects", st.age_marked, areach.size());
        // The spans must be in address order and not overlap. An unmarked object must lie within one span, and a
        // marked one must touch none.
        for (size_t i = 1; i < st.zap.size(); ++i)
            if (st.zap[i].p < st.zap[i - 1].p + st.zap[i - 1].bytes) fail("(j) zap spans overlap");
        for (uint64_t* o : h.age_objs) {
            const char* lo = reinterpret_cast<const char*>(o);
            const char* hi = lo + (2 + hN(o[0])) * 8;
            auto it = std::upper_bound(st.zap.begin(), st.zap.end(), lo,
                                       [](const char* q, const tw::Span& sp) { return q < sp.p; });
            bool covered = false, touched = false;
            if (it != st.zap.begin()) {
                const tw::Span& sp = *(it - 1);
                covered = lo >= sp.p && hi <= sp.p + sp.bytes;
                touched = lo < sp.p + sp.bytes;
            }
            if (it != st.zap.end() && it->p < hi) touched = true;
            if (areach.count(o) != 0 ? touched : !covered) fail("(j) zap spans != unmarked ageing objects");
        }
        if (st.age_heal != heal_expect) fail("(k) heal slots from the mark", st.age_heal, heal_expect);
    }
    std::unordered_set<uint64_t*> reach;
    std::vector<uint64_t*> stack;
    std::unordered_set<uint64_t*> ylos_seen;
    auto visit = [&](uint64_t w) {
        if (!isPtr(w)) return;
        uint64_t* o = obj(w);
        if (h.ten.has(o)) { if (reach.insert(o).second) stack.push_back(o); }
        else if (h.ylos.has(o)) { if (ylos_seen.insert(o).second) stack.push_back(o); }
    };
    for (void* s : st.starts) visit(reinterpret_cast<uint64_t>(s));
    for (uint64_t* s : st.heal) visit(*s);
    while (!stack.empty()) {
        uint64_t* o = stack.back();
        stack.pop_back();
        for (uint64_t j = 0; j < hN(o[0]); ++j) visit(o[2 + j]);
    }
    uint64_t fwd = 0;
    for (uint64_t* o : h.ten_objs) {
        const uint64_t e = h.shadow[static_cast<size_t>(reinterpret_cast<char*>(o) - h.ten.base) >> 3];
        if (tw::genOf(e) == h.gen && tw::stateOf(e) == tw::kStateBusy) fail("(d) BUSY left");
        char* d = tw::fwdOf(e, h.gen);
        const bool live = reach.count(o) != 0;
        if (live != (d != nullptr)) fail("(a) promoted set != reachable set", live, d != nullptr);
        if (!d) continue;
        ++fwd;
        uint64_t* c = reinterpret_cast<uint64_t*>(d);
        if (c[1] != o[1]) fail("(e) payload changed", c[1], o[1]);
        for (uint64_t j = 0; j < hN(c[0]); ++j) {
            const uint64_t w = c[2 + j];
            if (isPtr(w) && h.ten.has(obj(w))) fail("(c) a copy points into the tenuring arena");
            if (isPtr(o[2 + j]) && h.ten.has(obj(o[2 + j]))) {
                if (reinterpret_cast<char*>(w) != tw::fwdOf(h.shadow[(static_cast<size_t>(
                        reinterpret_cast<char*>(obj(o[2 + j])) - h.ten.base)) >> 3], h.gen))
                    fail("(c) a copy's child is not the copy of the original's child");
            }
        }
    }
    if (fwd != st.tenured) fail("(b) forwarded != tenured", fwd, st.tenured);
    if (h.dst.top / 8 < fwd * 2) fail("(b) copies");
    for (size_t k = 0; k < st.ylos.size(); ++k) {
        const bool seen = ylos_seen.count(reinterpret_cast<uint64_t*>(const_cast<char*>(st.ylos[k].obj))) != 0;
        if (seen != (st.reached[k] != 0)) fail("(a) YLOS reached set", seen, st.reached[k]);
    }
    for (uint64_t* s : st.heal) {
        char* d = tw::fwdOf(h.shadow[static_cast<size_t>(reinterpret_cast<char*>(obj(*s)) - h.ten.base) >> 3], h.gen);
        if (!d) fail("heal target not forwarded");
        *s = reinterpret_cast<uint64_t>(d);
    }
}

/// What one launch of the gang needs to run a job. It owns nothing. Everything it points to, and the context itself,
/// must stay valid until the launch has been joined.
struct CollectorCtx {
    Heap* h;
    tw::SerialState* st;
    std::vector<uintptr_t>* layout;   ///< As `Env::layout`; may be null.
    std::atomic<bool>* stop;          ///< The stop flag the engine reads between items.
};

/// Runs the job of the `CollectorCtx` at `ctx` on the gang's thread, until it is done or stopped. How it ended is left
/// in the job's state.
void collectorEntry(void* ctx, unsigned) {
    CollectorCtx* c = static_cast<CollectorCtx*>(ctx);
    Env env{*c->h, c->layout};
    (void)tw::tenureDrainSerial(*c->st, env, c->stop);
}

// ---- The tiny mode ----------------------------------------------------------

/// The shape of a tiny heap: the numbers of tenuring, fresh, old and young large objects, and `nf`, the number of slots
/// in every object.
struct TinyCfg {
    int nten, nfresh, nold, nylos, nf;
};

/// Replaces the contents of `h` with the tiny heap of job `k`, sets `st` up for that job, and returns the job as a JSON
/// object for the trace header. The heap is decided by `seed`, `k` and `c`, and starts at the same addresses for
/// every job. `h.gen` is left for the caller to set. `st` is of use until `h` is built again.
///
/// Every object is a node. Old objects refer to nothing; no object refers to a fresh one, and no fresh object to a
/// young large one. There are 0 to 2 starts, and no ageing objects. `c.nten` must not be 0.
///
/// The JSON names objects by the numbers a trace uses, with 0 for null or a constant. A heal slot is given as the fresh
/// object's index, from 0, and the slot's number, from 1.
std::string buildTiny(Heap& h, const TinyCfg& c, uint64_t seed, uint64_t k, tw::SerialState& st) {
    std::mt19937_64 r(seed * 1000003ull + k);
    h.ten.reset(); h.fresh.reset(); h.old.reset(); h.ylos.reset(); h.dst.reset(); h.age.reset();
    h.ten_objs.clear(); h.fresh_objs.clear(); h.old_objs.clear(); h.ylos_objs.clear(); h.age_objs.clear();
    const uint64_t nf = static_cast<uint64_t>(c.nf);
    uint64_t id = 1;
    auto mk = [&](Arena& a, std::vector<uint64_t*>& v, int n) {
        for (int i = 0; i < n; ++i) {
            uint64_t* o = a.alloc(2 + nf);
            o[0] = mkHeader(kNode, nf); o[1] = id++;
            for (uint64_t j = 0; j < nf; ++j) o[2 + j] = 0;
            v.push_back(o);
        }
    };
    mk(h.old, h.old_objs, c.nold);
    mk(h.ten, h.ten_objs, c.nten);
    mk(h.ylos, h.ylos_objs, c.nylos);
    mk(h.fresh, h.fresh_objs, c.nfresh);
    auto any = [&](const std::vector<uint64_t*>& v) { return reinterpret_cast<uint64_t>(v[r() % v.size()]); };
    // Picks a slot's value: most often a tenuring object, else null, a constant, an old object or, unless the slot is
    // a fresh object's, a young large one.
    auto pick = [&](bool fresh_holder) -> uint64_t {
        const uint64_t x = r() % 10;
        if (x < 2) return 0;
        if (x == 2) return 7;
        if (x == 3 && !h.old_objs.empty()) return any(h.old_objs);
        if (x == 4 && !fresh_holder && !h.ylos_objs.empty()) return any(h.ylos_objs);
        return any(h.ten_objs);
    };
    for (uint64_t* o : h.ten_objs) for (uint64_t j = 0; j < nf; ++j) o[2 + j] = pick(false);
    for (uint64_t* o : h.ylos_objs) for (uint64_t j = 0; j < nf; ++j) o[2 + j] = pick(false);
    for (uint64_t* o : h.fresh_objs) for (uint64_t j = 0; j < nf; ++j) o[2 + j] = pick(true);
    st.starts.clear();
    st.heal.clear();
    const int ns = static_cast<int>(r() % 3);
    for (int i = 0; i < ns; ++i) st.starts.push_back(h.ten_objs[r() % h.ten_objs.size()]);
    for (uint64_t* f : h.fresh_objs)
        for (uint64_t j = 0; j < nf; ++j)
            if (isPtr(f[2 + j]) && h.ten.has(obj(f[2 + j]))) st.heal.push_back(&f[2 + j]);
    st.ylos.clear();
    for (uint64_t* y : h.ylos_objs)   // allocated in address order, so already sorted
        st.ylos.push_back(tw::YlosEntry{reinterpret_cast<const char*>(y),
                                        reinterpret_cast<const char*>(y) + (2 + nf) * 8});
    st.reached.assign(st.ylos.size(), 0);
    st.age_starts.clear();
    st.n_age = 0;
    st.clearProgress();
    auto idOf = [&](uint64_t w) -> int64_t {
        if (!isPtr(w)) return 0;
        const void* p = obj(w);
        const int64_t words = static_cast<int64_t>(2 + nf) * 8;
        if (h.ten.has(p)) return 100 + (static_cast<const char*>(p) - h.ten.base) / words;
        if (h.old.has(p)) return 300 + (static_cast<const char*>(p) - h.old.base) / words;
        if (h.ylos.has(p)) return 400 + (static_cast<const char*>(p) - h.ylos.base) / words;
        fail("tiny: a slot outside the arenas");
    };
    auto cells = [&](const std::vector<uint64_t*>& v) {
        std::string s = "[";
        for (size_t i = 0; i < v.size(); ++i) {
            s += i ? ",[" : "[";
            for (uint64_t j = 0; j < nf; ++j) s += (j ? "," : "") + std::to_string(idOf(v[i][2 + j]));
            s += "]";
        }
        return s + "]";
    };
    std::string js = "{\"gen\":" + std::to_string(k) + ",\"ten\":" + cells(h.ten_objs) +
                     ",\"fresh\":" + cells(h.fresh_objs) + ",\"ylos\":" + cells(h.ylos_objs) + ",\"starts\":[";
    for (size_t i = 0; i < st.starts.size(); ++i)
        js += (i ? "," : "") + std::to_string(idOf(reinterpret_cast<uint64_t>(st.starts[i])));
    js += "],\"heal\":[";
    for (size_t i = 0; i < st.heal.size(); ++i) {
        const size_t off = static_cast<size_t>(reinterpret_cast<char*>(st.heal[i]) - h.fresh.base);
        js += (i ? ",[" : "[") + std::to_string(off / ((2 + nf) * 8)) + "," +
              std::to_string((off % ((2 + nf) * 8)) / 8 - 1) + "]";
    }
    return js + "]}";
}

/// Runs the tiny mode with the program's arguments, which the file comment lists, and returns the exit status: 0, or 2
/// after printing the usage if the number of arguments is wrong. A failure found on the main thread by the harness's
/// own checks ends the process with status 1.
///
/// Each of the `<jobs>` jobs gets a heap of its own and runs on the gang, which sleeps `<pace us>` microseconds after
/// each item. In about `<stop %>` percent of jobs the main thread waits for a random time and then stops the gang. A
/// job left unfinished is finished on the main thread. The slots of the reached young large objects, and the heal
/// slots, are then rewritten to refer to the copies.
///
/// The run fails if a slot to be rewritten refers to a tenuring object that was not copied, or if a tenuring object's
/// shadow entry is left BUSY in the job's generation. The check for BUSY finds nothing in a job numbered above
/// `tenurework::kGenMask`, because an entry holds only the low bits of the generation. Whether the objects copied are
/// the right ones is left to the check of the trace, so a build without tracing does not find out.
int tinyMain(int argc, char** argv) {
    if (argc != 11) {
        std::fprintf(stderr, "usage: %s tiny <seed> <jobs> <nten> <nfresh> <nold> <nylos> <nf> <stop %%> <pace us>\n",
                     argv[0]);
        return 2;
    }
    const uint64_t seed = std::strtoull(argv[2], nullptr, 10);
    const uint64_t jobs = std::strtoull(argv[3], nullptr, 10);
    const TinyCfg c{std::atoi(argv[4]), std::atoi(argv[5]), std::atoi(argv[6]), std::atoi(argv[7]), std::atoi(argv[8])};
    const unsigned stop_pct = static_cast<unsigned>(std::atoi(argv[9]));
    const unsigned pace = static_cast<unsigned>(std::atoi(argv[10]));
    if (jobs < 1 || c.nten < 1 || c.nfresh < 0 || c.nold < 0 || c.nylos < 0 || c.nf < 1 || c.nf > 4)
        fail("tiny: bad arguments");
    static Heap h;
    h.init();
    gc::GCBackgroundGang::Options opt;
    opt.members = 1;
    opt.name = "eco-tenure";
    gc::GCBackgroundGang gang(opt);
#if ECO_TLA_TRACE_ENABLED
    tlatrace::nameThread("mut", -1);
    g_trace_heap = &h;
    g_tiny_words = static_cast<size_t>(2 + c.nf);
    tlatrace::setObjId(&traceObjId);
    {
        // The header describes every job's heap, so each is built here once and again when it runs.
        std::string hdr = "{\"model\":\"M5\",\"scenario\":\"tiny\",\"seed\":" + std::to_string(seed) +
                          ",\"nf\":" + std::to_string(c.nf) + ",\"slot0\":16,\"stride\":8" +
                          ",\"nten\":" + std::to_string(c.nten) + ",\"nfresh\":" + std::to_string(c.nfresh) +
                          ",\"nold\":" + std::to_string(c.nold) + ",\"nylos\":" + std::to_string(c.nylos) +
                          ",\"njobs\":" + std::to_string(jobs) + ",\"jobs\":[";
        for (uint64_t k = 1; k <= jobs; ++k) {
            tw::SerialState tmp;
            hdr += (k > 1 ? "," : "") + buildTiny(h, c, seed, k, tmp);
        }
        tlatrace::begin(hdr + "]}", "");
    }
#endif
    std::mt19937_64 r(seed ^ 0x7E4E7E4Eull);
    uint64_t stops = 0, helps = 0;
    for (uint64_t k = 1; k <= jobs; ++k) {
        tw::SerialState st;
        (void)buildTiny(h, c, seed, k, st);
        h.gen = static_cast<uint32_t>(k);
        st.test_sleep_us_per_item = pace;
        std::atomic<bool> stop{false};
        CollectorCtx cc{&h, &st, nullptr, &stop};
        ECO_TLA_TRACE("job", "k", k);
        gang.launch(&collectorEntry, &cc, &stop);
        if (r() % 100 < stop_pct) {
            const uint64_t d = r() % (static_cast<uint64_t>(pace) * static_cast<uint64_t>(c.nten + 2) + 1);
            if (d != 0) std::this_thread::sleep_for(std::chrono::microseconds(d));
            ECO_TLA_TRACE("tstopreq", "put", tlatrace::key("S", &stop, static_cast<int64_t>(k)));
            gang.stopAndJoin();
            ++stops;
        } else {
            gang.join();
        }
        st.test_sleep_us_per_item = 0;
        if (!st.done()) {
            Env env{h, nullptr};
            if (tw::tenureDrainSerial(st, env, nullptr) != tw::DrainResult::Done) fail("tiny: help not done");
            ++helps;
        }
        // This follows the order of the runtime's merge (`NurserySpace::mergeJob`): the reached young large objects'
        // slots, then the heal slots. Every tenuring object's shadow entry is then recorded for the model to compare.
        ECO_TLA_TRACE("tmerge", "k", k);
        auto fwd = [&](uint64_t w) -> char* {
            char* d = tw::fwdOf(h.shadow[static_cast<size_t>(reinterpret_cast<char*>(obj(w)) - h.ten.base) >> 3], h.gen);
            if (d == nullptr) fail("tiny: TV1, no forwarding at the merge", k);
            return d;
        };
        for (size_t y = 0; y < st.ylos.size(); ++y) {
            if (!st.reached[y]) continue;
            uint64_t* yo = reinterpret_cast<uint64_t*>(const_cast<char*>(st.ylos[y].obj));
            for (uint64_t j = 0; j < static_cast<uint64_t>(c.nf); ++j) {
                if (!isPtr(yo[2 + j]) || !h.ten.has(obj(yo[2 + j]))) continue;
                yo[2 + j] = reinterpret_cast<uint64_t>(fwd(yo[2 + j]));
                ECO_TLA_TRACE("tyres", "par", tlatrace::obj(yo), "off", static_cast<int64_t>(16 + 8 * j),
                              "val", tlatrace::obj(obj(yo[2 + j])));
            }
        }
        for (uint64_t* s : st.heal) {
            if (!isPtr(*s) || !h.ten.has(obj(*s))) continue;
            *s = reinterpret_cast<uint64_t>(fwd(*s));
            ECO_TLA_TRACE_ONLY(const size_t off = static_cast<size_t>(reinterpret_cast<char*>(s) - h.fresh.base);)
            ECO_TLA_TRACE_ONLY(uint64_t* holder = reinterpret_cast<uint64_t*>(h.fresh.base + (off / (g_tiny_words * 8)) * g_tiny_words * 8);)
            ECO_TLA_TRACE("theal", "par", tlatrace::obj(holder),
                          "off", static_cast<int64_t>(reinterpret_cast<char*>(s) - reinterpret_cast<char*>(holder)),
                          "val", tlatrace::obj(obj(*s)));
        }
        for (uint64_t* o : h.ten_objs) {
            const uint64_t e = h.shadow[static_cast<size_t>(reinterpret_cast<char*>(o) - h.ten.base) >> 3];
            if (tw::genOf(e) == h.gen && tw::stateOf(e) == tw::kStateBusy) fail("tiny: BUSY left");
            ECO_TLA_TRACE("tshadow", "obj", tlatrace::obj(o), "st", tw::stateOf(e), "g", tw::genOf(e),
                          "dst", tlatrace::obj(tw::fwdOf(e, h.gen)));
            (void)e;
        }
    }
#if ECO_TLA_TRACE_ENABLED
    if (!tlatrace::end(nullptr)) fail("writing the trace");
#endif
    std::printf("tenure_harness PASS (tiny seed %llu, %llu jobs, %llu stops, %llu helps)\n",
                (unsigned long long)seed, (unsigned long long)jobs, (unsigned long long)stops,
                (unsigned long long)helps);
    return 0;
}

}  // namespace

/// Runs the tiny mode if the first argument is `tiny`, and otherwise the three tests the file comment lists, and
/// returns the exit status, 0 if everything passed. A failure found on the main thread by the harness's own checks ends
/// the process with status 1.
///
/// Without `tiny`, the first argument is the number of storm jobs, 10,000 if absent. The storm runs in batches of 500
/// over one heap each, and a number above 500 is rounded down to whole batches. Zero, a negative number or text that is
/// not a number runs no storm jobs, and the run can still pass.
int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "tiny") == 0) return tinyMain(argc, argv);
    const int storm = argc > 1 ? std::atoi(argv[1]) : 10000;
    Heap h;
    h.init();
    gc::GCBackgroundGang::Options opt;
    opt.members = 1;
    gc::GCBackgroundGang gang(opt);

    // Stop and resume.
    for (uint64_t seed = 1; seed <= 6; ++seed) {
        std::vector<uintptr_t> ref_layout;
        {
            h.build(seed);
            tw::SerialState st;
            makeJob(h, st, seed);
            Env env{h, &ref_layout};
            if (tw::tenureDrainSerial(st, env, nullptr) != tw::DrainResult::Done) fail("ref not done");
            verify(h, st);
        }
        for (uint64_t k : {1ull, 7ull, 1000ull}) {
            h.build(seed);
            --h.gen; ++h.gen;
            tw::SerialState st;
            makeJob(h, st, seed);
            std::vector<uintptr_t> layout;
            std::atomic<bool> stop{false};
            CollectorCtx cc{&h, &st, &layout, &stop};
            bool on_gang = true;
            while (!st.done()) {
                st.test_stop_after = st.items + k;
                if (on_gang) {
                    gang.launch(&collectorEntry, &cc, &stop);
                    gang.join();
                } else {
                    Env env{h, &layout};
                    (void)tw::tenureDrainSerial(st, env, nullptr);
                }
                on_gang = !on_gang;
            }
            if (layout != ref_layout) fail("(f) a stopped / resumed job placed copies differently", layout.size(), ref_layout.size());
            verify(h, st);
        }
    }
    std::fprintf(stderr, "tenure_harness: stop/resume identity OK\n");

    // Concurrent reader.
    for (uint64_t seed = 20; seed < 30; ++seed) {
        h.build(seed);
        tw::SerialState st;
        makeJob(h, st, seed);
        std::atomic<bool> stop{false};
        CollectorCtx cc{&h, &st, nullptr, &stop};
        std::atomic<bool> done{false};
        // The reader walks a copy of the heal list, because the job appends to the original.
        const std::vector<uint64_t*> heal0 = st.heal;
        std::thread reader([&] {
            uint64_t sum = 0;
            while (!done.load(std::memory_order_acquire)) {
                for (uint64_t* o : h.ten_objs) sum += o[1] + hN(o[0]);
                for (uint64_t* o : h.age_objs) sum += o[1] + hN(o[0]);
                for (uint64_t* s : heal0) sum += *s;
            }
            // Uses `sum`, so that the compiler cannot drop the reads.
            if (sum == 42) std::fprintf(stderr, " ");
        });
        gang.launch(&collectorEntry, &cc, &stop);
        gang.join();
        done.store(true, std::memory_order_release);
        reader.join();
        if (!st.done()) fail("(g) job not done");
        verify(h, st);
    }
    std::fprintf(stderr, "tenure_harness: concurrent reader OK\n");

    // Storm.
    std::mt19937_64 r(99);
    const uint64_t builds = std::max(1, storm / 500);
    int jobs = 0;
    for (uint64_t b = 0; b < builds && jobs < storm; ++b) {
        h.build(1000 + b);
        for (int j = 0; j < 500 && jobs < storm; ++j, ++jobs) {
            // The heap is kept for the whole batch; a new generation makes the last job's shadow entries read as
            // unvisited.
            ++h.gen;
            h.dst.reset();
            tw::SerialState st;
            makeJob(h, st, 5000 + static_cast<uint64_t>(jobs));
            std::atomic<bool> stop{false};
            CollectorCtx cc{&h, &st, nullptr, &stop};
            gang.launch(&collectorEntry, &cc, &stop);
            if (r() % 2) {
                if (r() % 4 == 0) std::this_thread::sleep_for(std::chrono::microseconds(r() % 50));
                gang.stopAndJoin();
            } else {
                gang.join();
            }
            if (!st.done()) {
                Env env{h, nullptr};
                if (tw::tenureDrainSerial(st, env, nullptr) != tw::DrainResult::Done) fail("help not done");
            }
            // `verify` is not used, because it would rewrite the heal slots, which must still refer to the tenuring
            // arena for the next job of the batch.
            uint64_t fwd = 0;
            for (uint64_t* o : h.ten_objs) {
                const uint64_t e = h.shadow[static_cast<size_t>(reinterpret_cast<char*>(o) - h.ten.base) >> 3];
                if (tw::genOf(e) == (h.gen & tw::kGenMask) && tw::stateOf(e) == tw::kStateBusy) fail("storm: BUSY");
                if (tw::fwdOf(e, h.gen)) ++fwd;
            }
            if (fwd != st.tenured) fail("storm: forwarded != tenured", fwd, st.tenured);
        }
    }
    std::fprintf(stderr, "tenure_harness: storm of %d jobs OK\n", jobs);
    std::fprintf(stderr, "tenure_harness PASS\n");
    return 0;
}
