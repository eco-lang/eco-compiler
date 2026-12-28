// The bit layout of every Eco heap object and of the word that refers to one.
//
// The collector, the runtime kernels and the code generator all read and write heap objects directly, so they must
// agree on every bit. This header is that agreement. It includes nothing from the rest of the project.
//
// A `Header` is the 64-bit word at the start of a heap object. Its `tag` says what kind of object follows. Its `size`
// is, for some kinds, a count whose unit depends on the tag. An object's footprint follows from its header word
// alone, which is what lets a collector step through memory object by object; `getObjectSizeFromHeader` in
// AllocatorCommon.hpp computes it.
//
// An `HPointer` is the 64-bit word for an Elm value held anywhere a boxed value goes. Bit 2, `ptr_ind`, divides these
// words into two kinds.
//
// With `ptr_ind` clear, the word refers to a heap object, and its low 43 bits are the object's address: objects are
// 8-byte aligned and lie below `HPOINTER_ADDRESS_LIMIT`, so no base or shift is needed. The word 0 is null. The bits
// above the address are 0 except in two cases, which `hpToAddr` ignores and `retarget` keeps:
//   - a tagged word holds a constructor index in bits 43-52, so that a `case` need not read the object
//     (`WORD_TAG_MASK`);
//   - a view has bit 53 set, and stands for a value paired with its hash (`VIEW_BIT`).
//
// With `ptr_ind` set, the word is an embedded constant, a value with no object behind it:
//   - False (0x4) or True (0x5);
//   - Empty (0x6), the one constant shared by Unit, the empty record, Nil, Nothing, the empty String and the empty
//     Bytes, although Nothing is a spare word in some types;
//   - a null-cons word, `(idx << 43) | 0b111`, in most cases a constructor without fields (`NULL_CONS_SHIFT`);
//   - a spare word, `(level << 43) | 0b110`, used in some types whose usual word for the constructor without fields
//     is taken (`spareWordFor`);
//   - a tagged constant, such as Empty with a constructor index in bits 43-52. When the index is not 0, that word has
//     the bits of a spare word, and only the value's type tells the two apart (`WORD_TAG_MASK`).
//
// The `constant` field of False is 0, as it is for a heap pointer, so a constant is recognised by `ptr_ind` and never
// by a non-zero `constant`.
//
// A field of a container need not hold an HPointer. Int, Float and Char may be stored raw, as the bits of the number
// itself, and the container records a 2-bit slot kind per field: 00 an HPointer (a boxed slot), 01 Int, 10 Float, 11
// Char. A Bool is always an HPointer in a heap field. Where the kinds live depends on the object: in `Header.unboxed`
// for a tuple, list cell, `Task`, `ElmHashed` and the objects whose elements share one kind, and in a bitmap after
// the header for `Custom`, `Record` and `Closure`. Objects with more fields than that bitmap covers carry the rest in
// extension kind words at their end, which the slot-kind accessors below find.
//
// A large String or Bytes may be split in two. A small header object (`LargeStringHeader`, `LargeByteHeader`) is an
// ordinary heap object; its `body` addresses the payload, which has no `Header` of its own and never moves. An
// external body goes one step further: `body` addresses an `ExternalBodyEntry`, which names memory that someone else
// owns. `largeBodyAddr` and the accessors beside it read both forms.
//
// Some objects carry a hash slot, a 32-bit cache in which 0 means that nothing is cached. The slot of a `Custom` or
// `Record` holds the object's value hash. A String's holds a state from which, with the length, its hash is computed.
// Each has its own section below.
//
// A pointer these functions return into an object is good only until the object may next move, which for an object in
// the nursery is the next collection. A large body is the exception, as it does not move.

#ifndef ECO_HEAP_H
#define ECO_HEAP_H

#include <assert.h>
#include <stddef.h>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace Elm {

// ============================================================================
// Primitive Type Aliases
// ============================================================================

typedef unsigned long long int u64;  ///< A 64-bit unsigned integer.
typedef unsigned int u32;            ///< A 32-bit unsigned integer.
typedef unsigned char u8;            ///< An 8-bit unsigned byte.
typedef unsigned short u16;          ///< A 16-bit unsigned integer.
typedef long long int i64;           ///< A 64-bit signed integer.
typedef double f64;                  ///< A 64-bit floating-point number.

// ============================================================================
// Header and Pointer Layout
// ============================================================================

/// The width in bits of `Header.tag` and of the tag of a `Forward` word.
#define TAG_BITS 5
/// The width in bits of the constructor index of a `Custom` and of the constructor code of a `Task`.
#define CTOR_BITS 16
/// The width in bits of an address in 8-byte units, as `HPointer.ptr` and `Forward`'s `forward_ptr` hold it.
#define POINTER_BITS 40
/// The width in bits of `Task.id`, an unused field. A `Process` id is a full 64-bit word.
#define ID_BITS 16

/// The exclusive upper bound on any heap address (2^43, 8 TB).
///
/// `HPointer.ptr` is `POINTER_BITS` wide and starts at bit 3, so an 8-byte-aligned address below this bound is its
/// own HPointer word. Memory that an HPointer refers to must be reserved below it.
#define HPOINTER_ADDRESS_LIMIT (1ULL << (POINTER_BITS + 3))

/// The kind of a heap object, stored in `Header.tag`.
///
/// Compiled code and the heap walkers depend on the numbers, so all of them must change together. Order is
/// significant: `Tag_Free` and `Tag_Forward` stay last, in that order, so that every live object's tag is below both.
/// A new tag goes just before `Tag_Free`, and the copies of `Tag_Forward`'s number in the code generator and the
/// parallel collector, which static assertions compare with this one, change with it.
typedef enum {
    Tag_Int,
    Tag_Float,
    Tag_Char,
    Tag_String,
    Tag_Tuple2,
    Tag_Tuple3,
    Tag_Cons,
    Tag_Custom,
    Tag_Record,
    Tag_DynRecord,
    Tag_FieldGroup,
    Tag_Closure,
    Tag_Process,
    Tag_Task,
    Tag_ByteBuffer,  ///< A `ByteBuffer`.
    Tag_Array,       ///< An `ElmArray`.
    Tag_StringRope,  ///< An `ElmStringRope`.
    Tag_StringSlice, ///< An `ElmStringSlice`.
    Tag_ByteBufferSlice, ///< An `ElmByteBufferSlice`.
    Tag_LargeStringHeader, ///< A `LargeStringHeader`.
    Tag_LargeByteHeader,   ///< A `LargeByteHeader`.
    // The two all-ASCII String forms.
    Tag_StringUtf8View,  ///< An `ElmStringUtf8View`.
    Tag_StringUtf8Leaf,  ///< An `ElmStringUtf8Leaf`.
    // The two chunked-list forms. A list spine may mix `Cons` cells and `ConsChunk` nodes.
    Tag_ConsChunk,   ///< A `ConsChunk`.
    Tag_ListBacking, ///< A `ListBacking`.
    Tag_Hashed,      ///< An `ElmHashed`.
    Tag_Tensor,      ///< An `ElmTensor`.
    Tag_Free,        ///< A free cell in the old generation; `header.size` is its size in bytes.
    Tag_Forward,     ///< A `Forward` word, in place of the header of an object a collector has moved.
} Tag;

/// The 64-bit word at the start of every heap object.
///
/// `tag` is a `Tag` and decides how the rest of the object, and the other fields of this word, are read. For an
/// object type whose comment gives `size` a unit, `size` is a count in that unit, and may hold a number of bytes
/// before the object's creator sets it. For any other type it must not be relied on: the creators of a `Cons`, for
/// one, store different numbers in it.
///
/// `unboxed` has one meaning per tag. For `Tuple2`, `Tuple3` and `Cons` it holds the 2-bit kinds of the fields, slot
/// i at bits [2i, 2i+1]. For `Task` and `ElmHashed` bits 1:0 are the kind of `value`. For `ElmArray` and
/// `ListBacking` bits 1:0 are the one kind every element has, and for `ConsChunk` the kind of the elements in its
/// run. For `Custom` and `Record` it is K, the number of extension kind words. For `ElmStringRope` it is the rope's
/// height.
///
/// `age` says how long a young object has lived. For an object that has never been a builder, in a semi-space nursery
/// it counts the minor collections survived; in a region nursery it is 1 after the first and stays so. Promotion sets
/// it to 0. When `HeapConfig::old_gen_bitmap_alloc` is off, bit 0 on a `Tag_Free` cell is a mark instead: set, the
/// cell is already on a free list, and the sweep must not merge it with its neighbours.
///
/// `builder` marks an object that runtime or compiled code is still filling. A builder must be young, is not
/// promoted, and keeps `age` 0, so that writing into it cannot make an old object refer to a young one. The bit must
/// be cleared before Elm code can reach the object.
///
/// `pin` forbids moving an object, where `builder` forbids promoting it. A pinned young object can still be promoted,
/// in place.
///
/// `refcount` is not a reference count. Its bits are used per tag:
///   - `Custom` and `Record`: bit 14 (`kHashSlotFlag`) says the object ends in a hash slot (`hashSlotPtr`). Bits 0-13
///     of a `Custom` hold its constructor-census id while that census is on (GCStats.hpp).
///   - `ElmString` and `ElmStringUtf8Leaf`: bit 14 says a String shorter than `kStringHashSlotMinUnits` has a hash
///     slot all the same.
///   - `LargeStringHeader` and `LargeByteHeader`: bit 0 (`kLargeExternalFlag`) says the body is external.
///   - `Tag_Free` cells: free-list links (OldGenSpace.hpp).
typedef struct {
    u32 tag : TAG_BITS;
    u32 color : 2; ///< A `Color`, the mark colour.
    u32 pin : 1; ///< Set on an object that must not be moved.
    u32 age : 2; ///< See the type comment.
    u32 unboxed : 6; ///< Kinds, K or a height; see the type comment.
    u32 refcount : 15; ///< Not a reference count; see the type comment.
    u32 builder : 1; ///< Set while the object is being filled.
    u32 size; ///< For some tags a count; see the type comment.
} Header;
static_assert(sizeof(Header) == 8, "Header must be 64 bits");

/// The code in `HPointer.constant` that says which embedded constant a word is.
///
/// It means something only when `ptr_ind` is set; a heap pointer has 0 here, as False does. The numbers are part of
/// the word format that compiled code uses. Those of False and True are their truth values.
typedef enum {
    Const_False = 0,
    Const_True  = 1,
    Const_Empty = 2, ///< Unit, the empty record, Nil, Nothing, empty String, empty Bytes; also a spare word
                     ///< or a tagged Empty.
    Const_NullCons = 3, ///< A null-cons word (`NULL_CONS_SHIFT`); its index is in `null_cons_idx`.
} Constant;

/// The word for a boxed Elm value: a reference to a heap object, or an embedded constant.
///
/// From the least significant bit: `constant` (bits 0-1) and `ptr_ind` (bit 2), then `ptr` (bits 3-42),
/// `null_cons_idx` (bits 43-52) and `padding` (bits 53-63). For a heap pointer `ptr` is the object's address divided
/// by 8 and the two fields below it are 0, so bits 0-42 are the address itself.
///
/// `null_cons_idx` holds the index of a null-cons word, the level of a spare word, or the constructor index of a
/// tagged word, which may be a heap pointer or a constant. `padding` is 0, except that a view has its lowest bit set
/// (`VIEW_BIT`). Because of those two fields, the whole word of a heap pointer is not always the address: read the
/// address with `hpToAddr`, and replace it with `retarget`.
///
/// The bit-field layout is implementation-defined. HPointerLayoutTest checks at run time that False, True and Empty
/// have the words given at the top of this file, and that null-cons words and untagged heap addresses are classified
/// correctly.
typedef struct {
    u64 constant : 2;
    u64 ptr_ind  : 1;
    u64 ptr      : POINTER_BITS;
    u64 null_cons_idx : 10;
    u64 padding  : 11;
} HPointer;
static_assert(sizeof(HPointer) == 8, "HPointer must be 64 bits");

/// The bit position of `HPointer.ptr_ind` within the word.
#define PTR_IND_BIT 2

/// An HPointer word as it crosses a C-linkage boundary.
///
/// Compiled code declares the same value as `ptr addrspace(1)`. The two declarations agree only if the platform
/// passes and returns a struct with one 64-bit member as it does a pointer; this header relies on that and checks
/// only the size.
struct HPtr {
    u64 bits;
    /// Returns the `HPtr` whose word is `b`.
    static HPtr fromBits(u64 b) { return HPtr{b}; }
    /// Returns the word.
    u64 toBits() const { return bits; }
    /// Returns the `HPtr` with the same word as `hp`.
    static HPtr fromHPointer(HPointer hp) { HPtr h; memcpy(&h.bits, &hp, 8); return h; }
    /// Returns the `HPointer` with the same word.
    HPointer toHPointer() const { HPointer hp; memcpy(&hp, &bits, 8); return hp; }
};
static_assert(sizeof(HPtr) == 8, "HPtr must be 64 bits");

/// One field of a container: a boxed `HPointer`, or a raw Int, Float or Char.
///
/// Nothing in the union says which member is live. The container's slot kind for the field does, and reading any
/// other member gives a meaningless value.
typedef union {
    HPointer p;
    i64 i;
    f64 f;
    u32 c;  ///< A Char as a Unicode code point. Write it with `unboxedChar`, so that bits 32-63 are 0.
} Unboxable;
static_assert(sizeof(Unboxable) == 8, "Unboxable must be 64 bits");

// ============================================================================
// 2-Bit Slot Kind Accessors
// ============================================================================
//
// A kind word holds the 2-bit kinds of up to 32 slots, slot i at bits [2i, 2i+1]: 00 a boxed HPointer (`.p`), 01 Int
// (`.i`), 10 Float (`.f`), 11 Char (`.c`, a u32 code point zero-extended to 64 bits).

/// Returns the kind of slot `index` in the kind word `bitmap`. `index` must be below 32 (asserted).
inline u64 fieldKind(u64 bitmap, unsigned index) {
    assert(index < 32 && "fieldKind: index past one 64-bit kind word (use the slot-kind accessors)");
    return (bitmap >> (2 * index)) & 0x3ULL;
}

/// Returns the kind of field `index` of a tuple, given its `header.unboxed`. `index` must be below 3 (asserted).
inline u32 tupleFieldKind(u32 headerUnboxed, unsigned index) {
    assert(index < 3 && "tupleFieldKind: header.unboxed holds 3 slots");
    return (headerUnboxed >> (2 * index)) & 0x3U;
}

/// Returns `bitmap` with the kind of slot `index` replaced by the low 2 bits of `kind`. `index` must be below 32
/// (asserted).
inline u64 bitmapSetKind(u64 bitmap, unsigned index, u64 kind) {
    assert(index < 32 && "bitmapSetKind: index past one 64-bit kind word");
    const u64 shift = 2ULL * index;
    const u64 mask  = 0x3ULL << shift;
    return (bitmap & ~mask) | ((kind & 0x3ULL) << shift);
}

/// Returns a mask with bit i set for each of the first `numSlots` slots that holds an HPointer.
///
/// `kindBitmap` describes slots 0 to 31; slots 32 to 63 are reported as holding HPointers, whatever their kind.
/// `numSlots` must be at most 64 (asserted).
inline u64 pointerMaskFromKindBitmap(u64 kindBitmap, unsigned numSlots) {
    assert(numSlots <= 64 && "pointerMaskFromKindBitmap: mask covers 64 slots; use pushRootsByKinds");
    u64 mask = 0;
    for (unsigned i = 0; i < numSlots; ++i)
        if (i >= 32 || fieldKind(kindBitmap, i) == 0) mask |= (1ULL << i);
    return mask;
}

// ---- Wide objects ---- A Custom, Record or Closure keeps the kinds of its first fields in a bitmap after the
// header. The kinds of the rest are in extension kind words, 32 slots per word, in the object's tail. The accessors
// that read them follow the Closure type below.

/// The number of field kinds a `Custom`'s own `unboxed` bitmap holds.
constexpr u32 CUSTOM_HDR_SLOTS   = 24;
/// The number of field kinds a `Record`'s own `unboxed` bitmap holds.
constexpr u32 RECORD_HDR_SLOTS   = 32;
/// The number of parameter kinds a `Closure`'s own `unboxed` bitmap holds.
constexpr u32 CLOSURE_HDR_SLOTS  = 20;
/// The number of slot kinds in one extension kind word.
constexpr u32 SLOTS_PER_EXT_WORD = 32;
/// The most fields a `Custom` may have; K then fits `Header.unboxed`, as checked below.
constexpr u32 CUSTOM_MAX_FIELDS  = 2040;
/// The most fields a `Record` may have; K then fits `Header.unboxed`, as checked below.
constexpr u32 RECORD_MAX_FIELDS  = 2047;
/// The largest stage arity of a `Closure`, the number of arguments its evaluator takes: the most that the 11-bit
/// `max_values` can hold.
constexpr u32 CLOSURE_MAX_ARITY  = 2047;
/// The fewest elements for which the code that builds a list makes chunks; a shorter list is made of `Cons` cells. The
/// runtime and the compiled list templates both read it.
constexpr u32 LIST_CHUNK_MIN_ELEMS = 4;
/// The largest stage arity for which an `EvaluatorDesc` has a `sat` table.
///
/// It must not exceed `CLOSURE_HDR_SLOTS`: a call through `sat` compares argument kinds with the closure's own bitmap
/// only. The code that guards such a call and the code that emits descriptors must both use this value.
constexpr u32 SAT_MAX_ARITY      = CLOSURE_HDR_SLOTS;
static_assert(SAT_MAX_ARITY <= CLOSURE_HDR_SLOTS, "c3 reads kinds from the header word only");

/// Returns how many extension kind words an object with `n` slots needs when its own bitmap holds
/// `hdrSlots` of them.
constexpr u32 extWords(u32 n, u32 hdrSlots) {
    return n > hdrSlots ? (n - hdrSlots + SLOTS_PER_EXT_WORD - 1) / SLOTS_PER_EXT_WORD : 0;
}
/// Returns the kind of slot `i` in the kind word `word`. `i` must be below 32 (asserted).
inline u32 kindInWord(u64 word, u32 i) {
    assert(i < 32);
    return static_cast<u32>(word >> (2 * i)) & 3u;
}

// ============================================================================
// HPointer words
// ============================================================================
//
// Functions that turn an HPointer into its word and back, classify a word, and encode a forwarding address.

/// Returns the 64-bit word of `hp`.
inline u64 hpBits(HPointer hp) {
    u64 b;
    std::memcpy(&b, &hp, sizeof(b));
    return b;
}
/// Returns the HPointer whose word is `b`.
inline HPointer hpFromBits(u64 b) {
    HPointer hp;
    std::memcpy(&hp, &b, sizeof(hp));
    return hp;
}

/// Returns the address `hp` refers to: the low 43 bits of its word, without a constructor index or view bit.
///
/// `hp` must not be an embedded constant, for which the result is not an address. The null word gives null. The
/// object is not read, so a `Forward` word there is not followed.
inline void* hpToAddr(HPointer hp) {
    return reinterpret_cast<void*>(hpBits(hp) & ((1ULL << (POINTER_BITS + 3)) - 1));
}

/// The mask of bits 43-52 of a word, the field `null_cons_idx`.
///
/// In a word of a tagged union, a custom type for which the compiler chose this form, they hold the constructor's
/// declaration index. A constructor without fields is its null-cons word, which has the index there already. Any
/// other is `word | (idx << 43)`, where `word` refers to the constructor's `Custom` or, for a bare constructor, is
/// the word of its one field, and no object stands for the constructor itself. A bare constructor's word can
/// therefore be a constant: over an empty String it is Empty with the index added, which has the bits of a spare word
/// unless the index is 0.
#define WORD_TAG_MASK (0x3FFULL << 43)

/// Returns bits 43-52 of the word `b`: the constructor index of a tagged word, the index of a null-cons word or the
/// level of a spare word, and 0 for a word that has none of these.
inline u32 wordTag(u64 b) { return static_cast<u32>((b & WORD_TAG_MASK) >> 43); }

/// The view bit, bit 53 of a word: set, the word stands for a `Hash.Hashed`, a value paired with its hash.
///
/// It is the value's own word with this bit added, and must refer to an object that carries a hash slot: a `Custom`
/// or `Record` (`hasHashSlot`) or a String (`stringHashSlot`). Any other value, and one that is itself a view, is
/// paired with its hash by an `ElmHashed` instead. A word with the bit set must not be used as the plain value's
/// word; `stripView` gives that.
#define VIEW_BIT (1ULL << 53)

/// The bits of a heap word that a collector must keep when it moves the object: the constructor index (43-52) and the
/// view bit.
#define WORD_KEEP_MASK (WORD_TAG_MASK | VIEW_BIT)

/// Returns whether the word `b` is a `Hash.Hashed` view. Only a heap word may have the bit.
inline bool isViewBits(u64 b) { return (b & VIEW_BIT) != 0; }

/// Returns the word `b` without its view bit: for a view, the word of the value, which may be a tagged word.
inline u64 stripView(u64 b) { return b & ~VIEW_BIT; }

/// Returns the word for the object now at `newAddr` with the constructor index and view bit of `old`, the word that
/// referred to it before it moved.
///
/// Code that moves an object must write references back through this, or those bits are lost. `newAddr` must be
/// 8-byte aligned and below `HPOINTER_ADDRESS_LIMIT`; nothing here checks it.
inline HPointer retarget(HPointer old, void* newAddr) {
    return hpFromBits(reinterpret_cast<u64>(newAddr) | (hpBits(old) & WORD_KEEP_MASK));
}

/// Returns whether the word `b` is an embedded constant, null-cons and spare words included, rather than a heap
/// pointer. The null word 0 is not a constant.
inline bool isConstantBits(u64 b) { return hpFromBits(b).ptr_ind != 0; }

/// Returns whether the word `b` is the Empty constant, whatever `null_cons_idx` holds. Spare words and tagged forms
/// of Empty are therefore accepted too; `isExactEmptyBits` accepts only the word whose `null_cons_idx` is 0.
inline bool isEmptyBits(u64 b) {
    HPointer hp = hpFromBits(b);
    return hp.ptr_ind != 0 && hp.constant == Const_Empty;
}

/// Returns the Bool value, 0 or 1, of the word `b`. The result means something only when `b` is False or True.
inline u64 boolValueBits(u64 b) {
    return hpFromBits(b).constant & 1u;
}

/// The bit position of `HPointer.null_cons_idx` within the word.
///
/// A constructor without fields is never a heap object. Unless its value is False, True, Empty or a spare word, it is
/// the null-cons word `(idx << NULL_CONS_SHIFT) | 0b111`, where idx is its zero-based declaration index. A kernel may
/// also make null-cons words with indexes of its own choice; JSON null is one (JsonValue.hpp).
#define NULL_CONS_SHIFT 43
/// The largest index a null-cons word can hold, all 10 bits of `null_cons_idx`. The compiler rejects a
/// program that needs a larger one, by a limit of its own that check-ctor-tags.sh compares with this.
#define NULL_CONS_MAX   1023

/// Returns whether the word `b` is a null-cons word.
inline bool isNullConsBits(u64 b) {
    HPointer hp = hpFromBits(b);
    return hp.ptr_ind != 0 && hp.constant == Const_NullCons;
}

/// Returns the index held in the null-cons word `b`. `b` must be a null-cons word.
inline u32 nullConsTagBits(u64 b) {
    return static_cast<u32>(hpFromBits(b).null_cons_idx);
}

/// Returns the null-cons word for index `idx`. `idx` must be at most `NULL_CONS_MAX`; nothing here checks it, and a
/// larger index spills into `padding`.
inline u64 nullConsWordFor(u32 idx) {
    return (static_cast<u64>(idx) << NULL_CONS_SHIFT)
         | (1ULL << PTR_IND_BIT) | Const_NullCons;                  // …0b111
}

/// Returns the spare word of level `level`: Empty with `level` in `null_cons_idx`, `(level << NULL_CONS_SHIFT) |
/// 0b110`.
///
/// It serves nullable types. A nullable type is a custom type of one constructor without fields and one with a single
/// field for which the compiler makes a value of the second the field's own word. The first constructor then needs a
/// null word that no field value can be. The compiler gives it the spare word of level `NULL_CONS_MAX`, and one level
/// less for each nullable type among its fields' own, one inside the other. Levels thus keep nested nullable types
/// apart, and none is as low as the index of a tagged word (`WORD_TAG_MASK`) (plans/spooky-relation-cures.md).
///
/// Code that looks only at `ptr_ind` and `constant` takes a spare word for Empty, so a test for Empty itself must use
/// `isExactEmptyBits`. `level` must be 1 to `NULL_CONS_MAX`; nothing here checks it.
inline u64 spareWordFor(u32 level) {
    return (static_cast<u64>(level) << NULL_CONS_SHIFT)
         | (1ULL << PTR_IND_BIT) | Const_Empty;                     // …0b110
}

/// Returns whether the word `b` is the Empty constant with a non-zero `null_cons_idx`. A spare word has that form,
/// and so has Empty tagged with a constructor index other than 0 (`WORD_TAG_MASK`); only the value's type tells the
/// two apart.
inline bool isSpareWord(u64 b) {
    HPointer hp = hpFromBits(b);
    return hp.ptr_ind != 0 && hp.constant == Const_Empty && hp.null_cons_idx != 0;
}

/// Returns whether the word `b` is exactly the Empty constant, 0x6, with nothing in `null_cons_idx`.
inline bool isExactEmptyBits(u64 b) {
    return b == ((1ULL << PTR_IND_BIT) | Const_Empty);
}

/// Returns the null word of a nullable type (see `spareWordFor`), decoded from `packedNullName`, the `null_name`
/// field of the type's entry in the type table: bit 20 is set for a null-cons word and clear for Empty or a spare
/// word, and bits 21-30 are the word's index or level.
inline u64 nullableNullWord(u32 packedNullName) {
    u64 index = (packedNullName >> 21) & 0x3FFu;
    u64 constant = (packedNullName & (1u << 20)) ? Const_NullCons : Const_Empty;
    return (index << NULL_CONS_SHIFT) | (1ULL << PTR_IND_BIT) | constant;
}

/// The constructor tag that a `case` sees for the Empty constant, which stands for values of several types and so has
/// no declaration index of its own.
///
/// The compiler gives the matching branches the same number, `Compiler.IR.Runtime.CtorTag.constantTag`, and codegen
/// has a copy in `value_enc::ConstantTag`; check-ctor-tags.sh compares the three. It is one of the tags reserved from
/// `CTOR_RESERVED_MIN` up.
#define CONSTANT_TAG 0xFFFD

/// The lowest reserved constructor tag.
///
/// The compiler rejects a declaration index this large, so a `Custom` whose `ctor` is in this range can be recognised
/// without knowing its type. The tags in use are listed here; a static assertion in SeqDictLayout.hpp compares those
/// after the JSON block with each other:
///   - 0xFFF0 to 0xFFF9, the forms of a JSON value (JsonValue.hpp);
///   - 0xFFFA `CTOR_DYNAMIC`;
///   - 0xFFFB `CTOR_SEQDICT`, a SeqDict (SeqDictLayout.hpp);
///   - 0xFFFC `CTOR_Router` and 0xFFFE `CTOR_StackFrame` (HeapHelpers.hpp);
///   - 0xFFFD `CONSTANT_TAG`, which no object has;
///   - 0xFFFF `CTOR_DICT_RBNODE`, a node of a Dict (elm-kernel).
#define CTOR_RESERVED_MIN 0xFFF0

/// The constructor tag of eco/system's `Dynamic`: a `Custom` of two fields, a type id (a raw Int) and a value of that
/// type. The value may be raw or boxed, as its slot kind says.
#define CTOR_DYNAMIC 0xFFFA

/// Returns the `Forward` address field for the address `newObj`: the address divided by 8.
///
/// A forward word cannot hold the address in place, as an HPointer does, because its low bits hold the tag. The
/// second parameter is unused.
inline u64 encodeForwardPtr(void* newObj, char* /*heap_base*/) {
    return static_cast<u64>(reinterpret_cast<uintptr_t>(newObj)) >> 3;
}
/// Returns the address that the `Forward` address field `forwardPtr` holds. The second parameter is unused.
inline char* decodeForwardPtr(u64 forwardPtr, char* /*heap_base*/) {
    return reinterpret_cast<char*>(static_cast<uintptr_t>(forwardPtr) << 3);
}

// ============================================================================
// Elm Value Types
// ============================================================================

/// A boxed Float.
typedef struct {
    Header header;
    f64 value;
} ElmFloat;

/// A boxed Int.
typedef struct {
    Header header;
    i64 value;
} ElmInt;

/// A boxed Char: one Unicode code point, 0 to 0x10FFFF. A lone surrogate is its own unit value.
typedef struct {
    Header header;
    u32 value;
    u32 padding;  ///< Keeps the size a multiple of 8.
} ElmChar;

/// Expands to the attribute that aligns a type to `X` bytes. With 8, the size of a type is a multiple of 8 even when
/// its fields alone would not make it one.
#define ALIGN(X) __attribute__((aligned(X)))
/// A String stored as UTF-16 code units in the object.
///
/// `header.size` is the length in UTF-16 units. No String of length 0 is allocated; the empty String is the Empty
/// constant. When the String has a hash slot (`flatStringHasSlot`), the slot is the object's last 4 bytes, and
/// `flatStringByteSize` counts it.
struct ALIGN(8) elm_string {
    Header header;
    u16 chars[];
};
typedef struct elm_string ElmString;

/// A String that is a run of the UTF-16 units of another, shared rather than copied.
///
/// `header.size` is the length of the run in units and `offset` its first index in `base`. `base` must be an
/// `ElmString` or a `LargeStringHeader`, never another slice, and is the only field a collector traces.
struct ALIGN(8) elm_string_slice {
    Header header;
    HPointer base;
    u32 offset;
    u32 hashSlot;
};
typedef struct elm_string_slice ElmStringSlice;

/// A String that is the concatenation of two others, `left` then `right`.
///
/// `header.size` is the total length in UTF-16 units. `left` and `right` are the only fields a collector traces.
/// `header.unboxed` is the rope's height, 1 + the greater height of `left` and `right`, where a String that is not a
/// rope has height 0. Nothing bounds the height of a chain of appends, so the stored value stops at `kRopeHeightMax`:
/// a rope with that value may be higher, and a walk that sizes its stack by the height must allow for it.
struct ALIGN(8) elm_string_rope {
    Header header;
    HPointer left;
    HPointer right;
    u32 hashSlot;
    u32 leafCount;  ///< The leaf count of `left` plus that of `right`; a String that is not a rope counts 1.
};
typedef struct elm_string_rope ElmStringRope;

/// A large String: an ordinary heap object that refers to its UTF-16 units held elsewhere.
///
/// `header.size` is the length in UTF-16 units; the body does not record it. `body` addresses the first unit, or an
/// `ExternalBodyEntry` when `hasExternalBody` says so. There is no `Header` at that address, so it must not be
/// resolved as an object: read the units with `largeStringChars`. The body does not move while the String is alive.
struct ALIGN(8) elm_large_string_header {
    Header header;
    HPointer body;
    u32 hashSlot;
    u32 _padding;
};
typedef struct elm_large_string_header LargeStringHeader;

/// Large Bytes: the counterpart of `LargeStringHeader` for bytes. `header.size` is the length in bytes, and the body
/// is read with `largeBytesData`.
struct ALIGN(8) elm_large_byte_header {
    Header header;
    HPointer body;
};
typedef struct elm_large_byte_header LargeByteHeader;
static_assert(sizeof(LargeStringHeader) == 24, "LargeStringHeader must be 24 bytes");
static_assert(sizeof(LargeByteHeader) == 16, "LargeByteHeader must be 16 bytes");

/// The body of an external large String or Bytes: what `body` addresses when the header has `kLargeExternalFlag`.
///
/// `data` is the first payload unit, in memory the entry does not own. `buffer` is the `ext::Buffer`
/// (ExternalBody.hpp) that keeps that memory lent. Neither pointer may be null. An entry has no `Header`.
///
/// An entry in the heap holds one reference on `buffer`, which is dropped when the entry is freed, and the collector
/// treats the entry as it does any other large body. An entry in a snapshot is snapshot memory, which no collector
/// frees; the snapshot holds the reference, and drops it when it is itself freed.
struct ExternalBodyEntry {
    void* data;
    void* buffer;
};

/// The bit of `header.refcount` that says a `LargeStringHeader` or `LargeByteHeader` has an external body, one whose
/// `body` addresses an `ExternalBodyEntry`. A copy of the header must keep it.
constexpr u32 kLargeExternalFlag = 1u;
/// Returns whether the large String or Bytes whose header is `h` has an external body. `h` must not be null.
inline bool hasExternalBody(const Header* h) { return (h->refcount & kLargeExternalFlag) != 0; }

// Code that does not manage large bodies itself must read them through these accessors. In the directories it
// searches, check-large-body-access.sh rejects `->body` in a file that names a large header type, unless the file is on
// its list of allocator files. Resolving a body as an object would read its first payload bytes as a `Header`. A
// pointer into a large body stays valid while the String or Bytes is alive, since a body does not move. The payload of
// an external body must not be written, and any other only by the code that has just allocated it.

/// The distance in bytes from a large body's address to its first payload unit: zero, because the body has no header.
constexpr size_t kLargeBodyPayloadOffset = 0;
/// Returns the address of the payload of a large String or Bytes whose header is `hdr` and whose `body` word is
/// `body`: the body's own address, or an external entry's `data`. `hdr` must not be null.
inline void* largeBodyAddrOf(const Header* hdr, HPointer body) {
    void* b = hpToAddr(body);
    if (__builtin_expect(hasExternalBody(hdr), 0)) return static_cast<ExternalBodyEntry*>(b)->data;
    return b;
}
/// Returns the address of the payload of the large String `h`. `h` must not be null.
inline void* largeBodyAddr(const LargeStringHeader* h) { return largeBodyAddrOf(&h->header, h->body); }
/// Returns the address of the payload of the large Bytes `h`. `h` must not be null.
inline void* largeBodyAddr(const LargeByteHeader* h) { return largeBodyAddrOf(&h->header, h->body); }
/// Returns the UTF-16 units of the large String `h`, which must not be null; there are `h->header.size` of them.
inline u16* largeStringChars(const LargeStringHeader* h) {
    return reinterpret_cast<u16*>(static_cast<char*>(largeBodyAddr(h)) + kLargeBodyPayloadOffset);
}
/// Returns the bytes of the large Bytes `h`, which must not be null; there are `h->header.size` of them.
inline u8* largeBytesData(const LargeByteHeader* h) {
    return reinterpret_cast<u8*>(static_cast<char*>(largeBodyAddr(h)) + kLargeBodyPayloadOffset);
}
/// Returns the UTF-16 units of `obj`, which must be an `ElmString` or a `LargeStringHeader`, and not null. For an
/// `ElmString` the pointer is into `obj` itself, so it is valid only until `obj` may next move.
inline u16* flatStringChars(void* obj) {
    if (static_cast<Header*>(obj)->tag == Tag_LargeStringHeader)
        return largeStringChars(static_cast<LargeStringHeader*>(obj));
    return static_cast<ElmString*>(obj)->chars;
}

/// Bytes that are a run of the bytes of a `ByteBuffer` or `LargeByteHeader`, shared rather than copied.
///
/// `header.size` is the length of the run and `offset` its first index in `base`. `base` must not be another slice,
/// and is the only field a collector traces.
struct ALIGN(8) elm_bytebuffer_slice {
    Header header;
    HPointer base;
    u32 offset;
    u32 _padding;
};
typedef struct elm_bytebuffer_slice ElmByteBufferSlice;
static_assert(sizeof(ElmByteBufferSlice) == 24, "ElmByteBufferSlice must be 24 bytes");

/// A value paired with its hash: eco/system's `Hash.Hashed`, in the form of an object of its own.
///
/// It is used where a view (`VIEW_BIT`) cannot be: for a value that has no hash slot, or that is itself a view.
/// `hash` is the value's hash as `Hash.hash` gives it, which is never 0. `header.unboxed` bits 1:0 are the kind of
/// `value` (`hashedValueKind`), and an Int, Float or Char is held raw. `value` is the only field a collector traces,
/// and only when its kind is 0. `header.size` is 0. An `ElmHashed` must be complete before Elm code can see it, and
/// not be written after that.
struct ALIGN(8) elm_hashed {
    Header header;
    u32 hash;
    u32 reserved; ///< 0; keeps `value` 8-byte aligned.
    Unboxable value;
};
typedef struct elm_hashed ElmHashed;
static_assert(sizeof(ElmHashed) == 24, "ElmHashed must be 24 bytes");
#ifdef __cplusplus
/// Returns the slot kind of the value of `hd`: 0 boxed, 1 Int, 2 Float, 3 Char. `hd` must not be null.
inline u32 hashedValueKind(const ElmHashed* hd) { return hd->header.unboxed & 0x3; }
#endif

/// The element type of an `ElmTensor`. The numbers are stored in objects and passed to kernels, so they must not be
/// changed.
enum TensorDType : u8 { TDT_F64 = 0, TDT_F32 = 1, TDT_I64 = 2, TDT_I32 = 3, TDT_U8 = 4, TDT_Bool = 5 };

/// The highest rank, or number of dimensions, of an `ElmTensor`.
constexpr u32 kTensorMaxRank = 8;

/// The most elements an `ElmTensor` may have. It is 8 less than the greatest 32-bit signed integer, which is taken to
/// be the longest array the JVM back end can allocate; the same limit applies here so that it does not depend on the
/// back end.
constexpr i64 kTensorMaxElements = 2147483639;

/// A tensor: its shape and its elements in one object that holds no HPointers.
///
/// `dims` has `rank` entries, none negative. The elements follow them in row-major order, at `tensorData`, and there
/// are `tensorCount` of them. `header.size` is the number of 8-byte words after the 16-byte fixed part: the
/// dimensions, and the element bytes rounded up to a word (`tensorTailWords`). A tensor must be complete before Elm
/// code can see it, and not be written after that.
struct ALIGN(8) elm_tensor {
    Header header;
    u8 dtype;     ///< A `TensorDType`.
    u8 rank;      ///< At most `kTensorMaxRank`.
    u16 flags;    ///< Reserved; 0.
    u32 reserved; ///< Reserved; 0.
    i64 dims[];   ///< `rank` entries; the elements follow.
};
typedef struct elm_tensor ElmTensor;
static_assert(sizeof(ElmTensor) == 16, "ElmTensor's fixed part must be 16 bytes");
static_assert(offsetof(ElmTensor, dims) == 16, "dims must follow the fixed part");
#ifdef __cplusplus
/// Returns the size in bytes of one element of type `dtype`, a `TensorDType`. A number that is not one gives 1.
inline u32 tensorElemWidth(u8 dtype) {
    switch (dtype) {
        case TDT_F64:
        case TDT_I64: return 8;
        case TDT_F32:
        case TDT_I32: return 4;
        default: return 1;
    }
}
/// Returns the number of elements of `t`: the product of its dimensions, which is 1 for rank 0. `t` must not be null.
inline i64 tensorCount(const ElmTensor* t) {
    i64 n = 1;
    for (u32 i = 0; i < t->rank; i++) n *= t->dims[i];
    return n;
}
/// Returns the address of the first element of `t`, valid until `t` may next move. `t` must not be null.
inline u8* tensorData(ElmTensor* t) { return reinterpret_cast<u8*>(t->dims + t->rank); }
/// Returns the address of the first element of the constant tensor `t`, valid until `t` may next move. `t` must not
/// be null.
inline const u8* tensorData(const ElmTensor* t) { return reinterpret_cast<const u8*>(t->dims + t->rank); }
/// Returns the `header.size` of a tensor of `rank` dimensions and `count` elements of type `dtype`: one word per
/// dimension, and the element bytes rounded up to a word.
inline u64 tensorTailWords(u8 rank, i64 count, u8 dtype) {
    return static_cast<u64>(rank) + (static_cast<u64>(count) * tensorElemWidth(dtype) + 7) / 8;
}
#endif

/// A pair. `header.unboxed` holds the kinds of `a` and `b`.
typedef struct {
    Header header;
    Unboxable a;
    Unboxable b;
} Tuple2;

/// A triple. `header.unboxed` holds the kinds of `a`, `b` and `c`.
typedef struct {
    Header header;
    Unboxable a;
    Unboxable b;
    Unboxable c;
} Tuple3;

/// A list cell: one element and the rest of the list.
///
/// `header.unboxed` bits 1:0 hold the kind of `head`. `tail` is always boxed, and is Nil, another `Cons` or a
/// `ConsChunk`.
typedef struct {
    Header header;
    Unboxable head;
    HPointer tail;
} Cons;

/// A non-empty list whose first elements are a run of a `ListBacking`, followed by the list `next`.
///
/// The run is `backing->elems[offset, offset + k)`, where k is the smaller of `len` and the backing's capacity less
/// `offset`. `len` is the length of the whole list, run and `next` together, so `len == k + length(next)`, and `next`
/// is Nil when `len` does not exceed the run. `header.unboxed` bits 1:0 are the kind of the run's elements and must
/// equal the backing's. Nothing here enforces these rules; the code that builds a chunk must keep them.
typedef struct {
    Header header;
    HPointer backing; ///< A `ListBacking`.
    u32 offset;       ///< The index in the backing of the first element.
    u32 len;          ///< The length of the whole list, not of the run.
    HPointer next;    ///< The list after the run: Nil, a `Cons` or a `ConsChunk`.
} ConsChunk;

/// The elements that `ConsChunk` nodes share, all of one kind.
///
/// `header.size` is the capacity in elements, and `header.unboxed` bits 1:0 the kind of every element. When that kind
/// is boxed, a collector traces `elems[hd, capacity)`, so those slots must hold valid or null words whenever a
/// collection may run; slots below `hd` are not read. A `ListBacking` must not be changed once Elm code can see it.
typedef struct {
    Header header;
    u32 hd;         ///< The first slot in use.
    u32 _pad;
    Unboxable elems[];
} ListBacking;

/// A value of a custom type, built by a constructor with at least one field. Not every such value is a `Custom`: the
/// compiler makes some constructors of one field that field's own word (`WORD_TAG_MASK`, `spareWordFor`).
///
/// `header.size` is the number of fields, and `header.unboxed` is K, the number of extension kind words, which follow
/// the fields and hold the kinds from field `CUSTOM_HDR_SLOTS` on. `customSlotKind` reads a field's kind. One more
/// word, the hash slot, may follow those (`hasHashSlot`).
typedef struct {
    Header header;
    u64 ctor : CTOR_BITS;    ///< The constructor's declaration index, a reserved tag (`CTOR_RESERVED_MIN`), or
                             ///< another number that a kernel gives it.
    u64 unboxed : 48;        ///< The kinds of fields 0 to 23.
    Unboxable values[];
} Custom;

/// A record.
///
/// `header.size` is the number of fields, and `header.unboxed` is K, the number of extension kind words, which follow
/// the fields and hold the kinds from field `RECORD_HDR_SLOTS` on. `recordSlotKind` reads a field's kind. One more
/// word, the hash slot, may follow those (`hasHashSlot`).
typedef struct {
    Header header;
    u64 unboxed; ///< The kinds of fields 0 to 31.
    Unboxable values[];
} Record;

/// A record whose field names are given at run time by a `FieldGroup`.
///
/// `header.size` is the number of values. A collector traces every value, and `fieldgroup`, as an HPointer.
typedef struct {
    Header header;
    u64 unboxed; ///< Not read by the collector, which takes every value to be boxed.
    HPointer fieldgroup;
    HPointer values[];
} DynRecord;

/// The field names of a `DynRecord`, as 32-bit identifiers. `header.size` is the number of entries the object has
/// room for, which decides its size. It holds no HPointers.
typedef struct {
    Header header;
    u32 count;
    u32 fields[];
} FieldGroup;

/// The generic entry of an evaluator, the compiled function behind a closure.
///
/// It is called with an array holding all the evaluator's arguments, one 64-bit entry each: an HPointer word or a raw
/// Int, Float or Char, by the parameter's kind. The declared return type is right only for an evaluator whose
/// `result_kind` is 0, which returns an HPointer word. Any other must be cast, before the call, to a function that
/// returns an Int as `int64_t`, a Float as `double` or a Char as `uint32_t`.
typedef void *(*EvalFunction)(void *[]);

/// The description of one evaluator, the compiled function a `Closure` calls.
///
/// It is not a heap object, and no collector traces it. Compiled code has its descriptors as static data;
/// `ecoDescForKernelEvaluator` makes others at run time and never frees them. Its layout is fixed: the compiler emits
/// it and has the offset of `sat` as a constant of its own, which the assertions after `Closure` protect.
///
/// `sat[N]` is the entry for a call that supplies the last N arguments of a closure of this evaluator: it reads the
/// closure's captures in place and calls the target directly. `sat` has `stage_arity + 1` entries when `stage_arity`
/// is at most `SAT_MAX_ARITY`, and none otherwise, so a caller must compare the closure's `max_values` with that
/// limit first. An entry may be null, and then the call must go another way.
struct EvaluatorDesc {
    EvalFunction   generic;      ///< The entry that takes an argument array.
    u64            kinds;        ///< The kinds of parameters 0 to 31, or 0 when they were not recorded, so 0
                                 ///< does not show that they are boxed. Read the closure's own kinds instead.
    unsigned char  _pad_sa;      ///< 0.
    unsigned char  result_kind;  ///< The `ParamKind` the evaluator returns.
    unsigned short stage_arity;  ///< The number of parameters, at most `CLOSURE_MAX_ARITY`.
    unsigned int   _pad1;
    void*          sat[];        ///< Indexed by the number of new arguments; `sat[0]` is unused.
};

/// A function value: an evaluator together with the arguments already applied to it.
///
/// `max_values` is the stage arity, the number of arguments the evaluator takes, and `n_values` the number already
/// held in `values`. A call that brings the two together runs the evaluator.
///
/// The kinds of parameters 0 to 19 are in `unboxed`. Those of the rest are in K =
/// `extWords(max_values, CLOSURE_HDR_SLOTS)` extension kind words, the last K words of the object. In a closure made
/// by `allocClosureK` (HeapHelpers.hpp), a parameter still without its argument reads as boxed unless
/// `setClosureParamKind` has set its kind. `header.size` counts the value slots allocated plus K, unlike a `Custom`'s
/// or `Record`'s. Read kinds with `closureSlotKind` or `ClosureKinds`.
///
/// A collector traces only the slots below `n_values`; those above may never have been written.
typedef struct {
    Header header;
    u64 n_values   : 11;     ///< The number of arguments already applied.
    u64 max_values : 11;     ///< The stage arity.
    u64 result_kind: 2;      ///< The `ParamKind` the evaluator returns, which decides the
                             ///< function-pointer type it must be called through.
    u64 unboxed    : 40;     ///< The kinds of parameters 0 to 19.
    /// Not a heap object. Must not be null when the closure is called, and its `stage_arity` must equal `max_values`.
    const EvaluatorDesc* evaluator;
    Unboxable values[];      ///< `header.size` - K value slots, then K extension kind words.
} Closure;

#ifdef __cplusplus
static_assert(sizeof(EvaluatorDesc) == 24,
              "EvaluatorDesc header is 24 bytes; sat[] starts at +24 and the "
              "backend hard-codes that (EvaluatorDescSatOffset)");
static_assert(offsetof(EvaluatorDesc, generic) == 0, "generic at +0");
static_assert(offsetof(EvaluatorDesc, kinds) == 8, "kinds at +8");
static_assert(offsetof(EvaluatorDesc, stage_arity) == 18, "stage_arity at +18");
static_assert(offsetof(EvaluatorDesc, result_kind) == 17, "result_kind at +17");
static_assert(offsetof(EvaluatorDesc, sat) == 24, "sat at +24");
static_assert(sizeof(Closure) == 24, "Closure base is 24 bytes");
#endif

// ---- Wide-object slot-kind accessors ----
// For Custom and Record, K is `header.unboxed`; for a Closure it follows from `max_values`. A slot whose extension
// word index is K or more reads as boxed. Each kind accessor is split in two: the common case is forced inline, and
// the case that reads an extension word is a separate cold function.
//
// `i` is not compared with the number of fields. An object pointer must not be null. The pointers these return
// point into the object and are valid only until it may next move.

/// Returns the first extension kind word of `c`.
inline const u64* customExtWords(const Custom* c) { return reinterpret_cast<const u64*>(&c->values[c->header.size]); }
/// Returns the first extension kind word of `r`.
inline const u64* recordExtWords(const Record* r) { return reinterpret_cast<const u64*>(&r->values[r->header.size]); }
/// Returns the first extension kind word of `c`, for writing. `c->header.size` must already be set.
inline u64* customExtWordsMut(Custom* c) { return reinterpret_cast<u64*>(&c->values[c->header.size]); }
/// Returns the first extension kind word of `r`, for writing. `r->header.size` must already be set.
inline u64* recordExtWordsMut(Record* r) { return reinterpret_cast<u64*>(&r->values[r->header.size]); }
/// Returns the kind of field `i` of `c` from its extension words. `i` must be at least `CUSTOM_HDR_SLOTS`.
[[gnu::noinline, gnu::cold]] inline u32 customExtSlotKind(const Custom* c, u32 i) {
    const u32 r = i - CUSTOM_HDR_SLOTS;
    const u32 j = r / SLOTS_PER_EXT_WORD;
    if (j >= c->header.unboxed) return 0u;   // bounded by the stored K
    return kindInWord(customExtWords(c)[j], r % SLOTS_PER_EXT_WORD);
}
/// Returns the kind of field `i` of `c`.
[[gnu::always_inline]] inline u32 customSlotKind(const Custom* c, u32 i) {
    if (__builtin_expect(i < CUSTOM_HDR_SLOTS, 1)) return kindInWord(c->unboxed, i);
    return customExtSlotKind(c, i);
}
/// Returns the kind of field `i` of `r` from its extension words. `i` must be at least `RECORD_HDR_SLOTS`.
[[gnu::noinline, gnu::cold]] inline u32 recordExtSlotKind(const Record* r, u32 i) {
    const u32 q = i - RECORD_HDR_SLOTS;
    const u32 j = q / SLOTS_PER_EXT_WORD;
    if (j >= r->header.unboxed) return 0u;
    return kindInWord(recordExtWords(r)[j], q % SLOTS_PER_EXT_WORD);
}
/// Returns the kind of field `i` of `r`.
[[gnu::always_inline]] inline u32 recordSlotKind(const Record* r, u32 i) {
    if (__builtin_expect(i < RECORD_HDR_SLOTS, 1)) return kindInWord(r->unboxed, i);
    return recordExtSlotKind(r, i);
}
/// Splits `W` words, those of an object after its fixed part, into `n` slots and `k` extension kind words, where
/// `W = n + extWords(n, cap)`, and returns whether that is possible.
///
/// W grows strictly with n, so a split is unique when it exists. Some W have none, and for them `n` and `k` are not
/// written.
constexpr bool splitPhysicalSlots(u32 W, u32 cap, u32& n, u32& k) {
    if (W <= cap) { n = W; k = 0; return true; }
    const u32 w = W - cap;               // w = m + ceil(m/32), m = n - cap >= 1
    if (w < 2) return false;             // w == 1 is not in the image
    const u32 q = (w - 2) / 33;          // m = 32q + r, r in [1,32]  =>  w = 33q + r + 1
    const u32 r = w - 33 * q - 1;
    if (r > 32) return false;            // w == 33(q+1) + 1 is not in the image
    n = cap + 32 * q + r;
    k = q + 1;                           // k = ceil(m/32) = q + 1
    return true;
}
/// Returns the kind word for the first `cap` of the `n` kinds at `kinds`. `cap` must be at most 32. `kinds` may be
/// null only if `n` or `cap` is 0.
inline u64 packHeaderKinds(const u8* kinds, u32 n, u32 cap) {
    u64 w = 0;
    for (u32 i = 0; i < n && i < cap; ++i) w |= u64(kinds[i] & 3u) << (2 * i);
    return w;
}
/// Writes the kinds `kinds[cap, n)` into the `extWords(n, cap)` words at `ext`. The bits past the last kind are set
/// to 0, as readers of whole words expect. `kinds` and `ext` may be null only if `n` is at most `cap`.
inline void packExtKinds(const u8* kinds, u32 n, u32 cap, u64* ext) {
    const u32 k = extWords(n, cap);
    for (u32 j = 0; j < k; ++j) ext[j] = 0;
    for (u32 i = cap; i < n; ++i) {
        const u32 r = i - cap;
        ext[r / SLOTS_PER_EXT_WORD] |= u64(kinds[i] & 3u) << (2 * (r % SLOTS_PER_EXT_WORD));
    }
}
static_assert(extWords(CUSTOM_MAX_FIELDS, CUSTOM_HDR_SLOTS) == 63, "Custom K must fit Header.unboxed:6");
static_assert(extWords(RECORD_MAX_FIELDS, RECORD_HDR_SLOTS) == 63, "Record K must fit Header.unboxed:6");
// A record or custom of any width stays below the 32 KiB that the code generator allows a group of objects allocated
// together. The number is repeated here because this header cannot include the code generator.
static_assert(sizeof(Custom) + (CUSTOM_MAX_FIELDS + 63) * 8 < 32 * 1024, "wide Custom stays below born-old LOT");
static_assert(sizeof(Record) + (RECORD_MAX_FIELDS + 63) * 8 < 32 * 1024, "wide Record stays below born-old LOT");

// ---- Hash slot of a Custom or Record ---- A Custom or Record may end in one more word after its K extension kind
// words: the hash slot, which holds the object's value hash as a u32 in its low half and 0 in its high half. The low
// half is 0 until the hash is first computed; a computed hash is never 0. The code that allocates the object decides
// whether it has the word, and `kHashSlotFlag` in `refcount` says that it does. `getObjectSizeFromHeader` counts it,
// but `header.size` does not, so a walk over the object's fields does not reach it.
//
// Once Elm code can see the object, the slot must be filled with a relaxed atomic store. Threads may race to fill it,
// because every writer stores the same hash.

/// The bit of `Header.refcount` that says a `Custom` or `Record` ends in a hash slot, or that a flat String shorter
/// than `kStringHashSlotMinUnits` has one.
constexpr u32 kHashSlotFlag = 1u << 14;

/// Returns whether the object whose header is `h` is a `Custom` or `Record` that ends in a hash slot. For a String
/// the answer is false; `stringHashSlot` serves those. `h` must not be null.
inline bool hasHashSlot(const Header* h) {
    return (h->tag == Tag_Custom || h->tag == Tag_Record) && (h->refcount & kHashSlotFlag) != 0;
}

/// Returns the hash slot of `obj`, which must be a `Custom` or `Record` with one (`hasHashSlot`). The pointer is
/// valid until `obj` may next move.
inline u64* hashSlotPtr(void* obj) {
    Header* h = static_cast<Header*>(obj);
    Unboxable* values = h->tag == Tag_Custom ? static_cast<Custom*>(obj)->values : static_cast<Record*>(obj)->values;
    return reinterpret_cast<u64*>(&values[size_t(h->size) + h->unboxed]);
}

// ---- Closure slot-kind accessors ----
// `cl` must not be null.

/// Returns the first extension kind word of `cl`, which is the K-th word from the end of the object. The pointer is
/// valid until `cl` may next move.
inline const u64* closureExtWords(const Closure* cl) {
    return reinterpret_cast<const u64*>(
        &cl->values[cl->header.size - extWords(cl->max_values, CLOSURE_HDR_SLOTS)]);
}
/// Returns the kind of parameter `i` of `cl` from its extension words. `i` must be at least
/// `CLOSURE_HDR_SLOTS`.
[[gnu::noinline, gnu::cold]] inline u32 closureExtSlotKind(const Closure* cl, u32 i) {
    const u32 j = (i - CLOSURE_HDR_SLOTS) / SLOTS_PER_EXT_WORD;
    if (j >= extWords(cl->max_values, CLOSURE_HDR_SLOTS)) return 0u;
    return kindInWord(closureExtWords(cl)[j], (i - CLOSURE_HDR_SLOTS) % SLOTS_PER_EXT_WORD);
}
/// Returns the kind of parameter `i` of `cl`. A loop that may allocate, and so move `cl`, must use
/// `ClosureKinds` instead.
[[gnu::always_inline]] inline u32 closureSlotKind(const Closure* cl, u32 i) {
    if (__builtin_expect(i < CLOSURE_HDR_SLOTS, 1)) return kindInWord(cl->unboxed, i);
    return closureExtSlotKind(cl, i);
}
/// A copy of a closure's parameter kinds, for a loop during which the closure may move.
///
/// `snapshotClosureKinds` fills one, and `closureKindAt` reads it. It refers to nothing in the heap.
struct ClosureKinds {
    u64 hdr;        ///< The closure's `unboxed`.
    u32 max;        ///< The closure's `max_values`.
    u32 k;          ///< The number of words of `ext` in use.
    u64 ext[64];
};
static_assert(extWords(CLOSURE_MAX_ARITY, CLOSURE_HDR_SLOTS) <= 64, "ClosureKinds::ext holds every ext word");
/// Copies the parameter kinds of `cl` into `out`. The words of `out.ext` from `out.k` on are not written.
inline void snapshotClosureKinds(const Closure* cl, ClosureKinds& out) {
    out.hdr = cl->unboxed;
    out.max = cl->max_values;
    out.k = extWords(out.max, CLOSURE_HDR_SLOTS);
    const u64* ext = out.k ? closureExtWords(cl) : nullptr;
    for (u32 j = 0; j < out.k; ++j) out.ext[j] = ext[j];
}
/// Returns the kind of parameter `slot` recorded in `ks`, or 0 (boxed) for a slot past its extension words.
inline u32 closureKindAt(const ClosureKinds& ks, u32 slot) {
    if (slot < CLOSURE_HDR_SLOTS) return kindInWord(ks.hdr, slot);
    const u32 j = (slot - CLOSURE_HDR_SLOTS) / SLOTS_PER_EXT_WORD;
    return j < ks.k ? kindInWord(ks.ext[j], (slot - CLOSURE_HDR_SLOTS) % SLOTS_PER_EXT_WORD) : 0u;
}
/// Returns whether `cl` is well formed: `n_values <= max_values <= CLOSURE_MAX_ARITY`, `header.size` covers the
/// applied values and the K extension words, and no kind bits are set in the last extension word past the last
/// parameter.
inline bool closureWellFormed(const Closure* cl) {
    const u32 n = cl->n_values, max = cl->max_values;
    const u32 K = extWords(max, CLOSURE_HDR_SLOTS);
    if (n > max || max > CLOSURE_MAX_ARITY) return false;
    if (cl->header.size < n + K) return false;
    if (K == 0) return true;
    const u64* ext = closureExtWords(cl);
    const u32 lastSlots = (max - CLOSURE_HDR_SLOTS) - (K - 1) * SLOTS_PER_EXT_WORD;  // 1..32
    if (lastSlots < SLOTS_PER_EXT_WORD && (ext[K - 1] >> (2 * lastSlots)) != 0) return false;
    return true;
}

/// How an evaluator's parameter or result is passed at the C ABI: as an HPointer word, or as an Int, Float or Char
/// itself. The values equal the 2-bit slot kinds.
enum ParamKind : unsigned char {
    PK_Boxed  = 0,
    PK_Int    = 1,
    PK_Float  = 2,
    PK_Char   = 3,
};

/// The kinds of a function's parameters and result, or of the arguments of a call.
///
/// `kinds` holds `num_params` `ParamKind` values. The layout is fixed, as the assertions below check, because
/// compiled code emits these as static data.
struct EvalParamLayout {
    unsigned short num_params;
    unsigned char  result_kind;  ///< A `ParamKind`.
    unsigned char  _pad;
    unsigned char  kinds[];      ///< `num_params` entries.
};
#ifdef __cplusplus
static_assert(offsetof(EvalParamLayout, num_params) == 0, "num_params at +0");
static_assert(offsetof(EvalParamLayout, result_kind) == 2, "result_kind at +2");
static_assert(offsetof(EvalParamLayout, kinds) == 4, "kinds at +4");
/// An `EvalParamLayout` with `N` kinds, which C++ code can declare as a constant. `asLayout` gives it as an
/// `EvalParamLayout`.
template <unsigned N> struct EvalParamLayoutN {
    unsigned short num_params;
    unsigned char  result_kind;
    unsigned char  _pad;
    unsigned char  kinds[N];
};
/// Returns the layout with result kind `rk` and the `N` parameter kinds `k`.
template <unsigned N>
constexpr EvalParamLayoutN<N> makeEvalParamLayout(unsigned char rk, const unsigned char (&k)[N]) {
    EvalParamLayoutN<N> l{};
    l.num_params = static_cast<unsigned short>(N);
    l.result_kind = rk;
    for (unsigned i = 0; i < N; ++i) l.kinds[i] = k[i];
    return l;
}
/// Returns `p` viewed as an `EvalParamLayout`, valid as long as `*p`.
template <unsigned N>
inline const EvalParamLayout* asLayout(const EvalParamLayoutN<N>* p) {
    static_assert(offsetof(EvalParamLayoutN<N>, kinds) == offsetof(EvalParamLayout, kinds),
                  "EvalParamLayoutN is layout-compatible with EvalParamLayout");
    return reinterpret_cast<const EvalParamLayout*>(p);
}
#endif

/// An Elm process, as the scheduler runs it.
///
/// `id` identifies the process. The scheduler replaces the object rather than change it, so several objects may have
/// one `id`. `header.size` does not affect its footprint.
typedef struct {
    Header header;
    u64 id;
    HPointer root;  ///< The Task being run.
    HPointer stack;  ///< The innermost stack frame, or Nil when there is none.
    HPointer mailbox;  ///< The list of messages not yet received, newest first.
} Process;
static_assert(sizeof(Process) == 40, "Process layout: header, id word, 3 HPointers");

/// An Elm Task: a description of work, which the scheduler interprets.
///
/// `ctor` is a `TaskCtor` (HeapHelpers.hpp) and decides which other fields are in use. `header.unboxed` bits 1:0 hold
/// the kind of `value`; `callback`, `kill` and `task` are always boxed.
typedef struct {
    Header header;
    u64 ctor : CTOR_BITS;
    u64 id : ID_BITS;  ///< Unused; 0. It does not identify the Task.
    u64 padding : 32;
    Unboxable value;
    HPointer callback;
    HPointer kill;  ///< In a `Task_Binding` being run, the function to call if its process is killed, or Nil.
    HPointer task;  ///< The inner Task of a `Task_AndThen` or `Task_OnError`.
} Task;

/// The word a collector writes over the header of an object it has moved, giving the new address.
///
/// `forward_ptr` is the new address divided by 8; `decodeForwardPtr` recovers it. A `forward_ptr` of 0 marks an
/// object that a parallel collector has claimed and is still copying. The copies a tenure job makes are recorded in a
/// table instead.
///
/// Compiled code does not follow one of these, so none may be left where compiled code can reach it when a collection
/// ends.
typedef struct {
    struct {
        u64 tag : TAG_BITS;           ///< `Tag_Forward`.
        u64 color : 2;                ///< A u64 like the other fields, so that they pack into one word.
        u64 forward_ptr : POINTER_BITS;  ///< The new address divided by 8, or 0.
        u64 unused : 17;
    } header;
} Forward;

// ============================================================================
// Binary Data Types
// ============================================================================

/// Bytes held in the object. `header.size` is the length in bytes. It holds no HPointers.
///
/// No Bytes value of length 0 is allocated; the empty Bytes is the Empty constant.
struct ALIGN(8) elm_bytebuffer {
    Header header;
    u8 bytes[];
};
typedef struct elm_bytebuffer ByteBuffer;

/// An all-ASCII String that is a run of the bytes of another object, shared rather than copied.
///
/// Every byte must be below 0x80, and so is one UTF-16 unit, which makes `header.size`, the length in UTF-16 units,
/// also the length in bytes. Nothing here checks it; the code that makes a view must. `base` is a `ByteBuffer`, a
/// `LargeByteHeader` (the header object, not its body) or an `ElmStringUtf8Leaf`, and is the only field a collector
/// traces.
struct ALIGN(8) elm_string_utf8_view {
    Header header;
    HPointer base;
    u32 offset;    ///< The index of the first byte in the payload of `base`.
    u32 hashSlot;
};
typedef struct elm_string_utf8_view ElmStringUtf8View;
static_assert(sizeof(ElmStringUtf8View) == 24, "ElmStringUtf8View must be 24 bytes");

/// An all-ASCII String held in the object, one byte per character, with no terminating nul.
///
/// `header.size` is the length, in bytes and in UTF-16 units alike. It holds no HPointers. When the String has a hash
/// slot (`flatStringHasSlot`), the slot is the object's last 4 bytes, and `flatStringByteSize` counts it.
struct ALIGN(8) elm_string_utf8_leaf {
    Header header;
    u8 bytes[];
};
typedef struct elm_string_utf8_leaf ElmStringUtf8Leaf;

// ============================================================================
// Hash slots of Strings
// ============================================================================
//
// A String's hash slot is a u32 that caches the CRC32C state of its UTF-16 units, from which, with the length, the
// String's value hash is computed. It is not the hash itself, unlike the slot of a Custom or Record: the state can be
// combined, so that a String built from parts can be given its state from theirs. 0 means that no state is cached.
//
// Slices, ropes, UTF-8 views and large Strings have a slot, in the field `hashSlot`. A flat String, an `ElmString` or
// `ElmStringUtf8Leaf`, has one when it is at least `kStringHashSlotMinUnits` long or its header has `kHashSlotFlag`,
// which marks a short String expected to be hashed often. It is then the last 4 bytes of the object, where padding
// may already leave room for it.
//
// The slot must be 0 or hold the state before the String can be read. After that it must be filled with a relaxed
// atomic store. Threads may race to fill it, because the state depends only on the units, so every writer stores the
// same number.

/// The length in units from which every flat String has a hash slot. A shorter one has a slot only if the code that
/// makes it asks for it with `kHashSlotFlag`, because the slot can add 8 bytes to the object.
constexpr u32 kStringHashSlotMinUnits = 32;
/// The greatest height a rope's `header.unboxed` records; every greater height is recorded as this. It is the most
/// that the 6-bit field holds.
constexpr u32 kRopeHeightMax = 63;

/// Returns the size in bytes, rounded up to a multiple of 8, of a flat String of `n` units of `unit` bytes each (2
/// for an `ElmString`, 1 for an `ElmStringUtf8Leaf`): header, payload, and hash slot if it has one. `flagged` says
/// whether its header has `kHashSlotFlag`.
constexpr size_t flatStringByteSize(size_t n, size_t unit, bool flagged = false) {
    const size_t slot = n >= kStringHashSlotMinUnits || flagged ? 4 : 0;
    return (sizeof(Header) + n * unit + slot + 7) & ~static_cast<size_t>(7);
}

/// Returns whether the flat String whose header is `h`, an `ElmString` or `ElmStringUtf8Leaf`, has a hash slot.
inline bool flatStringHasSlot(const Header* h) {
    return h->size >= kStringHashSlotMinUnits || (h->refcount & kHashSlotFlag) != 0;
}
static_assert(flatStringByteSize(31, 2) == 72 && flatStringByteSize(32, 2) == 80 &&
              flatStringByteSize(34, 2) == 80 && flatStringByteSize(35, 2) == 88 &&
              flatStringByteSize(31, 1) == 40 && flatStringByteSize(32, 1) == 48 &&
              flatStringByteSize(36, 1) == 48 && flatStringByteSize(37, 1) == 56 &&
              flatStringByteSize(3, 1, true) == 16 && flatStringByteSize(4, 1, true) == 16 &&
              flatStringByteSize(5, 1, true) == 24 && flatStringByteSize(1, 2, true) == 16 &&
              flatStringByteSize(3, 2, true) == 24);

/// Returns the hash slot of the String object `s`, or null when it has none: when it is a short flat String without
/// `kHashSlotFlag`, or not a String. `s` must not be null. The pointer is valid until `s` may next move.
inline u32* stringHashSlot(void* s) {
    Header* h = static_cast<Header*>(s);
    char* p = static_cast<char*>(s);
    switch (h->tag) {
        case Tag_String:
            return flatStringHasSlot(h)
                ? reinterpret_cast<u32*>(p + flatStringByteSize(h->size, sizeof(u16), true) - 4) : nullptr;
        case Tag_StringUtf8Leaf:
            return flatStringHasSlot(h)
                ? reinterpret_cast<u32*>(p + flatStringByteSize(h->size, sizeof(u8), true) - 4) : nullptr;
        case Tag_StringSlice: return &static_cast<ElmStringSlice*>(s)->hashSlot;
        case Tag_StringRope: return &static_cast<ElmStringRope*>(s)->hashSlot;
        case Tag_StringUtf8View: return &static_cast<ElmStringUtf8View*>(s)->hashSlot;
        case Tag_LargeStringHeader: return &static_cast<LargeStringHeader*>(s)->hashSlot;
        default: return nullptr;
    }
}

/// Sets the hash slot of the new String `s`, if it has one, to 0. `s` must not be null.
///
/// Code that allocates a String must do this, or clear or fill the slot in another way, before the String can be
/// read. The header must already hold the String's tag, its length and, where it applies, `kHashSlotFlag`, since the
/// slot's place follows from them. The write is not atomic. The units may be written before or after.
inline void initStringHashSlot(void* s) {
    if (u32* slot = stringHashSlot(s)) *slot = 0;
}

/// Returns the CRC32C state cached in the hash slot of the String `s`, or 0 when none is cached or `s` has no slot.
/// `s` must not be null.
inline u32 loadStringHashSlot(void* s) {
    u32* slot = stringHashSlot(s);
    return slot ? __atomic_load_n(slot, __ATOMIC_RELAXED) : 0;
}

/// An array of Elm values, all of one kind.
///
/// `header.size` is the capacity in elements, which decides the object's size, and `length` is the number in use; the
/// slots past `length` may be uninitialized. `header.unboxed` bits 1:0 are the kind of every element, and a collector
/// traces `elements[0, length)` only when that kind is boxed.
typedef struct {
    Header header;
    u32 length;        ///< The number of elements in use.
    u32 padding;
    Unboxable elements[];
} ElmArray;

/// Most of the heap object layouts in one type, for code that needs a type spanning them. `ConsChunk`, `ListBacking`
/// and `ElmHashed` are not among them. Its size is not the size of any particular object.
typedef union HeapValue {
    ElmInt intval;
    ElmFloat floatval;
    ElmChar charval;
    ElmString string;
    ElmStringSlice stringSlice;
    ElmStringRope stringRope;
    Tuple2 tuple2;
    Tuple3 tuple3;
    Cons cons;
    Custom custom;
    Record record;
    DynRecord dynrecord;
    FieldGroup fieldgroup;
    Closure closure;
    Process process;
    Task task;
    Forward fwd;
    ByteBuffer bytebuffer;
    ElmTensor tensor;
    ElmArray array;
    LargeStringHeader largeStringHeader;
    LargeByteHeader   largeByteHeader;
    ElmByteBufferSlice byteBufferSlice;
    ElmStringUtf8View  stringUtf8View;
    ElmStringUtf8Leaf  stringUtf8Leaf;
} HeapValue;

} // namespace Elm

#endif // ECO_HEAP_H
