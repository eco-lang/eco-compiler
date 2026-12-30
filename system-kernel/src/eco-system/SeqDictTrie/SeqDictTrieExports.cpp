//===- SeqDictTrieExports.cpp - C-linkage exports for eco/system's SeqDictTrie ===//
//
// `SeqDict.map` replaces every value of a dictionary but no key, so the hash trie that finds the keys keeps its shape.
// This file is the native kernel that makes the new trie, by copying the old one with its entries replaced. It hashes
// no key and calls no Elm function.
//
// A SeqDict holds each entry in two structures, an array in insertion order and the trie, and both must refer to the
// same entry object. An entry is `Entry hash index key value`, where `index` is its position in the array.
// `SeqDict.map` first builds the new entries in Elm, in insertion order, so its function runs once per entry and in
// that order. It passes them here as `flat`, a `JsArray` of `Maybe (Entry k b)`. The index in an old entry then says
// which new entry takes its place in the trie.
//
// The trie is made of these Elm types, whose constructor and field order this file must match:
//   - A node is `Branch bitmap slots` or `Collision hash entries`: a `JsArray` of slots, or a list of entries.
//   - A slot is `Data entry` or `Sub node`.
//
// The compiler does not promise C++ one form for a slot or a `Maybe`. It chooses for each type a program uses, so the
// old and the new trie may differ:
//   - A slot is either a `Custom` of one field, called boxed here, or a tagged word. A tagged word is the word of the
//     entry or node itself with the slot's constructor index, 0 for `Data` and 1 for `Sub`, in the bits of
//     `WORD_TAG_MASK`.
//   - An element of `flat` that holds an entry is either a `Just`, a `Custom` of one field, or the entry itself.
// This file reads either form, telling them apart by the tag bits and by the number of fields: one for a boxed slot or
// a `Just`, two for a node, four for an entry. To choose the form of the slots it builds, it looks at `probe`, a `Sub`
// slot of the new trie's type that compiled code built.
//
// The copy is built from the bottom up. A node's children are made first and kept as roots, then the slot array or list
// that holds them, then the node. Each object is filled right after it is allocated, before anything else can collect.
//
//===----------------------------------------------------------------------===//

#include "ExportHelpers.hpp"
#include "allocator/Allocator.hpp"
#include "allocator/Heap.hpp"
#include "allocator/HeapHelpers.hpp"
#include "allocator/RootedSlots.hpp"
#include "allocator/RuntimeExports.h"

#include <cstdint>
#include <cstdlib>
#include <cstdio>

using namespace Elm;
namespace Export = Elm::Kernel::Export;

namespace {

/// The constructor index of `Sub` in the Elm type `Slot`. That of `Data` is 0.
constexpr u16 kSub = 1;
/// The constructor index of `Collision` in the Elm type `Node`. That of `Branch` is 0.
constexpr u16 kCollision = 1;

/// A sequence of at most 32 `HPointer` slots, enough for the children of one branch, that are roots for as long as the
/// object lives.
///
/// It serves as a `RootedSlots` does but allocates no C++ memory, so a branch costs no such allocation. The rules
/// about threads and about nesting on the range stack are those of `RootedSlots`. It cannot be copied or moved.
class ChildRoots {
public:
    /// Creates an empty sequence.
    ChildRoots() : saved_(ecoRootRangePoint()) {
        rec_ = eco_tl_root_sp;
        ecoRootRangePush(slots_, 0, ~uint64_t{0});
    }
    ~ChildRoots() { ecoRootRangeRestore(saved_); }
    ChildRoots(const ChildRoots&) = delete;
    ChildRoots& operator=(const ChildRoots&) = delete;

    /// Appends `hp`, which must be current, as a new rooted slot. There must be fewer than 32 slots, which is not
    /// checked.
    void push(HPointer hp) {
        slots_[n_++] = hp;
        rec_->count = n_;
    }
    /// Returns slot `i`, which must have been pushed. The reference is valid until this object is destroyed. A
    /// collection may rewrite the slot, so a value copied from it must be read again after a GC point, and a value
    /// assigned to it must be current.
    HPointer& operator[](u32 i) { return slots_[i]; }

private:
    HPointer slots_[32];
    u32 n_ = 0;
    // This object's own record on the range stack, never null. The stack's array owns it.
    StackRootRangeRec* rec_;
    // The range stack's restore point, taken just before `rec_` was pushed.
    size_t saved_;
};

/// One copy of a trie: the new entries and the form of the new slots, with the functions that copy a node and
/// everything below it.
struct Remap {
    HPointer& flat; ///< The array of new entries: a variable of the caller, which must be a root and outlive this.
    bool tagged;    ///< Whether the new slots are tagged words. If not, they are boxed.
    u32 subTag;     ///< The constructor index a tagged `Sub` word carries, or 0 if `tagged` is false.

    /// Returns the address of the `Custom` that `hp`, which may be a tagged word, refers to. `hp` must not be an
    /// embedded constant. The pointer is valid until the next GC point.
    static Custom* res(HPointer hp) { return static_cast<Custom*>(Allocator::resolveFast(hp)); }

    /// Returns the Int in field `i` of `c`, raw or boxed. `c` must not be null and must be current. That the field
    /// holds an Int is not checked.
    static i64 readInt(const Custom* c, u32 i) {
        if (customSlotKind(c, i) == 1) return c->values[i].i;
        return static_cast<ElmInt*>(Allocator::resolveFast(c->values[i].p))->value;
    }

    /// Returns the entry that replaces the old entry `e`: the one in `flat` at the index of `e`, taken out of its
    /// `Just` if it has one.
    ///
    /// Aborts with a message if the index is outside `flat` or the element there is not a `Custom`, as `Nothing` is
    /// not. `e` must not be null and must be current. Not a GC point. The result is not rooted.
    HPointer newEntry(const Custom* e) const {
        i64 idx = readInt(e, 1);
        auto* arr = static_cast<ElmArray*>(Allocator::resolveFast(flat));
        if (idx < 0 || static_cast<u64>(idx) >= arr->length) {
            std::fprintf(stderr, "SeqDictTrie.remap: entry index %lld outside the order array\n", static_cast<long long>(idx));
            std::abort();
        }
        HPointer w = arr->elements[idx].p;
        Custom* obj = alloc::isConstant(w) ? nullptr : res(w);
        if (!obj || obj->header.tag != Tag_Custom) {
            std::fprintf(stderr, "SeqDictTrie.remap: no new entry at index %lld\n", static_cast<long long>(idx));
            std::abort();
        }
        if (obj->header.size == 1) w = obj->values[0].p;
        return w;
    }

    /// Writes the entry or node in the slot `w` to `out`, as a word without tag bits, and returns whether it is a node.
    ///
    /// `w` may be a boxed slot or a tagged word, and must refer to a `Custom`. Not a GC point. `out` is not rooted.
    static bool readSlot(HPointer w, HPointer& out) {
        u64 bits = hpBits(w);
        if (wordTag(bits) != 0) {
            out = hpFromBits(bits & ~WORD_TAG_MASK);
            return true;
        }
        auto* obj = res(w);
        if (obj->header.size == 1) {
            out = obj->values[0].p;
            return obj->ctor == kSub;
        }
        // A tagged `Data` has index 0, so its word has no tag bits and refers to an entry, which has four fields. The
        // test also accepts a node's word that has lost its tag.
        out = w;
        return obj->header.size == 2;
    }

    /// Returns a copy of the node `node` and everything below it, with the entries replaced. A GC point.
    ///
    /// `node` must be current and refer to a node, without tag bits; it is rooted here. The result is not rooted. The
    /// recursion is as deep as the trie: each branch uses five bits of a 32-bit hash, so at most seven branches and a
    /// collision.
    HPointer node(HPointer node) {
        StackRootGuard guardNode(&node);
        Custom* n = res(node);
        return n->ctor == kCollision ? collision(node) : branch(node);
    }

    /// Returns a copy of the collision `node` with its entries replaced, in the same order. A GC point.
    ///
    /// `node` must be a root. The result is not rooted.
    HPointer collision(HPointer& node) {
        alloc::RootedSlots entries(4);
        for (alloc::ListCursor c(res(node)->values[1].p); !c.done(); c.next()) {
            entries.push(newEntry(res(c.current().p)));
        }
        HPointer list = alloc::listNil();
        StackRootGuard guardList(&list);
        for (size_t i = entries.size(); i-- > 0;) {
            list = alloc::cons(alloc::boxed(entries[i]), list, static_cast<u8>(0));
        }
        return finishNode(node, list);
    }

    /// Returns a copy of the branch `node` and everything below it, with the entries replaced. A GC point.
    ///
    /// `node` must be a root, and its slot array must have at most 32 elements, which is not checked. The result is
    /// not rooted.
    HPointer branch(HPointer& node) {
        // `kids` holds the new children as words without tag bits; bit i of `subs` is set if child i is a node.
        ChildRoots kids;
        u32 subs = 0;
        u32 len = static_cast<ElmArray*>(Allocator::resolveFast(res(node)->values[1].p))->length;
        for (u32 i = 0; i < len; ++i) {
            // Read the array again for each slot, because copying a child may have moved it.
            auto* arr = static_cast<ElmArray*>(Allocator::resolveFast(res(node)->values[1].p));
            HPointer target;
            if (readSlot(arr->elements[i].p, target)) {
                subs |= 1u << i;
                kids.push(this->node(target));
            } else {
                kids.push(newEntry(res(target)));
            }
        }
        if (!tagged) {
            // Replace each child by a boxed slot that holds it.
            for (u32 i = 0; i < len; ++i) {
                HPtr wrap = eco_alloc_custom((subs >> i) & 1u ? kSub : 0, 1);
                auto* w = static_cast<Custom*>(Allocator::resolveFast(Export::decode(wrap.toBits())));
                w->values[0].p = kids[i];
                kids[i] = Allocator::instance().wrap(w);
            }
        }
        HPointer slots = alloc::allocArray(len);
        auto* arr = static_cast<ElmArray*>(Allocator::resolveFast(slots));
        for (u32 i = 0; i < len; ++i) {
            HPointer w = kids[i];
            if (tagged && ((subs >> i) & 1u)) w = hpFromBits(hpBits(w) | (static_cast<u64>(subTag) << 43));
            arr->elements[i].p = w;
        }
        arr->length = len;
        arr->header.unboxed = 0;
        return finishNode(node, slots);
    }

    /// Returns a new node with the constructor, slot kinds and first field of `old`, and with `second` as its second
    /// field. A GC point.
    ///
    /// `old` must be a root. `second` must be current; it is rooted here. The result is not rooted.
    static HPointer finishNode(HPointer& old, HPointer second) {
        StackRootGuard guard(&second);
        HPtr made = eco_alloc_custom(res(old)->ctor, 2);
        auto* n = static_cast<Custom*>(Allocator::resolveFast(Export::decode(made.toBits())));
        const Custom* o = res(old);
        n->unboxed = o->unboxed;
        n->values[0] = o->values[0];
        n->values[1].p = second;
        return Allocator::instance().wrap(n);
    }
};

} // namespace

/// Returns a copy of the trie `root` in which each entry is replaced by the entry of `flat` at its index: the kernel
/// behind `SeqDictTrie.remap`. The new trie holds the entry objects of `flat` themselves, not copies.
///
/// `flat` is a `JsArray` of `Maybe` entries, `root` a node, and `probe` a `Sub` slot of the result's type. Only the tag
/// bits of `probe` are read: its form is the form of the new slots. Aborts if an entry in the trie has an index outside
/// `flat` or one where `flat` has no entry. A GC point, but the caller need not root the arguments for this call.
extern "C" HPtr Eco_Kernel_SeqDictTrie_remap(HPtr flat, HPtr probe, HPtr root) {
    HPointer flatHP = Export::decode(flat.toBits());
    HPointer rootHP = Export::decode(root.toBits());
    StackRootGuard guard(&flatHP, &rootHP);
    u64 probeBits = hpBits(Export::decode(probe.toBits()));
    Remap r{flatHP, wordTag(probeBits) != 0, wordTag(probeBits)};
    HPointer result = r.node(rootHP);
    return HPtr::fromBits(Export::encode(result));
}
