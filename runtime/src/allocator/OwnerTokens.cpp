// Array.set, Array.push and Dict.insert that write in place when nothing else refers to what they change.
//
// The pass from `createEcoOwnerTokensPass` puts calls of these functions in the place of calls of elm/core's.
//
// The root of an array or dictionary, and every node that this root alone reaches, carry the same *token*: a nonzero
// number in `header.refcount`. A node may be written if it
//
// - has survived no collection, so that no older object can refer to it and no collector has seen it (HEAP_005,
//   HEAP_SNAPSHOT_001), and
// - has the token of its root.
//
// Anything else is copied first, and the copy gets the token. `eco_token_share` takes the token of a root away, which
// makes all that it reaches shared again in constant time. The pass calls it wherever a second reference may arise.
//
// A new token must be one that no object allocated since the last collection has. So the numbers are given in turn. When
// they run out they start again from 1, and every object allocated until then counts as having none (`Tokens::valid_from`).
//
// The layouts are elm/core's:
//
//   Array_elm_builtin len shift tree tail         a Custom of 4 fields: Int, Int, boxed, boxed
//     tree, tail                                  ElmArray; the elements of a tree are SubTree or Leaf, Customs of 1 field
//   RBNode_elm_builtin color key value left right a Custom of 5 fields
//     Red, Black, RBEmpty                         null-cons words
//
// The state belongs to the mutator thread, of which there is one (HEAP_007).
#include "Allocator.hpp"
#include "AllocatorCommon.hpp"
#include "Heap.hpp"
#include "HeapHelpers.hpp"
#include "Scopes.hpp"
#include "ThreadLocalHeap.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace Elm;

extern "C" int64_t Elm_Kernel_Utils_cmp3(HPtr a, HPtr b);

namespace {

constexpr u32 kBranch = 32;            ///< The children of a tree node of an array, as in elm/core.
constexpr u32 kTokenMask = 0x3FFF;     ///< The bits of `refcount` for the token. Bit 14 is `kHashSlotFlag`.
constexpr size_t kRootBytes = sizeof(Custom) + 4 * 8;
constexpr size_t kWrapperBytes = sizeof(Custom) + 8;
constexpr size_t kArrayNodeBytes = sizeof(ElmArray) + kBranch * 8;
constexpr size_t kDictNodeBytes = sizeof(Custom) + 5 * 8;
constexpr size_t kArrayHeadroom = 4096;   ///< More than one update of an array allocates.
constexpr size_t kDictHeadroom = 32768;   ///< Room for three nodes on each level of a tree of 2^48 keys.

static_assert((kTokenMask & kHashSlotFlag) == 0);

// The words of `nullConsWordFor(0)` and `(1)`.
constexpr u64 kRed = 0b111, kBlack = (u64{1} << NULL_CONS_SHIFT) | 0b111;

[[noreturn]] void fail(const char* what) {
    std::fprintf(stderr, "owner tokens: %s\n", what);
    std::abort();
}

inline void* addressOf(HPointer hp) { return hpToAddr(hp); }
inline HPointer wordOf(void* p) { return Allocator::instance().wrap(p); }

inline void initHeader(void* object, Tag tag, u32 size, u32 unboxed, u32 token) {
    Header h;
    std::memset(&h, 0, sizeof h);
    h.tag = tag;
    h.size = size;
    h.unboxed = unboxed;
    h.refcount = token;
    std::memcpy(object, &h, sizeof h);
}
inline void initArrayNode(ElmArray* node, u32 capacity, u32 length, u32 kind, u32 token) {
    initHeader(node, Tag_Array, capacity, kind, token);
    node->length = length;
    node->padding = 0;
}

/// The tokens given since the last collection, and the part of the nursery that they are good for.
struct Tokens {
    static inline NurserySpace* nursery = nullptr;
    static inline NurserySpace::NurseryBump* bump = nullptr;
    static inline uint64_t epoch = 0;             ///< `scopes::minor_epoch` when the rest was last set.
    static inline char* valid_from = nullptr;     ///< The token of an object below this address counts for nothing.
    static inline u32 next = 1;

    /// To be called first in each operation, and again after anything that may have collected.
    static void sync() {
        if (__builtin_expect(epoch == scopes::minor_epoch, 1)) return;
        epoch = scopes::minor_epoch;
        nursery = &Allocator::instance().getCurrentThreadHeap()->getNursery();
        bump = nursery->bumpState();
        valid_from = nursery->freshBase();
        next = 1;
    }
    static bool hasRoom(size_t bytes) {
        return bump->end > bump->ptr && static_cast<size_t>(bump->end - bump->ptr) >= bytes;
    }
    static void* allocate(size_t bytes) {
        void* const p = nursery->allocate(bytes);
        if (p == nullptr) fail("no room, although it was checked for");
        return p;
    }

    static bool isValid(const void* p) {
        return static_cast<const char*>(p) >= valid_from && static_cast<const char*>(p) < bump->ptr;
    }
    /// Returns the token of `h`'s object, or 0 if it has none that counts.
    static u32 of(const Header* h) { return isValid(h) ? h->refcount & kTokenMask : 0; }
    static u32 create() {
        if (__builtin_expect(next == kTokenMask, 0)) {
            valid_from = bump->ptr;
            next = 1;
        }
        return next++;
    }
};

// ---------------------------------------------------------------------------------------------------------------------
// Arrays
// ---------------------------------------------------------------------------------------------------------------------

inline i64 lengthOf(const Custom* root) { return root->values[0].i; }
inline i64 tailStart(i64 length) { return (length >> 5) << 5; }
inline bool isLeaf(HPointer child) { return static_cast<Custom*>(addressOf(child))->ctor == 1; }

/// Makes sure that an update can allocate without a collection, collecting now if not. `value` may be null.
inline void makeArrayRoom(HPtr& array, HPtr* value) {
    Tokens::sync();
    if (__builtin_expect(Tokens::hasRoom(kArrayHeadroom), 1)) return;
    HPointer a = array.toHPointer();
    HPointer v = value != nullptr ? value->toHPointer() : hpFromBits(kRed);
    {
        StackRootGuard guard(&a, &v);
        Allocator::instance().ensureNursery(kArrayHeadroom);
    }
    array = HPtr::fromHPointer(a);
    if (value != nullptr) *value = HPtr::fromHPointer(v);
    Tokens::sync();
}

/// Returns the array's root if it may be written, else a copy of it with a new token, put in `array`. `token` receives
/// the token.
inline Custom* ownRoot(HPtr& array, u32& token) {
    Custom* const root = static_cast<Custom*>(addressOf(array.toHPointer()));
    token = Tokens::of(&root->header);
    if (token != 0) {
        scopes::noteWrite(root);
        return root;
    }
    token = Tokens::create();
    Custom* const copy = static_cast<Custom*>(Tokens::allocate(kRootBytes));
    std::memcpy(copy, root, kRootBytes);
    initHeader(copy, Tag_Custom, 4, 0, token);
    array = HPtr::fromHPointer(retarget(array.toHPointer(), copy));
    return copy;
}

/// Returns the array node that `slot` refers to if it may be written under `token` and has room for `capacity`
/// elements, else such a copy of it, put in `slot`.
inline ElmArray* ownNode(HPointer& slot, u32 token, u32 capacity) {
    ElmArray* const node = static_cast<ElmArray*>(addressOf(slot));
    if (node->header.refcount == token && Tokens::isValid(node) && node->header.size >= capacity) {
        scopes::noteWrite(node);
        return node;
    }
    const u32 size = capacity > node->length ? capacity : node->length;
    ElmArray* const copy = static_cast<ElmArray*>(Tokens::allocate(sizeof(ElmArray) + size * 8));
    initArrayNode(copy, size, node->length, node->header.unboxed & 3, token);
    std::memcpy(copy->elements, node->elements, static_cast<size_t>(node->length) * 8);
    slot = wordOf(copy);
    return copy;
}

/// The same for the node inside the SubTree or Leaf that `slot` refers to. A wrapper is never written.
inline ElmArray* ownWrappedNode(HPointer& slot, u32 token, u32 capacity) {
    Custom* const wrapper = static_cast<Custom*>(addressOf(slot));
    HPointer inner = wrapper->values[0].p;
    void* const before = addressOf(inner);
    ElmArray* const node = ownNode(inner, token, capacity);
    if (node != before) {
        Custom* const copy = static_cast<Custom*>(Tokens::allocate(kWrapperBytes));
        std::memcpy(copy, wrapper, kWrapperBytes);
        initHeader(copy, Tag_Custom, 1, 0, 0);
        copy->values[0].p = inner;
        slot = retarget(slot, copy);
    }
    return node;
}

inline ElmArray* newNode(HPointer& slot, u32 token, u32 kind) {
    ElmArray* const node = static_cast<ElmArray*>(Tokens::allocate(kArrayNodeBytes));
    initArrayNode(node, kBranch, 0, kind, token);
    slot = wordOf(node);
    return node;
}

/// Returns a SubTree (`ctor` 0) or Leaf (1) around `node`. Their words are untagged (HEAP_086): elm/core's type is not
/// one that the compiler gives tagged words.
inline HPointer wrapNode(ElmArray* node, u32 ctor) {
    Custom* const wrapper = static_cast<Custom*>(Tokens::allocate(kWrapperBytes));
    initHeader(wrapper, Tag_Custom, 1, 0, 0);
    wrapper->ctor = ctor;
    wrapper->unboxed = 0;
    wrapper->values[0].p = wordOf(node);
    return wordOf(wrapper);
}

template <bool boxed> inline HPtr arraySet(i64 index, Unboxable value, u32 kind, HPtr array) {
    if (index < 0 || index >= lengthOf(static_cast<Custom*>(addressOf(array.toHPointer())))) return array;
    if constexpr (boxed) {
        HPtr v = HPtr::fromHPointer(value.p);
        makeArrayRoom(array, &v);
        value.p = v.toHPointer();
    } else {
        makeArrayRoom(array, nullptr);
    }
    u32 token = 0;
    Custom* const root = ownRoot(array, token);
    ElmArray* node;
    if (index >= tailStart(lengthOf(root))) {
        node = ownNode(root->values[3].p, token, 0);
    } else {
        node = ownNode(root->values[2].p, token, 0);
        for (i64 shift = root->values[1].i;; shift -= 5) {
            HPointer& slot = node->elements[(static_cast<u64>(index) >> shift) & 31].p;
            const bool leaf = isLeaf(slot);
            node = ownWrappedNode(slot, token, 0);
            if (leaf) break;
        }
    }
    if ((node->header.unboxed & 3) != kind) fail("set: the kind of the elements");
    node->elements[index & 31] = value;
    return array;
}

/// Puts the full leaf `leaf` in the tree under `node`, whose children differ in the bits of an index from `shift` up, as
/// the elements from `index` on.
void insertLeaf(ElmArray* node, u32 token, i64 shift, i64 index, HPointer leaf) {
    for (;; shift -= 5) {
        const u32 position = (static_cast<u64>(index) >> shift) & 31;
        if (position < node->length) {
            HPointer& slot = node->elements[position].p;
            if (isLeaf(slot)) fail("push: a Leaf above the lowest level");
            node = ownWrappedNode(slot, token, kBranch);
            continue;
        }
        if (position != node->length || position >= node->header.size) fail("push: the shape of the tree");
        if (shift == 5) {
            node->elements[position].p = leaf;
            node->length = position + 1;
            return;
        }
        HPointer word;
        ElmArray* const child = newNode(word, token, 0);
        node->elements[position].p = wrapNode(child, 0);
        node->length = position + 1;
        node = child;
    }
}

template <bool boxed> inline HPtr arrayPush(Unboxable value, u32 kind, HPtr array) {
    if constexpr (boxed) {
        HPtr v = HPtr::fromHPointer(value.p);
        makeArrayRoom(array, &v);
        value.p = v.toHPointer();
    } else {
        makeArrayRoom(array, nullptr);
    }
    u32 token = 0;
    Custom* const root = ownRoot(array, token);
    ElmArray* const tail = ownNode(root->values[3].p, token, kBranch);
    if (tail->length == 0) tail->header.unboxed = kind;
    else if ((tail->header.unboxed & 3) != kind) fail("push: the kind of the elements");
    tail->elements[tail->length++] = value;
    const i64 length = root->values[0].i, new_length = length + 1;
    root->values[0].i = new_length;
    if (tail->length < kBranch) return array;

    // The tail is full and becomes a leaf of the tree.
    const HPointer leaf = wrapNode(tail, 1);
    i64 shift = root->values[1].i;
    ElmArray* tree;
    if ((new_length >> 5) > (i64{1} << shift)) {
        // So is the tree: a new root goes above it.
        const HPointer old = wrapNode(static_cast<ElmArray*>(addressOf(root->values[2].p)), 0);
        tree = newNode(root->values[2].p, token, 0);
        tree->elements[0].p = old;
        tree->length = 1;
        shift += 5;
        root->values[1].i = shift;
    } else {
        tree = ownNode(root->values[2].p, token, kBranch);
    }
    insertLeaf(tree, token, shift, length, leaf);
    newNode(root->values[3].p, token, kind);
    return array;
}

// ---------------------------------------------------------------------------------------------------------------------
// Dictionaries
// ---------------------------------------------------------------------------------------------------------------------

// elm/core's `insertHelp` and `balance`, which build a new node for each node on the path and for those that a
// rebalancing touches. Here each is first made writable, by a copy if it is not already, and then changed.

constexpr u64 kEmptyDict = kBlack;     ///< RBEmpty, the second constructor of its type as Black is of its own.
constexpr u32 kDictNodeCtor = 0xFFFF;   ///< The constructor number reserved for it.

inline Custom* dictNode(HPointer hp) { return static_cast<Custom*>(addressOf(hp)); }
inline bool isRed(HPointer hp) { return hp.ptr_ind == 0 && hpBits(dictNode(hp)->values[0].p) == kRed; }
inline void paint(Custom* node, u64 color) { node->values[0].p = hpFromBits(color); }

/// Returns the dictionary node that `slot` refers to if it may be written under `token`, else a copy, put in `slot`.
inline Custom* ownDictNode(HPointer& slot, u32 token) {
    Custom* const node = dictNode(slot);
    if (Tokens::of(&node->header) == token) {
        scopes::noteWrite(node);
        return node;
    }
    Custom* const copy = static_cast<Custom*>(Tokens::allocate(kDictNodeBytes));
    std::memcpy(copy, node, kDictNodeBytes);
    initHeader(copy, Tag_Custom, 5, 0, token);
    slot = retarget(slot, copy);
    return copy;
}

inline int compareKey(i64 a, Unboxable b) { return a < b.i ? -1 : a > b.i; }
inline int compareKey(u32 a, Unboxable b) { return a < b.c ? -1 : a > b.c; }
inline int compareKey(HPtr a, Unboxable b) {
    if (a.bits == hpBits(b.p)) return 0;
    const int64_t c = Elm_Kernel_Utils_cmp3(a, HPtr::fromHPointer(b.p));
    return c < 0 ? -1 : c > 0;
}

/// elm/core's `balance` on the node that `slot` refers to, which may be written.
void balance(HPointer& slot, u32 token) {
    Custom* const node = dictNode(slot);
    if (isRed(node->values[4].p)) {
        if (isRed(node->values[3].p)) {
            paint(ownDictNode(node->values[3].p, token), kBlack);
            paint(ownDictNode(node->values[4].p, token), kBlack);
            paint(node, kRed);
        } else {
            Custom* const right = ownDictNode(node->values[4].p, token);
            const HPointer self = slot;
            slot = node->values[4].p;
            node->values[4].p = right->values[3].p;
            right->values[3].p = self;
            right->values[0].p = node->values[0].p;
            paint(node, kRed);
        }
    } else if (isRed(node->values[3].p) && isRed(dictNode(node->values[3].p)->values[3].p)) {
        Custom* const left = ownDictNode(node->values[3].p, token);
        paint(ownDictNode(left->values[3].p, token), kBlack);
        const HPointer self = slot;
        slot = node->values[3].p;
        node->values[3].p = left->values[4].p;
        paint(node, kBlack);
        left->values[4].p = self;
        paint(left, kRed);
    }
}

/// What an insertion puts in: the key as it is compared and as it is stored, the value, and the kind word of a node.
template <typename Key> struct Entry {
    Key key;
    Unboxable stored_key, value;
    u64 kinds;
};

template <typename Key> void insertHelp(HPointer& slot, u32 token, const Entry<Key>& entry) {
    if (slot.ptr_ind != 0) {
        Custom* const node = static_cast<Custom*>(Tokens::allocate(kDictNodeBytes));
        initHeader(node, Tag_Custom, 5, 0, token);
        node->ctor = kDictNodeCtor;
        node->unboxed = entry.kinds;
        paint(node, kRed);
        node->values[1] = entry.stored_key;
        node->values[2] = entry.value;
        node->values[3].p = node->values[4].p = hpFromBits(kEmptyDict);
        slot = wordOf(node);
        return;
    }
    const int c = compareKey(entry.key, dictNode(slot)->values[1]);
    Custom* const node = ownDictNode(slot, token);
    if (c == 0) {
        node->values[2] = entry.value;
        return;
    }
    insertHelp(node->values[c < 0 ? 3 : 4].p, token, entry);
    balance(slot, token);
}

template <typename Key, bool boxedKey, bool boxedValue>
HPtr dictInsert(Key key, Unboxable stored_key, u32 key_kind, Unboxable value, u32 value_kind, HPtr dict) {
    Tokens::sync();
    if (__builtin_expect(!Tokens::hasRoom(kDictHeadroom), 0)) {
        HPointer d = dict.toHPointer();
        HPointer k = boxedKey ? stored_key.p : hpFromBits(kRed), v = boxedValue ? value.p : hpFromBits(kRed);
        {
            StackRootGuard guard(&d, &k, &v);
            Allocator::instance().getCurrentThreadHeap()->ensureNurseryRoom(kDictHeadroom);
        }
        dict = HPtr::fromHPointer(d);
        if constexpr (boxedKey) {
            stored_key.p = k;
            key = HPtr::fromHPointer(k);
        }
        if constexpr (boxedValue) value.p = v;
        Tokens::sync();
    }
    HPointer root = dict.toHPointer();
    u32 token = root.ptr_ind == 0 ? Tokens::of(&dictNode(root)->header) : 0;
    if (token == 0) token = Tokens::create();
    const u64 kinds = (static_cast<u64>(key_kind) << 2) | (static_cast<u64>(value_kind) << 4);
    insertHelp<Key>(root, token, {key, stored_key, value, kinds});
    if (isRed(root)) paint(dictNode(root), kBlack);   // The path from the root down was made writable.
    return HPtr::fromHPointer(root);
}

inline Unboxable boxedField(HPtr v) { Unboxable u; u.p = v.toHPointer(); return u; }
inline Unboxable intField(i64 v) { Unboxable u; u.i = v; return u; }
inline Unboxable floatField(double v) { Unboxable u; u.f = v; return u; }
inline Unboxable charField(u32 v) { Unboxable u; u.i = 0; u.c = v; return u; }

} // namespace

// The last letters of a name say what the key and the value, or the element, are: v a boxed value, i an Int, f a Float,
// c a Char. All of these may collect.
extern "C" {

HPtr eco_token_array_set_v(i64 i, HPtr v, HPtr a) { return arraySet<true>(i, boxedField(v), 0, a); }
HPtr eco_token_array_set_i(i64 i, i64 v, HPtr a) { return arraySet<false>(i, intField(v), 1, a); }
HPtr eco_token_array_set_f(i64 i, double v, HPtr a) { return arraySet<false>(i, floatField(v), 2, a); }
HPtr eco_token_array_set_c(i64 i, u32 v, HPtr a) { return arraySet<false>(i, charField(v), 3, a); }
HPtr eco_token_array_push_v(HPtr v, HPtr a) { return arrayPush<true>(boxedField(v), 0, a); }
HPtr eco_token_array_push_i(i64 v, HPtr a) { return arrayPush<false>(intField(v), 1, a); }
HPtr eco_token_array_push_f(double v, HPtr a) { return arrayPush<false>(floatField(v), 2, a); }
HPtr eco_token_array_push_c(u32 v, HPtr a) { return arrayPush<false>(charField(v), 3, a); }

#define ECO_TOKEN_DICT_INSERT(SUFFIX, KEY, FIELD, KIND, BOXED)                                                         \
    HPtr eco_token_dict_insert_##SUFFIX##v(KEY k, HPtr v, HPtr d) {                                                    \
        return dictInsert<KEY, BOXED, true>(k, FIELD(k), KIND, boxedField(v), 0, d);                                   \
    }                                                                                                                  \
    HPtr eco_token_dict_insert_##SUFFIX##i(KEY k, i64 v, HPtr d) {                                                     \
        return dictInsert<KEY, BOXED, false>(k, FIELD(k), KIND, intField(v), 1, d);                                    \
    }                                                                                                                  \
    HPtr eco_token_dict_insert_##SUFFIX##f(KEY k, double v, HPtr d) {                                                  \
        return dictInsert<KEY, BOXED, false>(k, FIELD(k), KIND, floatField(v), 2, d);                                  \
    }                                                                                                                  \
    HPtr eco_token_dict_insert_##SUFFIX##c(KEY k, u32 v, HPtr d) {                                                     \
        return dictInsert<KEY, BOXED, false>(k, FIELD(k), KIND, charField(v), 3, d);                                   \
    }
ECO_TOKEN_DICT_INSERT(v, HPtr, boxedField, 0, true)
ECO_TOKEN_DICT_INSERT(i, i64, intField, 1, false)
ECO_TOKEN_DICT_INSERT(c, u32, charField, 3, false)
#undef ECO_TOKEN_DICT_INSERT

/// Takes the token of the array or dictionary `a` away, so that nothing that it reaches is written in place any more.
/// Does nothing if `a` has none. Never collects.
void eco_token_share(HPtr a) {
    const HPointer hp = a.toHPointer();
    if (hp.ptr_ind != 0 || hp.ptr == 0) return;
    Tokens::sync();
    Header* const h = static_cast<Header*>(addressOf(hp));
    if (h->tag == Tag_Custom && Tokens::of(h) != 0) h->refcount &= ~kTokenMask;
}

} // extern "C"
