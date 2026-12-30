#ifndef ECO_ROOTED_SLOTS_H
#define ECO_ROOTED_SLOTS_H

// C++ code that builds or reads Elm data often holds a list of heap values whose length it does not know in
// advance, and must keep that list valid while the collector moves the objects in it. This component provides
// such lists.
//
// C++ code refers to a heap object by an `HPointer`, a 64-bit word that holds either a reference to a heap object or
// a constant with no object behind it. A collection may run, for example, when C++ code allocates an Elm object or
// calls back into Elm. It may move an object, and a C++ variable that refers to the object is then out of date unless
// the variable is a root, a place outside the heap that the collector knows to correct. C++ code makes a run of
// `HPointer` slots into roots by pushing a record of it onto the calling thread's range stack, which `RootSet.hpp`
// describes. That stack holds `kRootRangeStackSlots` records, so one record per value would exhaust it on a long
// enough list.
//
// A `RootedSlots` therefore uses one record for its whole buffer, however long the buffer grows. This relies on
// a rule of `stackRangeSlotIsRoot`: under a mask of all ones, every slot of a range is a root whatever the
// range's length. The record is corrected whenever the buffer moves or its length changes. The corrections are
// plain stores, and nothing that may collect runs between a change to the buffer and the store that reports it, so no
// collection sees a record that is out of date.
//
// A `RootedElems` is for values that may be boxed or raw. A boxed value is an `HPointer`; a raw one is the bits
// of an Int, a Float or a Char, which the collector must not mistake for an `HPointer`. Each value has a slot
// kind saying which it is: 0 for boxed, 1 for a raw Int, 2 for a raw Float and 3 for a raw Char. The boxed values
// go into a `RootedSlots`, and the raw ones are kept where the collector does not look.
//
// The range stack is last-in first-out, and other code pushes onto it too, so the lifetimes of these objects
// must nest with every other use of that stack.

#include "Heap.hpp"
#include "RootSet.hpp"
#include <cstdint>
#include <cstring>
#include <vector>

namespace Elm {
namespace alloc {

/// A growable sequence of `HPointer` slots that are roots for as long as the object lives: a collection rewrites
/// each slot whose object it moves.
///
/// Construction pushes one record onto the calling thread's range stack, so that thread must have a heap.
/// Destruction pops the stack back to where it was before construction, so everything pushed since then must have
/// been popped first. An object must be used and destroyed on the thread that made it, and before the stack is
/// restored to a point taken before its construction. It cannot be copied or moved.
class RootedSlots {
public:
    /// Creates an empty sequence with room for at least `reserve` slots before its buffer must move.
    explicit RootedSlots(size_t reserve = 0) {
        slots_.reserve(reserve);
        saved_ = ecoRootRangePoint();
        rec_ = eco_tl_root_sp;
        ecoRootRangePush(slots_.data(), 0, ~uint64_t{0});
    }

    ~RootedSlots() { ecoRootRangeRestore(saved_); }

    RootedSlots(const RootedSlots&) = delete;
    RootedSlots& operator=(const RootedSlots&) = delete;

    /// Appends `hp` as a new rooted slot.
    ///
    /// `hp` must be current: obtained, or read from a rooted slot, since the last point at which a collection
    /// could have run. An append may move the buffer, which invalidates every reference `operator[]` returned.
    void push(HPointer hp) {
        if (slots_.size() == slots_.capacity()) {
            slots_.push_back(hp);
            rec_->base = slots_.data();
        } else {
            slots_.push_back(hp);
        }
        rec_->count = slots_.size();
    }

    /// Returns slot `i`, which must be less than `size()`.
    ///
    /// A collection rewrites the slot in place, so a value copied out of it may be stale after any call that may
    /// collect, and must then be read again. A value assigned to the slot must be current, as for `push`. The
    /// reference is valid until the next `push`, a `truncate` that drops the slot, or destruction.
    HPointer& operator[](size_t i) { return slots_[i]; }
    /// Returns slot `i` for reading. The precondition, and how long the reference and a value copied from it stay
    /// valid, are as for the non-const overload.
    const HPointer& operator[](size_t i) const { return slots_[i]; }
    /// Returns the number of slots.
    size_t size() const { return slots_.size(); }
    /// Returns whether there are no slots.
    bool empty() const { return slots_.empty(); }

    /// Drops every slot from `n` on; `n` must be at most `size()`. References to the remaining slots stay valid.
    void truncate(size_t n) {
        slots_.resize(n);
        rec_->count = slots_.size();
    }

private:
    std::vector<HPointer> slots_;
    // This object's own record on the range stack, never null. The stack's array owns it, and it does not move.
    // The destructor pops it.
    StackRootRangeRec* rec_;
    // The range stack's restore point, taken just before `rec_` was pushed.
    size_t saved_;
};

/// A growable sequence of values, each boxed or raw, in which the boxed values are roots.
///
/// Each element has a slot kind, fixed when it is appended: 0 for a boxed `HPointer`, 1 for a raw Int, 2 for a raw
/// Float and 3 for a raw Char. A collection updates the boxed elements and leaves the raw ones alone. The
/// rules about threads and about nesting on the range stack are those of `RootedSlots`. It cannot be copied or
/// moved.
class RootedElems {
public:
    /// Creates an empty sequence with room for at least `reserve` elements, boxed or raw, before it must allocate
    /// C++ memory again.
    explicit RootedElems(size_t reserve = 0) : boxed_(reserve) {
        vals_.reserve(reserve);
        kinds_.reserve(reserve);
    }

    RootedElems(const RootedElems&) = delete;
    RootedElems& operator=(const RootedElems&) = delete;

    /// Appends `v` with slot kind `kind`, which says which member of `v` is live.
    ///
    /// For kind 0, `v.p` must be current, as for `RootedSlots::push`. For any other kind all 64 bits of `v` are
    /// kept as they are. Nothing checks that `kind` is in the range 0 to 3.
    void push(Unboxable v, u8 kind) {
        if (kind == 0) {
            vals_.push_back(boxed_.size());
            boxed_.push(v.p);
        } else {
            uint64_t bits;
            std::memcpy(&bits, &v, sizeof(bits));
            vals_.push_back(bits);
        }
        kinds_.push_back(kind);
    }

    /// Returns element `i`, which must be less than `size()`. `kind(i)` says which member of the result is live.
    ///
    /// A boxed element is current when it is returned, but the returned copy is not a root: it may be stale
    /// after any call that may collect, and must then be read again. A raw element has the bits last stored.
    Unboxable get(size_t i) const {
        Unboxable u;
        if (kinds_[i] == 0) {
            u.p = boxed_[static_cast<size_t>(vals_[i])];
        } else {
            std::memcpy(&u, &vals_[i], sizeof(u));
        }
        return u;
    }

    /// Replaces element `i`, which must be less than `size()`, with `v`.
    ///
    /// The element keeps the slot kind it was appended with, so `v` must be a value of that kind. For a boxed
    /// element `v.p` must be current, as for `push`.
    void set(size_t i, Unboxable v) {
        if (kinds_[i] == 0) {
            boxed_[static_cast<size_t>(vals_[i])] = v.p;
        } else {
            std::memcpy(&vals_[i], &v, sizeof(uint64_t));
        }
    }

    /// Drops every element from `n` on; `n` must be at most `size()`. The cost can be linear in `n`.
    void truncate(size_t n) {
        // Boxed elements have increasing indices in `boxed_`, so the last one kept gives the number to keep.
        size_t boxedCount = 0;
        for (size_t i = n; i-- > 0;) {
            if (kinds_[i] == 0) {
                boxedCount = static_cast<size_t>(vals_[i]) + 1;
                break;
            }
        }
        boxed_.truncate(boxedCount);
        vals_.resize(n);
        kinds_.resize(n);
    }

    /// Returns the slot kind element `i` was appended with. `i` must be less than `size()`.
    u8 kind(size_t i) const { return kinds_[i]; }
    /// Returns the number of elements, boxed and raw.
    size_t size() const { return kinds_.size(); }
    /// Returns whether there are no elements.
    bool empty() const { return kinds_.empty(); }

    /// Returns whether every element has the same slot kind. An empty sequence is uniform. The cost can be linear in
    /// `size()`.
    bool uniform() const {
        for (u8 k : kinds_)
            if (k != kinds_[0]) return false;
        return true;
    }

private:
    RootedSlots boxed_;
    std::vector<uint64_t> vals_;  // A raw element's bits, or a boxed one's index in `boxed_`.
    std::vector<u8> kinds_;
};

}  // namespace alloc
}  // namespace Elm

#endif  // ECO_ROOTED_SLOTS_H
