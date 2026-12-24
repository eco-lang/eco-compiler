//===- SeqDict.hpp - Checking the structure of an eco/system SeqDict ------===//
//
// A SeqDict holds each of its entries in two structures that must agree, and a mistake in the code that maintains
// them can go unnoticed: walking the entries reads only one of the two. This component is `validateSeqDict`, which
// checks one SeqDict's structure and says what is wrong with it. It is a debugging aid. The C++ code behind `==` runs
// it on both operands when it compares two distinct SeqDict objects and the environment variable ECO_SEQDICT_VALIDATE
// is 1, and aborts if either fails.
//
// The two structures are the order array, which holds the entries in insertion order, and a hash trie, which finds a
// key. `SeqDictLayout.hpp` describes the first, and the `Entry hash index key value` object that both share. Here a
// *slot* of the order array is one of its elements, and an entry is *live* if a slot holds it.
//
// A node of the trie is one of two constructors, in this order:
//   - `Branch bitmap slots`. Each level of branches uses the next five bits of the hash, its *chunk*, lowest bits
//     first. Bit b of `bitmap` is set if something lies under chunk b, and the `JsArray` `slots` has one element per
//     set bit, in bit order. An element is `Data entry` or `Sub node`, the two constructors of the Elm type `Slot`.
//   - `Collision hash entries`, a list of entries that all have that hash.
//
// These are the rules it checks. Most failure messages name the one that was broken:
//   - O1: every order slot is `Nothing` or an entry whose index is the slot's, and the `size` stored beside the order
//     array is the number of entries in it.
//   - O2: the trie reaches each live entry once and nothing else, and what it reaches is the very object in the order
//     slot, not a copy.
//   - T1: each bitmap agrees with its slot array, no branch lies deeper than the 32 bits of the hash, and each entry
//     lies under the chunks of its hash.
//   - T2: the root is a branch, and no other branch holds nothing, only one `Data`, or only one `Sub` of a collision.
//   - T3: a collision holds at least two entries, all with its hash, in ascending order of index.
//
// Among what is not checked: that an entry's hash is the hash of its key, that the keys differ, that the `length` and
// `startShift` of the order array's `Array` are right, and that a branch at the last level, where two bits of the hash
// are left, uses only chunks 0 to 3.
//
// The compiler does not keep `Slot`, or the `Maybe` of the order array, in a fixed form for C++ to read. It may make a
// `Data` or `Sub` the word of its one field with the constructor's index in the word's tag bits, and a `Just entry`
// the entry itself, and it chooses for each type the program uses. So this code must accept every form, and tells them
// apart by heap tags, field counts and word tag bits. An Int is read by its slot kind, raw or boxed. Nodes and entries
// have several fields, so they are always `Custom` objects.
//
// Nothing here has a GC point, so the raw pointers it holds stay valid throughout.
//
//===----------------------------------------------------------------------===//

#pragma once

#include "allocator/Allocator.hpp"
#include "allocator/Heap.hpp"
#include "allocator/HeapHelpers.hpp"
#include "allocator/SeqDictLayout.hpp"

#include <bit>
#include <string>
#include <vector>

namespace Elm::Kernel {

namespace SeqDictValidate {

/// Returns the address of the object `p` refers to. `p` must refer to a heap object. The pointer is valid until the
/// next GC point.
inline void* res(HPointer p) { return Allocator::resolveFast(p); }

/// Reads the Int in the slot `s` of kind `kind`, raw or boxed, into `out`. Returns false, leaving `out` as it was, if
/// the slot holds anything else.
inline bool readInt(Unboxable s, u32 kind, i64& out) {
    if (kind == 1) { out = s.i; return true; }
    if (kind != 0 || alloc::isConstant(s.p)) return false;
    auto* o = static_cast<Header*>(res(s.p));
    if (o->tag != Tag_Int) return false;
    out = reinterpret_cast<ElmInt*>(o)->value;
    return true;
}

/// Reads the hash and the index of the entry `e`. Returns false if either is not an Int, and `hash` may then have been
/// written. `e` must be a `Custom` of at least two fields.
inline bool entryFields(Custom* e, i64& hash, i64& index) {
    return readInt(e->values[0], customSlotKind(e, 0), hash) && readInt(e->values[1], customSlotKind(e, 1), index);
}

/// What one check of a SeqDict has found so far: the contents of the order array, and which of its entries the trie
/// has reached.
///
/// It holds raw pointers into the SeqDict, so it is valid only until the next GC point. `entryAt` must be complete,
/// and `seen` as long, before any part of the trie is checked.
struct State {
    std::vector<Custom*> entryAt; ///< The entry in each order slot, or null if none was found there.
    std::vector<bool> seen;       ///< Whether the trie has reached the entry in each order slot.
    size_t reached = 0;           ///< How many entries the trie has reached.
    std::string* why = nullptr;   ///< Where the failure message goes, a string that must outlive this, or null.
    /// Stores the failure message `m` in `*why`, if `why` is not null, and returns false.
    bool fail(const std::string& m) { if (why) *why = m; return false; }
};

/// Calls `f` on the word of each element of `hp`, a `JsArray` of order slots, in order, `Nothing` included.
///
/// An embedded constant is taken as an empty array. `f` must not reach a GC point.
template <typename F> void eachSlotIn(HPointer hp, F& f) {
    if (alloc::isConstant(hp)) return;
    auto* arr = static_cast<ElmArray*>(res(hp));
    for (u32 i = 0; i < arr->length; ++i) f(arr->elements[i].p);
}

/// Calls `f` on the word of each order slot below the nodes in `hp`, a `JsArray` of an elm/core `Array`'s tree nodes,
/// in order, `Nothing` included.
///
/// An embedded constant is taken as an empty array. `f` must not reach a GC point.
template <typename F> void eachSlotInTree(HPointer hp, F& f) {
    if (alloc::isConstant(hp)) return;
    auto* nodes = static_cast<ElmArray*>(res(hp));
    for (u32 i = 0; i < nodes->length; ++i) {
        auto* node = static_cast<Custom*>(res(nodes->elements[i].p));
        if (node->ctor == SeqDictDetail::kArraySubTree) eachSlotInTree(node->values[0].p, f);
        else eachSlotIn(node->values[0].p, f);
    }
}

/// Checks an entry the trie reached and, if it passes, records it in `st` as reached. Returns false, with the reason
/// passed to `st.fail`, if the check fails.
///
/// The check is that `e` is the object in the order slot its index names, has not been reached before, and has a hash
/// whose lowest `bits` bits are `prefix`, the chunks on the path to it. From 32 bits on, the low 32 are compared. `e`
/// must be a `Custom` of at least two fields.
inline bool checkEntry(State& st, Custom* e, u32 bits, u32 prefix) {
    i64 hash, idx;
    if (!entryFields(e, hash, idx)) return st.fail("unreadable trie entry");
    if (idx < 0 || static_cast<size_t>(idx) >= st.entryAt.size()) return st.fail("trie entry index out of range (O2)");
    if (st.entryAt[idx] != e) return st.fail("trie entry is not the object in its order slot (O2)");
    if (st.seen[idx]) return st.fail("order slot reached twice from the trie (O2)");
    u32 low = bits >= 32 ? 0xFFFFFFFFu : ((1u << bits) - 1u);
    if ((static_cast<u32>(hash) & low) != prefix) return st.fail("trie entry under the wrong path (T1)");
    st.seen[idx] = true;
    st.reached++;
    return true;
}

/// Returns the entry or node in `word`, an element of a branch's slot array, and sets `isSub` to whether it is a node.
/// The pointer is valid until the next GC point.
///
/// `word` must refer to a heap object, and so must the field if that object is a `Custom` of one field. If `word` has
/// tag bits, it is a `Sub` in the form of its node's own word: a `Data` in that form has index 0, which sets none.
/// Without tag bits, a `Custom` of one field is a `Data` or a `Sub` by its constructor index, a `Custom` of two
/// fields is taken as a node, and any other object as an entry, unchecked.
inline Custom* readSlot(HPointer word, bool& isSub) {
    u64 bits = hpBits(word);
    u32 tag = wordTag(bits);
    auto* obj = static_cast<Custom*>(res(hpFromBits(bits & ~WORD_TAG_MASK)));
    if (tag != 0) { isSub = true; return obj; }
    if (obj->header.tag == Tag_Custom && obj->header.size == 1) {
        isSub = obj->ctor == 1;
        return static_cast<Custom*>(res(obj->values[0].p));
    }
    isSub = obj->header.tag == Tag_Custom && obj->header.size == 2;
    return obj;
}

/// Checks the trie node `node` and everything below it, recording in `st` the entries reached. Returns false,
/// with the reason passed to `st.fail`, at the first check that fails.
///
/// `shift` is five times the number of branches above the node, and `prefix` is the value of the hash bits used on
/// the path to it. `isRoot` says whether the node is the root, which may be a branch of any size. If the node is a
/// branch, its second field must refer to a `JsArray`, which is not tested.
///
/// At a `shift` of 30 only two bits of a 32-bit hash are left, so there the path keeps only the low two bits of a
/// chunk. That the chunk itself is at most 3 is not checked.
inline bool checkNode(State& st, Custom* node, u32 shift, u32 prefix, bool isRoot);

/// Checks the collision `node` and its entries, recording in `st` the entries reached. Returns false, with the
/// reason passed to `st.fail`, at the first check that fails.
///
/// `node` must be a `Custom` of two fields, the second a list of entries. `bits` and `prefix` describe the path to it
/// as for `checkEntry`.
inline bool checkCollision(State& st, Custom* node, u32 bits, u32 prefix) {
    i64 h, prevIdx = -1;
    if (!readInt(node->values[0], customSlotKind(node, 0), h)) return st.fail("unreadable Collision");
    u32 n = 0;
    for (alloc::ListCursor c(node->values[1].p); !c.done(); c.next(), ++n) {
        auto* e = static_cast<Custom*>(res(c.current().p));
        i64 eh, ei;
        if (!entryFields(e, eh, ei)) return st.fail("unreadable Collision entry");
        if (eh != h) return st.fail("Collision entry with another hash (T3)");
        if (ei <= prevIdx) return st.fail("Collision entries out of index order (T3)");
        prevIdx = ei;
        if (!checkEntry(st, e, bits, prefix)) return false;
    }
    if (n < 2) return st.fail("Collision with fewer than 2 entries (T3)");
    return true;
}

inline bool checkNode(State& st, Custom* node, u32 shift, u32 prefix, bool isRoot) {
    if (node->header.tag != Tag_Custom || node->header.size != 2) return st.fail("trie node is not a two-field Custom");
    if (node->ctor == 1) return checkCollision(st, node, shift, prefix);
    if (shift > 30) return st.fail("branch deeper than the hash (T1)");
    i64 bitmap;
    if (!readInt(node->values[0], customSlotKind(node, 0), bitmap)) return st.fail("unreadable Branch bitmap");
    auto* arr = static_cast<ElmArray*>(res(node->values[1].p));
    u32 bm = static_cast<u32>(bitmap);
    if (static_cast<i64>(bm) != bitmap) return st.fail("Branch bitmap above 32 bits (T1)");
    if (static_cast<u32>(std::popcount(bm)) != arr->length) return st.fail("bitmap and slot array disagree (T1)");
    if (!isRoot) {
        if (arr->length == 0) return st.fail("empty branch below the root (T2)");
        if (arr->length == 1) {
            bool isSub;
            Custom* only = readSlot(arr->elements[0].p, isSub);
            if (!isSub || only->ctor == 1) return st.fail("branch below the root holds one entry or collision (T2)");
        }
    }
    u32 j = 0;
    for (u32 b = 0; b < 32; ++b) {
        if (!(bm & (1u << b))) continue;
        u32 path = prefix | (b << shift);
        bool isSub;
        Custom* obj = readSlot(arr->elements[j++].p, isSub);
        if (isSub) {
            if (!checkNode(st, obj, shift + 5, path, false)) return false;
        } else if (!checkEntry(st, obj, shift + 5, path)) {
            return false;
        }
    }
    return true;
}

} // namespace SeqDictValidate

/// Returns whether the SeqDict `seqDict` passes the checks of its structure that the file comment lists.
///
/// On failure, `*why` is set to a message about the first failure found. On success it is left as it was. `why` may
/// be null.
///
/// `seqDict` must not be null and must be a `Custom` built as a SeqDict. The check is for a SeqDict whose objects are
/// of the right types but do not fit together: it tests few of the types, so a word that refers to the wrong kind of
/// object can crash it.
///
/// A check that passes has visited every order slot and every node of the trie. The check allocates only C++ memory
/// and never collects.
inline bool validateSeqDict(Custom* seqDict, std::string* why) {
    using namespace SeqDictValidate;
    State st;
    st.why = why;
    if (seqDict->header.size != 2) return st.fail("SeqDict is not a two-field Custom");
    Custom* array = SeqDictDetail::orderArray(seqDict);
    if (array == nullptr) return st.fail("order record has no Array (O1)");
    auto* order = static_cast<Record*>(res(seqDict->values[1].p));
    // `size` is found by its form, as the record's one Int, so its position does not matter.
    i64 size = -1;
    for (u32 i = 0; i < order->header.size; ++i) {
        i64 n;
        if (readInt(order->values[i], recordSlotKind(order, i), n)) size = n;
    }
    bool ok = true;
    i64 live = 0;
    auto onSlot = [&](HPointer elem) {
        if (alloc::isConstant(elem)) { st.entryAt.push_back(nullptr); return; }
        Custom* e = SeqDictDetail::entryOf(elem);
        i64 h, idx;
        if (e == nullptr || !entryFields(e, h, idx) || idx != static_cast<i64>(st.entryAt.size())) ok = false;
        st.entryAt.push_back(e);
        live++;
    };
    eachSlotInTree(array->values[2].p, onSlot);
    eachSlotIn(array->values[3].p, onSlot);
    if (!ok) return st.fail("order slot holds an unreadable entry or one with another index (O1)");
    if (size != live) return st.fail("order size differs from its live slots (O1)");
    st.seen.assign(st.entryAt.size(), false);
    auto* root = static_cast<Custom*>(res(seqDict->values[0].p));
    if (root->ctor != 0) return st.fail("root is not a Branch (T2)");
    if (!checkNode(st, root, 0, 0, true)) return false;
    if (static_cast<i64>(st.reached) != live) return st.fail("trie and order array hold different entry counts (O2)");
    return true;
}

} // namespace Elm::Kernel
