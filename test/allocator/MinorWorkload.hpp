#pragma once

// Tests that compare one minor collector with another need each of them to collect the same objects. This file gives
// them a mutator, code that allocates and drops objects as a running program would, whose choices all come from a seed.
//
// `Workload` holds a working set: an array of rooted slots, each naming one Elm value. A step makes one new value and
// stores it in a randomly chosen slot, whose old value becomes garbage unless something else refers to it. Many new
// values refer to values already in slots, so structure is shared and objects of different ages are linked. In one
// build, the same seed, slot count and number of steps give the same values, whatever the collector does.
//
// `Workload::checksum` reads the working set back through the heap. Two runs that made the same steps, with the same
// settings for the form of Strings and lists, must agree on it, so an object that a collection lost or corrupted can
// show as a different checksum, or as a crash. The walk is bounded, and `Workload::hashValue` lists what it leaves out:
// damage there can go unnoticed.
//
// The values are boxed Ints and Floats, Strings, pairs, records, custom values, arrays and lists. Among what is not
// made: triples, closures, byte buffers and boxed Chars.

#include <atomic>
#include <cstdint>
#include <cstring>
#include <random>
#include <span>
#include <string>
#include <vector>

#include "Allocator.hpp"
#include "Heap.hpp"
#include "HeapHelpers.hpp"
#include "TestHelpers.hpp"

namespace Elm::minortest {

/// A seeded random mutator over a set of rooted slots.
///
/// It registers its slots, and one more for a list being built, as long-lived roots of the calling thread's heap, and
/// removes them when destroyed. It must be used and destroyed on the thread that created it, and the heap must not be
/// reset while it lives, because a reset drops the roots and frees the objects they name. It cannot be copied or moved.
///
/// While it lives, the checks that `G1SyntheticHeapScope` turns off are off on that thread.
struct Workload {
private:
    // The values made here hold boxed Ints and Floats, which compiled Elm code would store raw. While this member
    // lives, `validateListSlotKind` and `validateCanonicalKinds`, which abort on some of these values in
    // `ECO_HEAP_VALIDATE` builds, check nothing on the thread that created it.
    G1SyntheticHeapScope g1Synthetic_;
    /// The number of cells in the fixed storage, one of which is `tmp`, so a `Workload` with up to 1,023 slots fits.
    ///
    /// The storage is static so that `Workload`s that follow each other in one process, or that run in forked children
    /// of it, have their slots at the same addresses. `RootSet` keeps long-lived roots in an `unordered_set` of slot
    /// addresses, so the order in which a collection scans them, and with it where it puts the copies, depends on those
    /// addresses. Tests that compare placements exactly need them equal, and a vector allocated anew for each run need
    /// not get the same address twice.
    static constexpr size_t kFixedCells = 1024;
    /// Storage for the slots of one `Workload` at a time.
    struct Fixed {
        HPointer cells[kFixedCells];
        std::atomic<bool> busy{false};  ///< Whether a live `Workload` has the cells.
    };
    /// Returns the process's one fixed storage, which lasts until the process exits.
    static Fixed& fixed() {
        static Fixed f;
        return f;
    }
    /// Returns storage for `cells` slots, valid while this object lives: the fixed storage if it is large enough and no
    /// other `Workload` has it, and otherwise `own_`, whose address can differ from run to run.
    HPointer* claimStorage(size_t cells) {
        if (cells <= kFixedCells && !fixed().busy.exchange(true)) return fixed().cells;
        own_.resize(cells);
        return own_.data();
    }

    std::vector<HPointer> own_;        ///< The slots, when they are not in the fixed storage; otherwise empty.
    HPointer* store_;                  ///< The slots, then `tmp`. Points into the fixed storage or `own_`.

public:
    Allocator& a;                      ///< The allocator given to the constructor. It must outlive this object.
    std::span<HPointer> slots;         ///< The working set. Every element is a root. Valid while this object lives.
    HPointer& tmp;                     ///< A root for the list that `step` is building. `checksum` does not read it.
    std::mt19937_64 rng;

    /// Registers `n_slots` slots and `tmp` as roots, all holding the empty list, and seeds `rng` with `seed`.
    ///
    /// The calling thread must have a heap. `n_slots` must be at least 1 if `pick` or `step` is to be called. A
    /// reference to `alloc` is kept, so it must outlive this object.
    Workload(Allocator& alloc, size_t n_slots, uint64_t seed)
        : store_(claimStorage(n_slots + 1)), a(alloc), slots(store_, n_slots),
          tmp(store_[n_slots]), rng(seed) {
        for (auto& s : slots) s = alloc::listNil();
        tmp = alloc::listNil();
        for (auto& s : slots) a.getRootSet().addRoot(&s);
        a.getRootSet().addRoot(&tmp);
    }
    ~Workload() {
        for (auto& s : slots) a.getRootSet().removeRoot(&s);
        a.getRootSet().removeRoot(&tmp);
        if (store_ == fixed().cells) fixed().busy.store(false);
    }
    Workload(const Workload&) = delete;
    Workload& operator=(const Workload&) = delete;

    /// Returns a random number below `n`, or 0, without drawing from `rng`, if `n` is 0.
    uint64_t rnd(uint64_t n) { return n ? rng() % n : 0; }
    /// Returns the value in a random slot. The result is not rooted, so it is stale after a call that may collect.
    HPointer pick() { return slots[rnd(slots.size())]; }

    /// Makes one new value, in one of 12 ways chosen at random, and stores it in a random slot. It may collect.
    ///
    /// The pairs, records, custom values, arrays and lists of boxed elements, except the long list, take values from
    /// random slots as they are, so the working set is not well typed.
    void step() {
        const size_t dst = rnd(slots.size());
        HPointer v;
        switch (rnd(12)) {
            case 0: v = alloc::allocInt(static_cast<i64>(rng() & 0xFFFFFF)); break;
            case 1: v = alloc::tuple2(alloc::boxed(pick()), alloc::boxed(pick()), 0); break;
            case 2: {
                std::vector<Unboxable> f;
                for (int i = 0; i < 5; ++i) f.push_back(alloc::boxed(pick()));
                v = alloc::custom(static_cast<u16>(rnd(7)), f, 0);
                break;
            }
            case 3: {
                std::vector<Unboxable> f;
                for (int i = 0; i < 3; ++i) f.push_back(alloc::boxed(pick()));
                v = alloc::record(f, 0);
                break;
            }
            case 4: {   // A list of 1 to 40 values from the slots.
                tmp = alloc::listNil();
                const size_t n = 1 + rnd(40);
                for (size_t i = 0; i < n; ++i) tmp = alloc::cons(alloc::boxed(pick()), tmp, true);
                v = tmp;
                break;
            }
            case 5: {   // One time in 20, a list of 1,000 to 3,999 new boxed Ints; otherwise a boxed Int.
                // The long list has more cells than `MINOR_SPINE_RUN`, so a collection with that limit can reach it.
                if (rnd(20) != 0) { v = alloc::allocInt(7); break; }
                tmp = alloc::listNil();
                const size_t n = 1000 + rnd(3000);
                for (size_t i = 0; i < n; ++i) {
                    const HPointer x = alloc::allocInt(static_cast<i64>(i));   // May collect; `tmp` is a root.
                    tmp = alloc::cons(alloc::boxed(x), tmp, true);
                }
                v = tmp;
                break;
            }
            case 6: {   // A list of 1 to 200 raw Ints.
                std::vector<i64> xs(1 + rnd(200));
                for (auto& x : xs) x = static_cast<i64>(rnd(1000));
                v = alloc::listFromInts(xs);
                break;
            }
            case 7: {   // 1 to 10 new cells in front of a slot's value, which may not be a list.
                tmp = pick();
                const size_t n = 1 + rnd(10);
                for (size_t i = 0; i < n; ++i) {
                    const HPointer x = alloc::allocInt(3);
                    tmp = alloc::cons(alloc::boxed(x), tmp, true);
                }
                v = tmp;
                break;
            }
            case 8: {
                const std::string s = "s" + std::to_string(rng() % 100000);
                v = alloc::allocStringFromUTF8(s);
                break;
            }
            case 9: {   // An array of values from the slots.
                // One in 10 has at least 1,500 elements, more than `MINOR_CHUNK_ELEMS`, so a collection that scans in
                // chunks can divide it.
                std::vector<HPointer> e(rnd(10) == 0 ? 1500 + rnd(1000) : rnd(50));
                for (auto& x : e) x = pick();
                v = alloc::arrayFromPointers(e);
                break;
            }
            case 10: v = alloc::just(alloc::boxed(pick()), true); break;
            default: v = alloc::allocFloat(static_cast<double>(rnd(1000)) / 7.0); break;
        }
        slots[dst] = v;
    }

    /// Makes `steps` steps.
    void run(size_t steps) {
        for (size_t i = 0; i < steps; ++i) step();
    }

    /// Returns a hash of the value `hp` and of what it refers to, computed from contents and never from addresses.
    ///
    /// `depth` is how many levels down `hp` is from the value the walk began with. An object reached by two paths is
    /// hashed twice. The walk does not allocate. It reads only part of what it reaches:
    ///
    /// - Deeper than level 6, only an object's tag.
    /// - Of a list made of `Cons` cells, the number of cells, every raw head, and the boxed heads of the first 64
    ///   cells. A tail that is a heap object other than a `Cons` cell is hashed as a value and ends the list. An
    ///   embedded constant, such as the empty list, ends it without being hashed. List cells add no level for their
    ///   tails.
    /// - Of an array, the length, the first 8 elements and the last 7.
    /// - Of an object of any type without a case here, Strings among them, only the tag and the size in bytes. A change
    ///   in a String's text is not seen.
    ///
    /// It is meant for the values that `step` makes: it takes the fields of a pair and the elements of an array as
    /// boxed without looking at their slot kinds, and does not follow forward headers.
    uint64_t hashValue(HPointer hp, int depth) {
        uint64_t h = 1469598103934665603ull;
        auto mix = [&](uint64_t x) { h ^= x; h *= 1099511628211ull; };
        if (hp.ptr_ind != 0) { mix(0xC0 | hp.constant); mix(hp.null_cons_idx); return h; }
        if (hp.ptr == 0) return 17;
        void* obj = AllocatorTestAccess::fromPointer(hp);
        Header* hd = getHeader(obj);
        mix(hd->tag);
        if (depth > 6) return h;
        switch (hd->tag) {
            case Tag_Int: mix(static_cast<uint64_t>(static_cast<ElmInt*>(obj)->value)); break;
            case Tag_Float: {
                const double d = static_cast<ElmFloat*>(obj)->value;
                uint64_t b; std::memcpy(&b, &d, 8); mix(b); break;
            }
            case Tag_Tuple2: {
                Tuple2* t = static_cast<Tuple2*>(obj);
                mix(hashValue(t->a.p, depth + 1)); mix(hashValue(t->b.p, depth + 1)); break;
            }
            case Tag_Custom: {
                Custom* c = static_cast<Custom*>(obj);
                mix(c->ctor);
                for (u32 i = 0; i < hd->size; ++i)
                    if (Elm::customSlotKind(c, i) == 0) mix(hashValue(c->values[i].p, depth + 1));
                    else mix(c->values[i].i);
                break;
            }
            case Tag_Record: {
                Record* r = static_cast<Record*>(obj);
                for (u32 i = 0; i < hd->size; ++i)
                    if (Elm::recordSlotKind(r, i) == 0) mix(hashValue(r->values[i].p, depth + 1));
                    else mix(r->values[i].i);
                break;
            }
            case Tag_Cons: {
                size_t n = 0;
                HPointer cur = hp;
                while (cur.ptr_ind == 0 && cur.ptr != 0) {
                    void* o = AllocatorTestAccess::fromPointer(cur);
                    if (getHeader(o)->tag != Tag_Cons) { mix(hashValue(cur, depth + 1)); break; }
                    Cons* c = static_cast<Cons*>(o);
                    if (Elm::tupleFieldKind(getHeader(o)->unboxed, 0) == 0) {
                        if (n < 64) mix(hashValue(c->head.p, depth + 1));
                    } else {
                        mix(c->head.i);
                    }
                    cur = c->tail;
                    ++n;
                }
                mix(n);
                break;
            }
            case Tag_Array: {
                ElmArray* ar = static_cast<ElmArray*>(obj);
                mix(ar->length);
                for (u32 i = 0; i < ar->length; ++i)
                    if (i < 8 || i + 8 > ar->length) mix(hashValue(ar->elements[i].p, depth + 1));
                break;
            }
            default:
                mix(getObjectSize(obj));
                break;
        }
        return h;
    }

    /// Returns a hash of the values in `slots`, in slot order, to the limits that `hashValue` describes.
    uint64_t checksum() {
        uint64_t h = 0;
        for (size_t i = 0; i < slots.size(); ++i) h = h * 31 + hashValue(slots[i], 0);
        return h;
    }
};

}  // namespace Elm::minortest
