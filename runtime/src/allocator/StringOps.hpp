// A String on the heap can take any of six forms, and this component implements Elm's `String` operations once over
// all of them, so that code which uses a String need not know which form it has.
//
// The forms are types of `Heap.hpp`:
//
// - A *UTF-16 leaf* (`ElmString`, `Tag_String`) holds its UTF-16 code units.
// - A *large String* (`LargeStringHeader`) refers to units held in a separate body that does not move.
// - A *slice* (`ElmStringSlice`) is a run of the units of a UTF-16 leaf or large String, shared rather than copied.
// - A *rope* (`ElmStringRope`) is the concatenation of two Strings of any form.
// - A *UTF-8 leaf* (`ElmStringUtf8Leaf`) holds bytes that are all below 0x80.
// - A *UTF-8 view* (`ElmStringUtf8View`) shares such bytes with a ByteBuffer, large Bytes or a UTF-8 leaf.
//
// The first two are the flat UTF-16 forms, and the last two are the UTF-8 forms. The bytes of a UTF-8 form are ASCII,
// so each byte is one UTF-16 unit. In every form, therefore, `header.size` is the length in UTF-16 units, and a
// position in a String is an index in UTF-16 units. The empty String is the Empty constant, not an object of length
// 0.
//
// The forms let common operations avoid copying. `append` joins long Strings into a rope, `slice` shares a long run
// as a slice or UTF-8 view, and ASCII text takes one byte per character in a UTF-8 form. Most of this file follows
// from that. An operation finds out the forms of its operands, works on bytes if it can, and otherwise *widens*,
// which means reading the bytes of a UTF-8 form as UTF-16 units. Several operations that build an all-ASCII result
// through UTF-16 store it in a UTF-8 form again, so that one UTF-16 operand does not make every later operation on
// the result widen too. While the `utf8_strings_enabled` setting of `HeapConfig` is off, the operations make no new
// UTF-8 form except a view that shares one that exists. `makeUtf8View` and `allocAsciiOut` do not look at the
// setting.
//
// A Char is one code point. An operation that turns a String into Chars combines two units only if they are a valid
// surrogate pair. A lone surrogate becomes a Char of its own unit value. An operation that turns Chars into a String
// writes each code point as one or two units.
//
// `HeapHelpers.hpp` states the rules for using the heap from C++, and defines a *GC point* (a call that may run a
// collection) and a *stale* word or address (one that a collection may have invalidated). Here they mean this:
//
// - A function is a GC point if its comment says so. The others allocate nothing on the Elm heap, unless a function
//   that the caller supplies does.
// - A String passed as a `void*` is the address of its object, which must be good when the call is made. An embedded
//   constant has no address. Null stands for the empty String in most functions, and the comment of a function that
//   does not accept null says so.
// - A GC point keeps the Elm values it is given alive for as long as it needs them, so the caller need not root them
//   for its sake. That does not cover an address of units or bytes, for which the function's comment says what is
//   needed. A GC point does not correct the caller's variables. After one, the object addresses that the caller
//   passed are stale, and so is every `HPointer` that the caller has not rooted. The `HPointer` that it returns is
//   not rooted.
// - An address inside a leaf or a ByteBuffer is stale after the next GC point. An address inside the body of a large
//   String or large Bytes stays good for as long as that value is reachable from a root.
//
// The header records a length in 32 bits, so a String can have at most 2^32 - 1 units. Most functions that make a
// longer one from shorter ones do not check this. The result silently has its length modulo 2^32, and copying the
// units of such a rope can write past a buffer of that length.
//
// Everything that touches the heap uses the calling thread's heap, so it is for the thread that runs Elm code.

#ifndef ECO_STRING_OPS_H
#define ECO_STRING_OPS_H

#include "Allocator.hpp"
#include "CaseMap.hpp"
#include "Crc32c.hpp"
#include "ValueHash.hpp"
#include "HeapHelpers.hpp"
#include "Utf8.hpp"
#include <algorithm>
#include <cctype>
#include <cstring>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <sstream>
#include <string>
#include <type_traits>
#include <iomanip>
#include <utility>
#include <vector>
#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#elif defined(__ARM_NEON) || defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace Elm {
namespace StringOps {

// ============================================================================
// Form predicates and accessors
// ============================================================================
//
// Each of these reads the header of its argument, which must be a String object and not null.

/// Returns whether `obj` is a flat UTF-16 form: a UTF-16 leaf or a large String. A UTF-8 leaf is
/// not one.
inline bool isLeaf(void* obj) {
    Tag t = alloc::getTag(obj);
    return t == Tag_String || t == Tag_LargeStringHeader;
}

/// Returns whether `obj` is a slice.
inline bool isSlice(void* obj) { return alloc::getTag(obj) == Tag_StringSlice; }

/// Returns whether `obj` is a rope.
inline bool isRope(void* obj) { return alloc::getTag(obj) == Tag_StringRope; }

/// Returns whether `obj` is a UTF-8 view.
inline bool isUtf8View(void* obj) { return alloc::getTag(obj) == Tag_StringUtf8View; }
/// Returns whether `obj` is a UTF-8 leaf.
inline bool isUtf8Leaf(void* obj) { return alloc::getTag(obj) == Tag_StringUtf8Leaf; }
/// Returns whether `obj` is either UTF-8 form, a leaf or a view.
inline bool isUtf8(void* obj) {
    Tag t = alloc::getTag(obj);
    return t == Tag_StringUtf8View || t == Tag_StringUtf8Leaf;
}

/// Returns the ASCII bytes of the UTF-8 form `o` and their count, which is also its length.
///
/// `o` must be a UTF-8 form. Anything other than a UTF-8 leaf is read as a view. For a leaf, or a view of a leaf or
/// of a ByteBuffer, the pointer is stale after the next GC point. For a view of large Bytes it stays good while those
/// Bytes are reachable.
inline std::pair<const u8*, u32> utf8Bytes(void* o) {
    Header* hdr = static_cast<Header*>(o);
    if (hdr->tag == Tag_StringUtf8Leaf) {
        ElmStringUtf8Leaf* l = static_cast<ElmStringUtf8Leaf*>(o);
        return {l->bytes, l->header.size};
    }
    // Tag_StringUtf8View
    ElmStringUtf8View* v = static_cast<ElmStringUtf8View*>(o);
    void* base = Allocator::resolveFast(v->base);
    if (!base) return {nullptr, 0};
    Header* bh = static_cast<Header*>(base);
    const u8* p;
    if (bh->tag == Tag_StringUtf8Leaf) {
        p = static_cast<ElmStringUtf8Leaf*>(base)->bytes;
    } else if (bh->tag == Tag_LargeByteHeader) {
        p = largeBytesData(static_cast<LargeByteHeader*>(base));
    } else {
        // Tag_ByteBuffer
        p = static_cast<ByteBuffer*>(base)->bytes;
    }
    return {p + v->offset, v->header.size};
}

/// Returns the length of `obj` in UTF-16 units, which every form keeps in `header.size`.
inline u32 rawLen(void* obj) { return static_cast<Header*>(obj)->size; }

/// Returns the height of `obj` as a tree of ropes: the stored height of a rope, which stops at `kRopeHeightMax`
/// however high the rope is, and 0 for every other form.
inline u32 heightOf(void* obj) {
    Tag t = alloc::getTag(obj);
    if (t == Tag_StringRope) return static_cast<ElmStringRope*>(obj)->header.unboxed;
    return 0;
}

/// Returns the number of Strings that are not ropes in the tree of `obj`: the stored leaf count of a rope, and 1 for
/// every other form. A String that the rope holds in two places counts twice.
inline u32 leafCountOf(void* obj) {
    Tag t = alloc::getTag(obj);
    if (t == Tag_StringRope) return static_cast<ElmStringRope*>(obj)->leafCount;
    return 1;
}

// The names `string_flatten_limit`, `string_append_rope_min`, `string_tiny_slice_limit` and `utf8_strings_enabled` in
// the comments below are settings of `HeapConfig`, which are read through `Allocator::getConfig`. The *large-object
// threshold* is the size in bytes that `Allocator::getLargeObjectThreshold` returns.

// ============================================================================
// Constructors of the forms, and flattening
// ============================================================================

/// Returns a new UTF-16 String that holds a copy of the `len` units at `data`, or the Empty constant if `len` is 0.
/// `alloc::allocString` decides between a leaf and a large String.
///
/// A GC point unless `len` is 0. The units are read after the allocation, so `data` must not point into the collected
/// heap, unless it points into a large body that a root keeps alive.
HPointer makeLeafFromBuffer(const u16* data, u32 len);

/// Returns a new slice of the `len` units of `base` from unit `offset`, or the Empty constant if `len` is 0.
///
/// `base` must be a UTF-16 leaf or a large String, and the run must lie inside it. Nothing here checks either. For a
/// large String, `base` is the header object, never the body: a body lives only as long as its header, so a slice
/// that referred to the body would not keep it. A GC point unless `len` is 0.
HPointer makeSlice(HPointer base, u32 offset, u32 len);

/// Returns a new rope that is `left` followed by `right`. If one of them is empty, returns the other, and if both
/// are, the Empty constant. Any embedded constant counts as empty.
///
/// The rope's height is one more than that of its higher child, up to `kRopeHeightMax`, and its leaf count is the sum
/// of those of its children. The rope is given its hash state if that is cheap to know, as `BuildHashConfig`
/// describes, which may fill the hash slots of the children.
///
/// The two lengths must add up to less than 2^32. Nothing checks this, and a longer rope gets the length modulo 2^32.
/// A GC point unless one of them is empty.
HPointer makeRope(HPointer left, HPointer right);

/// The greatest length, in UTF-16 units, of a leaf that `appendRope` makes by merging a short operand into the leaf
/// at the near end of a rope. `split` also uses it, as the length above which a piece that spans leaves is made a
/// rope.
constexpr u32 kRopeLeafMergeMax = 1024;

/// Returns `a` followed by `b`, as a rope. `append` uses it for a result that it does not copy.
///
/// If `a` is a rope whose right child is not itself a rope, and that child and `b` together have at most
/// `kRopeLeafMergeMax` units, the child and `b` are joined by `append`, which normally copies them into one leaf, and
/// the result is a rope of `a`'s left child and that leaf. The same is done for `a` and the left child of a rope `b`.
/// In any other case the result is a new rope of `a` and `b`. So a String that grows by many short appends does not
/// get a leaf for each one.
///
/// Both must be Strings that are not empty. The limit on the length is that of `makeRope`. A GC point.
HPointer appendRope(HPointer a, HPointer b);

/// Returns a new UTF-8 view of the `len` bytes of `base` from byte `byteOffset`, or the Empty constant if `len` is 0.
///
/// `base` must be a ByteBuffer, large Bytes or a UTF-8 leaf, or else a Bytes slice or UTF-8 view of one of them. A
/// slice or view is replaced by its own base, with the offsets added, so the base of a view is never itself a slice
/// or view. The bytes must be ASCII and lie inside `base`. Nothing here checks either, or whether UTF-8 Strings are
/// enabled. A GC point unless `len` is 0.
HPointer makeUtf8View(HPointer base, u32 byteOffset, u32 len);

/// Returns a String that holds a copy of the `len` bytes at `bytes`, or the Empty constant if `len` is 0.
///
/// The bytes must all be below 0x80, which only `ECO_HEAP_VALIDATE` builds check. The result is a new UTF-8 leaf,
/// with three exceptions. It is a UTF-16 String if UTF-8 Strings are disabled. It is a large UTF-16 String if the
/// leaf would reach the large-object threshold, because there is no large UTF-8 leaf. And for one byte it is the
/// shared String of that character in `eco_g_ascii_unit_strings`, if there is one.
///
/// If `slot` is true, a new leaf shorter than `kStringHashSlotMinUnits` gets a hash slot, which it would otherwise
/// not have. That is for a String that is likely to be hashed again and again, such as an identifier.
///
/// `bytes` may point into the collected heap, and nothing need root what it points into, because such bytes are
/// copied before the allocation. Bytes elsewhere may be read after it, so they must stay readable until this returns.
/// A GC point unless `len` is 0.
HPointer makeUtf8LeafFromBytes(const u8* bytes, u32 len, bool slot = false);

/// A new String whose bytes are still to be written, for an operation that knows that its result is ASCII and how
/// long it is.
///
/// `allocAsciiOut(len)` makes one. The caller writes `len` bytes at `dst`, all below 0x80, and passes it to
/// `finishAsciiOut` to get the String. The caller must run no GC point between the two: `dst` may be inside a leaf,
/// which a collection can move, and `hp` is not rooted. Resolving the leaf again after a collection would not be
/// enough, since a leaf must be written completely before the first collection after its allocation
/// (`alloc::BlankString`).
struct AsciiOut {
    HPointer hp;    ///< The leaf if `isLeaf`, and otherwise the Bytes value that the view will refer to.
    u8* dst;        ///< Where the bytes go: into the object `hp` refers to, or its body.
    u32 len;
    bool isLeaf;
};
/// Allocates room for a String of `len` ASCII bytes: a UTF-8 leaf if that is below the large-object threshold, and
/// otherwise a Bytes value, which `finishAsciiOut` makes a view of. The Bytes are large, except for a few lengths
/// just at the threshold.
///
/// `len` must be more than 0, which is asserted. More than `UINT32_MAX` aborts. The caller must first check that
/// UTF-8 Strings are enabled, because nothing here does. A GC point.
AsciiOut allocAsciiOut(size_t len);
/// Returns the String whose bytes have been written to `out`: the leaf itself, or a new UTF-8 view of the whole of
/// the Bytes value. Only `ECO_HEAP_VALIDATE` builds check that the bytes are below 0x80. A GC point if `out.isLeaf`
/// is false. Nothing may be written through `out.dst` afterwards.
HPointer finishAsciiOut(const AsciiOut& out);

/// Returns `s` as a flat UTF-16 String with the same units.
///
/// A UTF-16 leaf, a large String or an embedded constant is returned as it is. Any other form is copied into a new
/// UTF-16 String, which `alloc::allocString` makes a leaf or a large String. If `BuildHashConfig::propagate` is on, a
/// hash state in the slot of `s` is copied to the slot of the copy, if the copy has one. A GC point if it copies.
HPointer flattenToLeaf(HPointer s);

/// Returns `s` in a form that can be indexed directly, unless it is too long to copy.
///
/// A UTF-16 leaf, a large String or an embedded constant is returned as it is. A UTF-8 form is copied into a UTF-16
/// String, whatever its length, as `flattenToLeaf` does. A slice or rope is copied if its length is at most
/// `string_flatten_limit`. A longer one is returned as it is, so the caller must still handle a slice or a rope. A GC
/// point if it copies.
HPointer ensureFlat(HPointer s);

// ============================================================================
// Length and Character Access
// ============================================================================

/// Returns the length of `str` in UTF-16 units, as Elm's `String.length` counts it; 0 for null.
inline i64 length(void* str) {
    if (!str) return 0;
    return static_cast<i64>(rawLen(str));
}

/// Returns whether the String `ptr` is the Empty constant, which is how the empty String is held. A String object of
/// length 0 would not be found.
inline bool isEmpty(HPointer ptr) {
    return alloc::isConstant(ptr) && Elm::alloc::isEmptyString(ptr);
}

/// Returns a copy of the UTF-16 units of `str`, empty for null. The copy is in C++ memory, so it stays good across
/// collections. Defined under "Utilities" below.
inline std::u16string toStdU16String(void* str);

// ============================================================================
// Segment visitors
// ============================================================================
//
// A segment is a run of a String's contents that lies contiguously in memory: all of a String that is not a rope, or
// one such piece of a rope. Visiting the segments in order reads a String of any form without copying it.

/// Returns how many entries to reserve in an explicit stack for walking the rope `str`: one more than its leaf count,
/// which is more than the walk can need at once, but at most 4096. That caps what is reserved for a rope of very many
/// leaves, so the stack must be able to grow. `str` must be a rope and not null.
inline size_t ropeWalkReserve(void* str) {
    return std::min<size_t>(static_cast<ElmStringRope*>(str)->leafCount + 1u, 4096);
}

/// Calls `u16cb(p, n)` for each UTF-16 segment of `str` and `u8cb(p, n)` for each UTF-8 segment, in order. Empty
/// segments are skipped, and for null neither is called.
///
/// The pointers are into the Strings themselves. Each is stale after the next GC point, or, in a large body, stays
/// good while the String or Bytes is reachable, so a callback may keep them for that long. A callback must not run a
/// GC point, because the rest of the walk reads `str` through raw addresses. A rope of any depth is walked without
/// recursion, with a stack in C++ memory.
template <class F16, class F8>
inline void forEachSegmentEx(void* str, F16&& u16cb, F8&& u8cb) {
    if (!str) return;
    Header* hdr = static_cast<Header*>(str);

    if (hdr->tag == Tag_String) {
        ElmString* s = static_cast<ElmString*>(str);
        if (s->header.size > 0) u16cb(static_cast<const u16*>(s->chars), s->header.size);
        return;
    }
    if (hdr->tag == Tag_LargeStringHeader) {
        LargeStringHeader* h = static_cast<LargeStringHeader*>(str);
        if (h->header.size > 0)
            u16cb(static_cast<const u16*>(largeStringChars(h)), h->header.size);
        return;
    }
    if (hdr->tag == Tag_StringSlice) {
        ElmStringSlice* slc = static_cast<ElmStringSlice*>(str);
        if (slc->header.size == 0) return;
        void* base = Allocator::resolveFast(slc->base);
        if (!base) return;
        u16cb(static_cast<const u16*>(flatStringChars(base) + slc->offset), slc->header.size);
        return;
    }
    if (hdr->tag == Tag_StringUtf8View || hdr->tag == Tag_StringUtf8Leaf) {
        auto pr = utf8Bytes(str);
        if (pr.second > 0) u8cb(pr.first, pr.second);
        return;
    }
    if (hdr->tag != Tag_StringRope) return;

    // In-order walk: the right child is pushed first so that the left is visited first.
    std::vector<void*> stack;
    stack.reserve(ropeWalkReserve(str));
    stack.push_back(str);
    while (!stack.empty()) {
        void* top = stack.back();
        stack.pop_back();
        Header* h = static_cast<Header*>(top);
        if (h->tag == Tag_String) {
            ElmString* s = static_cast<ElmString*>(top);
            if (s->header.size > 0)
                u16cb(static_cast<const u16*>(s->chars), s->header.size);
        } else if (h->tag == Tag_LargeStringHeader) {
            LargeStringHeader* lh = static_cast<LargeStringHeader*>(top);
            if (lh->header.size > 0)
                u16cb(static_cast<const u16*>(largeStringChars(lh)), lh->header.size);
        } else if (h->tag == Tag_StringSlice) {
            ElmStringSlice* slc = static_cast<ElmStringSlice*>(top);
            if (slc->header.size > 0) {
                void* base = Allocator::resolveFast(slc->base);
                if (base) {
                    {
                        u16cb(static_cast<const u16*>(flatStringChars(base) + slc->offset),
                              slc->header.size);
                    }
                }
            }
        } else if (h->tag == Tag_StringUtf8View || h->tag == Tag_StringUtf8Leaf) {
            auto pr = utf8Bytes(top);
            if (pr.second > 0) u8cb(pr.first, pr.second);
        } else if (h->tag == Tag_StringRope) {
            ElmStringRope* r = static_cast<ElmStringRope*>(top);
            void* rightObj = Allocator::resolveFast(r->right);
            void* leftObj  = Allocator::resolveFast(r->left);
            if (rightObj) stack.push_back(rightObj);
            if (leftObj)  stack.push_back(leftObj);
        }
    }
}

/// Calls `cb(p, n)` for the UTF-16 units of `str`, in order, as `forEachSegmentEx` does, but with each UTF-8 segment
/// widened to UTF-16 in pieces of at most 512 units.
///
/// For a widened piece, `p` is into a buffer that is reused, and is good only during that call of `cb`. A caller that
/// keeps the pointers must use `forEachSegmentEx`. `cb` must not run a GC point.
template <class F>
inline void forEachSegment(void* str, F&& cb) {
    forEachSegmentEx(
        str,
        [&](const u16* p, u32 n) { cb(p, n); },
        [&](const u8* p, u32 n) {
            GC_STATS_UTF8_WIDEN_SITE(UTF8_WIDEN_SEGMENT_CHUNK, n);
            u16 tmp[512];
            u32 i = 0;
            while (i < n) {
                u32 chunk = std::min<u32>(n - i, 512);
                for (u32 j = 0; j < chunk; ++j) tmp[j] = static_cast<u16>(p[i + j]);
                cb(static_cast<const u16*>(tmp), chunk);
                i += chunk;
            }
        });
}

/// Writes the UTF-16 units of `str` to `dst`, which must have room for `rawLen(str)` of them. Writes nothing for
/// null.
inline void copyInto(void* str, u16* dst) {
    forEachSegment(str, [&](const u16* p, u32 n) {
        std::memcpy(dst, p, n * sizeof(u16));
        dst += n;
    });
}

/// Returns the UTF-16 unit at `index` in `str`, or 0 if `str` is null, or `index` is negative or not less than the
/// length.
///
/// `index` must be below 2^32. A larger one is tested by its low 32 bits only, and may then read outside the String.
/// In a rope, each call goes down from the root to the leaf that holds the unit, so its cost grows with the rope's
/// depth.
inline u16 charAt(void* str, i64 index) {
    if (!str) return 0;

    while (true) {
        Header* hdr = static_cast<Header*>(str);
        if (index < 0 || static_cast<u32>(index) >= hdr->size) {
            return 0;
        }
        if (hdr->tag == Tag_String) {
            ElmString* s = static_cast<ElmString*>(str);
            return s->chars[index];
        }
        if (hdr->tag == Tag_LargeStringHeader) {
            LargeStringHeader* h = static_cast<LargeStringHeader*>(str);
            return largeStringChars(h)[index];
        }
        if (hdr->tag == Tag_StringSlice) {
            ElmStringSlice* slc = static_cast<ElmStringSlice*>(str);
            void* base = Allocator::resolveFast(slc->base);
            return flatStringChars(base)[slc->offset + index];
        }
        if (hdr->tag == Tag_StringUtf8View || hdr->tag == Tag_StringUtf8Leaf) {
            auto pr = utf8Bytes(str);
            if (!pr.first) return 0;
            return static_cast<u16>(pr.first[index]);
        }
        ElmStringRope* r = static_cast<ElmStringRope*>(str);
        void* leftObj = Allocator::resolveFast(r->left);
        u32 leftLen = static_cast<Header*>(leftObj)->size;
        if (static_cast<u64>(index) < leftLen) {
            str = leftObj;
        } else {
            index -= leftLen;
            str = Allocator::resolveFast(r->right);
        }
    }
}

// ============================================================================
// Between UTF-16 units and Chars
// ============================================================================
//
// Decoding combines two units only if they are a valid pair, a high surrogate and then a low one. A lone surrogate
// decodes to its own unit value and encodes back to that one unit, so decoding a String and encoding the Chars again
// gives the same units.

/// Returns whether the UTF-16 unit `u` is a high (leading) surrogate.
inline bool isHighSurrogate(u32 u) { return u >= 0xD800u && u <= 0xDBFFu; }
/// Returns whether the UTF-16 unit `u` is a low (trailing) surrogate.
inline bool isLowSurrogate(u32 u) { return u >= 0xDC00u && u <= 0xDFFFu; }

/// Returns the code point that the surrogate pair `hi`, `lo` encodes. `hi` must be a high surrogate and `lo` a low
/// one, which nothing checks.
inline u32 combineSurrogates(u32 hi, u32 lo) {
    return 0x10000u + ((hi - 0xD800u) << 10) + (lo - 0xDC00u);
}

/// Returns the code point that starts at `p[i]`, among the `len` units at `p`, and moves `i` past it: by 2 for a
/// valid surrogate pair, and otherwise by 1. `i` must be less than `len`.
inline u32 nextCodePoint(const u16* p, size_t len, size_t& i) {
    u32 u = p[i++];
    if (isHighSurrogate(u) && i < len && isLowSurrogate(p[i])) {
        return combineSurrogates(u, p[i++]);
    }
    return u;
}

/// Returns the code point that ends just before `p[i]`, and moves `i` back to its first unit. `i` must be more than
/// 0.
///
/// Stepping back from the end of a String to its start gives the code points that `nextCodePoint` gives from the
/// start, in reverse.
inline u32 prevCodePoint(const u16* p, size_t& i) {
    u32 u = p[--i];
    if (isLowSurrogate(u) && i > 0 && isHighSurrogate(p[i - 1])) {
        return combineSurrogates(p[--i], u);
    }
    return u;
}

/// Returns how many UTF-16 units `encodeCodePoint` writes for the Char `cp`: 1 or 2.
inline u32 codePointUnits(u32 cp) { return CaseMap::units(cp); }

/// Writes the Char `cp` to `out` as UTF-16 units and returns how many it wrote, 1 or 2, as `CaseMap::writeUnits`
/// does. A value above 0x10FFFF is written as U+FFFD. `out` must have room for 2 units.
inline u32 encodeCodePoint(u32 cp, u16* out) { return CaseMap::writeUnits(cp, out); }

/// Appends the UTF-16 units of the Char `cp` to `out`.
inline void appendCodePoint(std::vector<u16>& out, u32 cp) {
    u16 buf[2];
    u32 n = encodeCodePoint(cp, buf);
    out.insert(out.end(), buf, buf + n);
}

/// Returns the code point that starts at unit `i` of `str`, whose length is `len`, and moves `i` past it, as
/// `nextCodePoint` does. `str` may have any form and must not be null, and `i` must be less than `len`. Each unit is
/// read with `charAt`, whose cost in a rope grows with the depth.
inline u32 codePointAt(void* str, size_t len, size_t& i) {
    u32 u = charAt(str, static_cast<i64>(i++));
    if (isHighSurrogate(u) && i < len) {
        u32 lo = charAt(str, static_cast<i64>(i));
        if (isLowSurrogate(lo)) { ++i; return combineSurrogates(u, lo); }
    }
    return u;
}

// ============================================================================
// Concatenation
// ============================================================================

// ===== Hash states given when a String is built =====
//
// The hash slot of a String caches its *hash state*, the CRC32C state of its units (`stringHashSlot` in Heap.hpp,
// Crc32c.hpp), from which its value hash is computed. The state of two Strings joined together follows from the state
// of each and the length of the second. So when an operation builds a String from others, its *parts*, it can often
// *compose* the state of the result without reading the units of the parts, and write it into the new String's slot.
//
// Below, a part is *long* if it has at least `kStringHashSlotMinUnits` units, and otherwise *short*. A slot is *filled*
// if it is not 0. A state of 0 stands for one that is not known.

/// The choices about which Strings are given a hash state when they are built. They affect how much hashing is done
/// and when, and never what a String's hash is.
struct BuildHashConfig {
    bool propagate = true;    ///< `flattenToLeaf` copies the state of its operand to the copy, if that has a slot.
    bool compose = true;      ///< A String built from parts gets its state from theirs, if `ComposeCheck` allows.
    bool hashUnknown = true;  ///< Composing may hash a long part whose slot is empty. `makeRope` never does.
    u32 shortBudget = kStringHashSlotMinUnits; ///< The most units of short parts without a state that one build hashes.
};
/// Returns the process's one `BuildHashConfig`, which is valid until the process ends and may be changed through the
/// reference. Nothing guards it, so it must not be changed while another thread builds Strings.
BuildHashConfig& buildHashConfig();

/// A record of the hashing done to compose the state of one new String: how much more is allowed, and how much has
/// been done.
struct BuildHashing {
    u32 budget;          ///< How many units of short parts without a state may still be hashed.
    bool hashUnknown;    ///< Whether a long part whose slot is empty may be hashed.
    u64 hashed = 0;      ///< The total length of the parts hashed so far, in units.
    /// Begins a build with the limits that `c` sets.
    explicit BuildHashing(const BuildHashConfig& c) : budget(c.shortBudget), hashUnknown(c.hashUnknown) {}
};

/// A decision, made before any part is hashed, on whether to compose the state of a new String from those of its
/// parts.
///
/// Add each part, and then ask `ok`. Composing is worth while only if some part is long or has a filled slot, since
/// otherwise hashing the result when it is needed costs no more. It is possible only if every long part has a filled
/// slot or may be hashed, and the short parts whose state is not known fit the budget.
struct ComposeCheck {
    u32 anchors = 0;      ///< The number of parts that are long or have a filled slot.
    u64 shortUnits = 0;   ///< The total length of the short parts without a filled slot.
    bool blocked = false; ///< Once true, `ok` is false whatever is added, so the caller may stop adding.
    /// Counts the part `s`. A null or empty one changes nothing.
    void add(void* s, const BuildHashConfig& hc);
    /// Returns whether to compose, given the parts added. `hc` must be the configuration they were added with.
    bool ok(const BuildHashConfig& hc) const { return !blocked && anchors > 0 && shortUnits <= hc.shortBudget; }
};

/// Returns the hash state of the part `s`, or 0 if it is not known. The state of a null or empty part is
/// `crc32c::kEmpty`.
///
/// A state in a filled slot is returned as it is. Otherwise a short part is hashed if it fits what is left of the
/// budget of `bh`, and a long one if `bh` allows it. The state is then stored in the part's slot, if it has one.
u32 partRaw(void* s, BuildHashing& bh);

/// Returns the hash state of a String `x` followed by a String `y`, given the states `a` of `x` and `b` of `y`, and
/// the length `nb` of `y` in units. Returns 0 if `a` or `b` is 0.
u32 composeRaw(u32 a, u32 b, u64 nb);

/// Returns the hash state in the slot of `s`, or 0 if the slot is empty, `s` has no slot, or `s` is null.
u32 slotRaw(void* s);

/// Writes the hash state `raw` into the slot of the new String `r`, and returns `r`. Writes nothing if `raw` is 0,
/// `r` has no slot, or `r` is an embedded constant.
///
/// `raw` must be the state of the units of `r`. `site` is the `BuildSite` that built it, and `hashed` is how many
/// units were hashed to compute `raw`. The hash census, when it is on, counts both if `r` has a slot.
HPointer giveBuiltHash(HPointer r, u32 raw, int site, u64 hashed);

/// Returns `a` followed by `b`.
///
/// If either is null or empty, the other is returned as it is. The result is a new copy if its length is at most
/// `string_flatten_limit` and each operand is shorter than `string_append_rope_min`: a UTF-8 form if it is all ASCII
/// and UTF-8 Strings are enabled, and otherwise a UTF-16 String. In any other case `appendRope` makes a rope of them,
/// so a long String that grows by appends is not copied at each one. The limit on the length is that of `makeRope`.
///
/// A GC point unless an operand is null or empty.
inline HPointer append(void* a, void* b) {
    if (!a && !b) return alloc::emptyString();
    if (!a) return Allocator::instance().wrap(b);
    if (!b) return Allocator::instance().wrap(a);

    size_t len_a = rawLen(a);
    size_t len_b = rawLen(b);

    if (len_a == 0) return Allocator::instance().wrap(b);
    if (len_b == 0) return Allocator::instance().wrap(a);

    size_t total_len = len_a + len_b;
    const HeapConfig& cfg = Allocator::instance().getConfig();
    if (total_len <= cfg.string_flatten_limit &&
        std::max(len_a, len_b) < cfg.string_append_rope_min) {
        // The result's hash state is composed first, while `a` and `b` are still good.
        u32 raw = 0;
        u64 hashed = 0;
        const BuildHashConfig& hc = buildHashConfig();
        if (hc.compose && total_len >= kStringHashSlotMinUnits) {
            ComposeCheck cc;
            cc.add(a, hc);
            cc.add(b, hc);
            if (cc.ok(hc)) {
                BuildHashing bh(hc);
                const u32 ra = partRaw(a, bh);
                raw = ra ? composeRaw(ra, partRaw(b, bh), len_b) : 0;
                hashed = bh.hashed;
            }
        }
        if (isUtf8(a) && isUtf8(b) &&
            Allocator::instance().getConfig().utf8_strings_enabled) {
            auto& allocator = Allocator::instance();
            HPointer aHp = allocator.wrap(a);
            HPointer bHp = allocator.wrap(b);
            AsciiOut out;
            { Elm::StackRootGuard g(&aHp, &bHp); out = allocAsciiOut(total_len); }
            auto pa = utf8Bytes(Allocator::resolveFast(aHp));
            auto pb = utf8Bytes(Allocator::resolveFast(bHp));
            std::memcpy(out.dst, pa.first, pa.second);
            std::memcpy(out.dst + pa.second, pb.first, pb.second);
            return giveBuiltHash(finishAsciiOut(out), raw, kBuildAppend, hashed);
        }
        if (isUtf8(a)) GC_STATS_UTF8_WIDEN_SITE(UTF8_WIDEN_APPEND_MIXED, len_a);
        if (isUtf8(b)) GC_STATS_UTF8_WIDEN_SITE(UTF8_WIDEN_APPEND_MIXED, len_b);
        auto bufA = toStdU16String(a);
        auto bufB = toStdU16String(b);
        std::vector<u16> data(total_len);
        std::memcpy(data.data(), bufA.data(), bufA.size() * sizeof(u16));
        std::memcpy(data.data() + bufA.size(), bufB.data(), bufB.size() * sizeof(u16));
        // An all-ASCII result goes back to a UTF-8 form, so that a UTF-16 operand holding only ASCII does not make
        // every later append to the result widen.
        if (Allocator::instance().getConfig().utf8_strings_enabled) {
            u16 acc = 0;
            for (size_t i = 0; i < total_len; ++i) acc |= data[i];
            if (acc < 0x80) {
                AsciiOut out = allocAsciiOut(total_len);
                for (size_t i = 0; i < total_len; ++i)
                    out.dst[i] = static_cast<u8>(data[i]);
                return giveBuiltHash(finishAsciiOut(out), raw, kBuildAppend, hashed);
            }
        }
        return giveBuiltHash(alloc::allocString(data.data(), total_len), raw, kBuildAppend, hashed);
    }

    auto& allocator = Allocator::instance();
    HPointer aHp = allocator.wrap(a);
    HPointer bHp = allocator.wrap(b);
    return appendRope(aHp, bHp);
}

/// Returns the Strings of the Elm list `stringList` joined in order.
///
/// If the total length is 0, the result is the Empty constant. Up to `string_flatten_limit` it is a new copy: a UTF-8
/// form if it is all ASCII and UTF-8 Strings are enabled, and otherwise a UTF-16 leaf, even where
/// `alloc::allocString` would make a large String. Above that length it shares the elements that are not empty, as a
/// balanced tree of ropes, or as the element itself if there is only one. The limit on the length is that of
/// `makeRope`. A GC point.
HPointer concat(HPointer stringList);

/// Returns the Strings of the Elm list `stringList` joined in order, with `sep` between each element and the next,
/// empty elements included. A null `sep` is the empty String. The result has the form, and the limit on the length,
/// that `concat` gives. A GC point.
HPointer join(void* sep, HPointer stringList);

// ============================================================================
// Slicing
// ============================================================================

/// Returns the units of `str` from index `start` up to but not including `end`. As in Elm's `String.slice`, a
/// negative index counts from the end, and an index outside the String is then moved to its nearer end.
///
/// An empty range, or a null `str`, gives the Empty constant, and the whole range gives `str` itself. Otherwise the
/// result depends on the length of the range:
///
/// - Up to `string_tiny_slice_limit` units, the range is copied. From a UTF-8 form, `makeUtf8LeafFromBytes` makes the
///   copy, with a hash slot. From a flat UTF-16 form or a slice, it does so too if the range has at most 512 units,
///   all ASCII, and UTF-8 Strings are enabled. Any other copy is a UTF-16 String.
/// - A longer range shares the source. It is a UTF-8 view of a UTF-8 form, or a slice of a flat UTF-16 form. A slice
///   of a slice or a view of a view refers to the base of the first one. A range inside one child of a rope is the
///   slice of that child, and one that spans both children is a rope of a slice of each, formed by the same rules.
///
/// Sharing a range of a rope recurses at each level down to it, and each level holds at least one slot of the
/// thread's root stack. Nothing here checks that there is room, and nothing limits the height of a rope.
///
/// A GC point.
HPointer slice(void* str, i64 start, i64 end);

/// Returns the `n` units of `str` from unit `start`, copied whatever their number, in the form that `slice` gives to
/// a short range. The whole range is not copied but gives `str` itself, and an empty one gives the Empty constant.
/// The range must lie inside `str`. A GC point.
HPointer sliceCopy(void* str, i64 start, i64 n);

/// Returns the `n` units of `str` from unit `start`, sharing its storage whatever their number, in the form that
/// `slice` gives to a long range. The whole range gives `str` itself, and an empty one the Empty constant. The range
/// must lie inside `str`. What `slice` says of the height of a rope applies here. A GC point.
HPointer sliceShare(void* str, i64 start, i64 n);

/// Returns the first `n` units of `str`, or the Empty constant if `n` is not positive or `str` is null. If `n` is at
/// least the length, that is `str` itself. Formed as by `slice`. A GC point.
inline HPointer left(void* str, i64 n) {
    if (n <= 0) return alloc::emptyString();
    return slice(str, 0, n);
}

/// Returns the last `n` units of `str`, or the Empty constant if `n` is not positive or `str` is null. Formed as by
/// `slice`. A GC point.
///
/// `n` should be at most the length `len`. A larger one makes the start index `len - n` negative, and `slice` counts
/// that from the end again: the result is the last `n - len` units, or all of `str` if it has fewer.
inline HPointer right(void* str, i64 n) {
    if (n <= 0) return alloc::emptyString();
    if (!str) return alloc::emptyString();
    i64 len = static_cast<i64>(rawLen(str));
    return slice(str, len - n, len);
}

/// Returns `str` without its first `n` units, which leaves the Empty constant if `n` is at least the length. Formed
/// as by `slice`. If `n` is not positive, returns `str` itself, which must then not be null. A GC point.
inline HPointer dropLeft(void* str, i64 n) {
    if (n <= 0) return Allocator::instance().wrap(str);
    if (!str) return alloc::emptyString();
    i64 len = static_cast<i64>(rawLen(str));
    return slice(str, n, len);
}

/// Returns `str` without its last `n` units. Formed as by `slice`. If `n` is not positive, returns `str` itself,
/// which must then not be null. A GC point.
///
/// `n` should be at most the length `len`. A larger one makes the end index `len - n` negative, and `slice` counts
/// that from the end again, so that only the last `n - len` units are dropped, or all of them if there are fewer.
inline HPointer dropRight(void* str, i64 n) {
    if (n <= 0) return Allocator::instance().wrap(str);
    if (!str) return alloc::emptyString();
    i64 len = static_cast<i64>(rawLen(str));
    return slice(str, 0, len - n);
}

// ============================================================================
// Searching
// ============================================================================

/// Returns the UTF-16 units of `str` and their count, if `str` is a UTF-16 leaf, a large String or a slice, which
/// hold them in one run. Returns null and 0 for a rope, a UTF-8 form or null.
///
/// The pointer is stale after the next GC point, or, if it is into a large String's body, stays good while that
/// String is reachable.
inline std::pair<const u16*, u32> singleSegmentView(void* str) {
    if (!str) return {nullptr, 0};
    Header* hdr = static_cast<Header*>(str);
    if (hdr->tag == Tag_String) {
        ElmString* s = static_cast<ElmString*>(str);
        return {s->chars, s->header.size};
    }
    if (hdr->tag == Tag_LargeStringHeader) {
        LargeStringHeader* h = static_cast<LargeStringHeader*>(str);
        return {largeStringChars(h), h->header.size};
    }
    if (hdr->tag == Tag_StringSlice) {
        ElmStringSlice* slc = static_cast<ElmStringSlice*>(str);
        void* base = Allocator::resolveFast(slc->base);
        if (!base) return {nullptr, 0};
        return {flatStringChars(base) + slc->offset, slc->header.size};
    }
    return {nullptr, 0};
}

/// The units of a String that lie in one run in memory, for reading without a copy.
///
/// At most one of `wide` and `bytes` is not null. `wide` addresses `n` UTF-16 units, and `bytes` addresses `n` ASCII
/// bytes, each of them one unit. The run does not own the units: `unitRun` says how long the pointers stay good.
struct UnitRun {
    const u16* wide = nullptr;
    const u8* bytes = nullptr;
    u32 n = 0;
    /// Returns whether there is a run. One of no units may count.
    bool ok() const { return wide || bytes; }
};

/// Returns the units of `str` as one run, or a run that is not `ok()` if `str` is null or a rope.
///
/// The pointer is stale after the next GC point, or, if it is into a large body, stays good while that String or
/// Bytes is reachable.
inline UnitRun unitRun(void* str) {
    UnitRun r;
    if (!str) return r;
    if (isUtf8(str)) {
        auto pr = utf8Bytes(str);
        r.bytes = pr.first;
        r.n = pr.first ? pr.second : 0;
        return r;
    }
    auto [p, n] = singleSegmentView(str);
    r.wide = p;
    r.n = p ? n : 0;
    return r;
}

/// Calls `f` with the units of `h` and of `n` as pointers of the type that each run has, `const u8*` or `const u16*`,
/// and returns what `f` returns. So one generic `f` serves all four pairings of widths. Both runs must be `ok()`.
template <class F>
inline decltype(auto) withUnitRuns(const UnitRun& h, const UnitRun& n, F&& f) {
    if (h.bytes) {
        if (n.bytes) return f(h.bytes, n.bytes);
        return f(h.bytes, n.wide);
    }
    if (n.bytes) return f(h.wide, n.bytes);
    return f(h.wide, n.wide);
}

/// Returns whether the `n` units at `a` have the same values as the `n` units at `b`. Each of `A` and `B` is `u8` or
/// `u16`.
template <class A, class B>
inline bool unitsEqual(const A* a, const B* b, size_t n) {
    if constexpr (sizeof(A) == sizeof(B)) {
        return std::memcmp(a, b, n * sizeof(A)) == 0;
    } else {
        for (size_t i = 0; i < n; ++i)
            if (static_cast<u16>(a[i]) != static_cast<u16>(b[i])) return false;
        return true;
    }
}

namespace unit_search {

// The vector part of the search. To find a needle, `forEachUnitMatch` first looks for *candidates*, the positions
// where the first unit of the needle and its last unit both match, and tests `kBlock` positions at a time for that.
// Only at a candidate does it compare the units between.
//
// `candidates` tests one block, with SSE2 or with NEON. SSE2 is part of x86-64, so using it needs no check of the
// CPU. On x86-64 `forEachUnitMatch` uses the `Kernels` below instead, whose SSE2 versions are made from `candidates`.
// Where there is neither SSE2 nor NEON, none of this is defined.

#if defined(__SSE2__) || defined(_M_X64)
/// Defined where `candidates` exists.
#define ECO_UNIT_SEARCH_SIMD 1
/// The number of bits that each position has in a mask of candidates.
constexpr unsigned kBits = 1;
/// The number of haystack positions tested at a time.
constexpr size_t kBlock = 64;
/// Returns a mask of the candidates among the `kBlock` positions from `h`. Position `k` is a candidate if
/// `h[k] == first` and, unless `One`, `h[k + off] == last`. Each position has `kBits` bits in the mask, all set or
/// all clear, from bit `k * kBits`.
///
/// `One` is for a needle of one unit. The units from `h` to `h + kBlock` are read, and unless `One` those from
/// `h + off` to `h + off + kBlock`, so all of them must be readable. `first` and `last` must be below 0x100, since
/// only their low 8 bits are compared.
template <bool One>
inline u64 candidates(const u8* h, size_t off, u16 first, u16 last) {
    const __m128i f = _mm_set1_epi8(static_cast<char>(first));
    const __m128i l = _mm_set1_epi8(static_cast<char>(last));
    auto at = [](const u8* p) { return _mm_loadu_si128(reinterpret_cast<const __m128i*>(p)); };
    u64 m = 0;
    for (unsigned j = 0; j < 4; ++j) {
        __m128i c = _mm_cmpeq_epi8(at(h + 16 * j), f);
        if constexpr (!One) c = _mm_and_si128(c, _mm_cmpeq_epi8(at(h + off + 16 * j), l));
        m |= static_cast<u64>(static_cast<u32>(_mm_movemask_epi8(c))) << (16 * j);
    }
    return m;
}
/// Returns the mask that the overload for `u8` returns, for a haystack of UTF-16 units, and reads the same positions.
/// `first` and `last` may be any units.
template <bool One>
inline u64 candidates(const u16* h, size_t off, u16 first, u16 last) {
    const __m128i f = _mm_set1_epi16(static_cast<short>(first));
    const __m128i l = _mm_set1_epi16(static_cast<short>(last));
    auto at = [](const u16* p) { return _mm_loadu_si128(reinterpret_cast<const __m128i*>(p)); };
    auto eight = [&](const u16* p) {
        __m128i c = _mm_cmpeq_epi16(at(p), f);
        if constexpr (!One) c = _mm_and_si128(c, _mm_cmpeq_epi16(at(p + off), l));
        return c;
    };
    u64 m = 0;
    for (unsigned j = 0; j < 4; ++j) {
        // Each lane is 0 or -1, which the signed saturating pack keeps as one byte.
        const __m128i c = _mm_packs_epi16(eight(h + 16 * j), eight(h + 16 * j + 8));
        m |= static_cast<u64>(static_cast<u32>(_mm_movemask_epi8(c))) << (16 * j);
    }
    return m;
}
#elif defined(__ARM_NEON) || defined(__aarch64__)
/// Defined where `candidates` exists.
#define ECO_UNIT_SEARCH_SIMD 1
/// The number of bits that each position has in a mask of candidates: 4, because that is what `nibbles` makes.
constexpr unsigned kBits = 4;
/// The number of haystack positions tested at a time.
constexpr size_t kBlock = 16;
/// Returns a mask with 4 bits for each byte of `m`, in order from bit 0. Each byte must be 0 or 0xFF.
inline u64 nibbles(uint8x16_t m) {
    return vget_lane_u64(vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(m), 4)), 0);
}
/// Returns a mask of the candidates among the `kBlock` positions from `h`. Position `k` is a candidate if
/// `h[k] == first` and, unless `One`, `h[k + off] == last`. Each position has `kBits` bits in the mask, all set or
/// all clear, from bit `k * kBits`.
///
/// `One` is for a needle of one unit. The units from `h` to `h + kBlock` are read, and unless `One` those from
/// `h + off` to `h + off + kBlock`, so all of them must be readable. `first` and `last` must be below 0x100, since
/// only their low 8 bits are compared.
template <bool One>
inline u64 candidates(const u8* h, size_t off, u16 first, u16 last) {
    uint8x16_t c = vceqq_u8(vld1q_u8(h), vdupq_n_u8(static_cast<u8>(first)));
    if constexpr (!One) c = vandq_u8(c, vceqq_u8(vld1q_u8(h + off), vdupq_n_u8(static_cast<u8>(last))));
    return nibbles(c);
}
/// Returns the mask that the overload for `u8` returns, for a haystack of UTF-16 units, and reads the same positions.
/// `first` and `last` may be any units.
template <bool One>
inline u64 candidates(const u16* h, size_t off, u16 first, u16 last) {
    const uint16x8_t f = vdupq_n_u16(first), l = vdupq_n_u16(last);
    uint16x8_t lo = vceqq_u16(vld1q_u16(h), f), hi = vceqq_u16(vld1q_u16(h + 8), f);
    if constexpr (!One) {
        lo = vandq_u16(lo, vceqq_u16(vld1q_u16(h + off), l));
        hi = vandq_u16(hi, vceqq_u16(vld1q_u16(h + off + 8), l));
    }
    return nibbles(vcombine_u8(vmovn_u16(lo), vmovn_u16(hi)));
}
#endif

}  // namespace unit_search

#if defined(__x86_64__) || defined(_M_X64)
/// Defined where the search uses the `Kernels` that suit the CPU.
#define ECO_UNIT_SEARCH_DISPATCH 1
namespace unit_search {
/// A function that looks for the first block of a haystack of ASCII bytes that has a candidate, as `candidates`
/// defines one.
///
/// It tests blocks of `kBlock` positions, the first at `i`, for as long as a whole block fits, which is while its
/// last position is at most `lastStart`. If a block has a candidate, it returns the index of the block's first
/// position and stores the block's mask, one bit for each position, in `*m`. Otherwise it stores 0 there and returns
/// the first index that it has not tested.
///
/// `off` is the length of the needle less 1, and `lastStart` the last index at which the needle can start. The loop
/// is inside the function so that the compiler can keep the units compared in vector registers from block to block. A
/// function of this type never collects.
using ScanBytes = size_t (*)(const u8* h, size_t i, size_t lastStart, size_t off, u16 first, u16 last, u64* m);
/// A function that does for a haystack of UTF-16 units what a `ScanBytes` does for bytes.
using ScanWide = size_t (*)(const u16* h, size_t i, size_t lastStart, size_t off, u16 first, u16 last, u64* m);
/// The scan functions for one level of the CPU's instruction set. In each array, entry 1 is for a needle of one unit,
/// which compares `first` alone, and entry 0 is for a longer needle.
struct Kernels {
    ScanBytes bytes[2];
    ScanWide wide[2];
};
/// The levels of the instruction set for which there are kernels. Avx512 needs both AVX-512F and AVX-512BW.
enum class Tier : u8 { Sse2, Avx2, Avx512 };
/// Returns the kernels in use, a constant that is valid until the process ends.
///
/// They are chosen at the first call: those of the highest level that the CPU and the operating system support, or of
/// the level that the environment variable `ECO_UNIT_SEARCH` names (`sse2`, `avx2` or `avx512`). Any other value, or
/// a level that is not supported, is ignored.
const Kernels& kernels();
/// Returns the level of the kernels in use, choosing it first if need be, as `kernels` does.
Tier currentTier();
/// Returns whether the CPU and the operating system can run the kernels of level `t`.
bool tierSupported(Tier t);
/// Makes `kernels` return those of level `t` until the next call of this. `t` must be supported, which is not
/// checked. Nothing guards the change, so no other thread may be searching. It is for tests.
void forceTierForTesting(Tier t);
}  // namespace unit_search
#endif

/// Calls `onMatch(i)` for each index `i` at which the `nn` units of `nd` occur in the `hn` units of `h`, in
/// increasing order. Stops as soon as `onMatch` returns false.
///
/// `H` and `N` are each `u8` or `u16`. Units are compared by value, so an ASCII byte matches the UTF-16 unit of the
/// same value, and a haystack of bytes must be ASCII. If `overlapping` is true, the search goes on one unit after the
/// start of a match, and otherwise after its end. A needle of no units has no matches. If `h` or `nd` is inside a
/// String, `onMatch` must not run a GC point.
///
/// Where there are vector instructions, the first and last units of the needle are tested together, a block of
/// positions at a time, and the units between only where both match. A scalar loop tests the positions that no block
/// covers. Outside x86-64, a needle of one unit in a haystack of bytes is found with `memchr` instead.
template <class H, class N, class F>
inline void forEachUnitMatch(const H* h, size_t hn, const N* nd, size_t nn, bool overlapping,
                             F&& onMatch) {
    if (nn == 0 || nn > hn) return;
    const size_t step = overlapping ? 1 : nn;
    const u16 first = static_cast<u16>(nd[0]);
    const u16 lastUnit = static_cast<u16>(nd[nn - 1]);
    if constexpr (sizeof(H) == 1) {
        if (first >= 0x80 || lastUnit >= 0x80) return;  // An ASCII haystack has no such unit.
    }
    const size_t off = nn - 1;
    const size_t lastStart = hn - nn;
    auto middleMatches = [&](size_t p) { return nn <= 2 || unitsEqual(h + p + 1, nd + 1, nn - 2); };
    size_t i = 0;     // The next position to test.
    size_t next = 0;  // The earliest position a match may start at.
#ifdef ECO_UNIT_SEARCH_DISPATCH
    if (lastStart + 1 >= unit_search::kBlock) {
        const unit_search::Kernels& ks = unit_search::kernels();
        const int one = nn == 1 ? 1 : 0;
        for (;;) {
            u64 m = 0;
            size_t base;
            if constexpr (sizeof(H) == 1)
                base = ks.bytes[one](reinterpret_cast<const u8*>(h), i, lastStart, off, first, lastUnit, &m);
            else
                base = ks.wide[one](reinterpret_cast<const u16*>(h), i, lastStart, off, first, lastUnit, &m);
            if (m == 0) {
                i = base;
                break;
            }
            i = base + unit_search::kBlock;
            while (m != 0) {
                const size_t p = base + static_cast<size_t>(__builtin_ctzll(m));
                m &= m - 1;
                if (p < next || !middleMatches(p)) continue;
                if (!onMatch(p)) return;
                next = p + step;
            }
            if (next > i) i = next;
        }
    }
#else
    if constexpr (sizeof(H) == 1) {
        // The C library's `memchr` may use wider vectors than the blocks below.
        if (nn == 1) {
            while (i <= lastStart) {
                const void* hit = std::memchr(h + i, first, lastStart - i + 1);
                if (!hit) return;
                i = static_cast<size_t>(static_cast<const H*>(hit) - h);
                if (!onMatch(i)) return;
                i += 1;
            }
            return;
        }
    }
#ifdef ECO_UNIT_SEARCH_SIMD
    auto blocks = [&](auto one) {
        constexpr bool One = decltype(one)::value;
        constexpr unsigned B = unit_search::kBits;
        constexpr size_t W = unit_search::kBlock;
        constexpr u64 group = (u64{1} << B) - 1;
        while (i + W - 1 <= lastStart) {
            const size_t base = i;
            u64 m = unit_search::candidates<One>(h + base, off, first, lastUnit);
            i += W;
            while (m != 0) {
                const unsigned k = static_cast<unsigned>(__builtin_ctzll(m)) / B;
                m &= ~(group << (k * B));
                const size_t p = base + k;
                if (p < next || !middleMatches(p)) continue;
                if (!onMatch(p)) return false;
                next = p + step;
            }
            if (next > i) i = next;
        }
        return true;
    };
    if (!(nn == 1 ? blocks(std::true_type{}) : blocks(std::false_type{}))) return;
#endif
#endif
    for (i = std::max(i, next); i <= lastStart; ++i) {
        if (static_cast<u16>(h[i]) != first || static_cast<u16>(h[i + off]) != lastUnit || !middleMatches(i))
            continue;
        if (!onMatch(i)) return;
        i += step - 1;
    }
}

/// Calls `u16cb(p, n)` for each UTF-16 segment, and `u8cb(p, n)` for each UTF-8 segment, of the `len` units of `str`
/// from unit `off`, in order. It is `forEachSegmentEx` for a part of a String: the first and last segments are cut to
/// the range, and in a rope the leaves outside the range are not visited.
///
/// A callback may return a `bool`, and false then stops the walk. One that returns nothing never stops it. Returns
/// false if a callback stopped the walk, and otherwise true, also for a null `str`. `off + len` must not exceed the
/// length of `str`.
///
/// The pointers stay good for as long as those of `forEachSegmentEx`, and here too a callback must not run a GC
/// point. A rope of any depth is walked without recursion.
///
/// The walk goes straight down to the leaf that holds `off`, and only notes a right child on the way if the range
/// reaches into it. So a short range at the start of a rope that grew by appends costs little more than one header
/// read for each level.
template <class F16, class F8>
inline bool forEachSegmentFrom(void* str, size_t off, size_t len, F16&& u16cb, F8&& u8cb) {
    if (!str || len == 0) return true;
    const size_t end = off + len;
    auto call = [](auto& cb, auto p, size_t n) -> bool {
        if constexpr (std::is_void_v<decltype(cb(p, n))>) {
            cb(p, n);
            return true;
        } else {
            return cb(p, n);
        }
    };
    // Calls the callback for the part of `o`, which is not a rope and starts at unit `start` of `str`, that lies in
    // the range.
    auto leaf = [&](void* o, size_t start) -> bool {
        Header* h = static_cast<Header*>(o);
        const size_t lo = std::max(off, start);
        const size_t hi = std::min(end, start + static_cast<size_t>(h->size));
        if (lo >= hi) return true;
        const size_t a = lo - start;
        const size_t k = hi - lo;
        switch (h->tag) {
            case Tag_String:
                return call(u16cb, static_cast<const u16*>(static_cast<ElmString*>(o)->chars) + a, k);
            case Tag_LargeStringHeader:
                return call(u16cb,
                            static_cast<const u16*>(largeStringChars(static_cast<LargeStringHeader*>(o))) + a,
                            k);
            case Tag_StringSlice: {
                ElmStringSlice* slc = static_cast<ElmStringSlice*>(o);
                void* base = Allocator::resolveFast(slc->base);
                if (!base) return true;
                return call(u16cb, static_cast<const u16*>(flatStringChars(base) + slc->offset) + a, k);
            }
            case Tag_StringUtf8Leaf:
            case Tag_StringUtf8View: {
                auto pr = utf8Bytes(o);
                if (!pr.first) return true;
                return call(u8cb, pr.first + a, k);
            }
            default:
                return true;
        }
    };
    if (static_cast<Header*>(str)->tag != Tag_StringRope) return leaf(str, 0);

    struct Item {
        void* obj;
        size_t start;
    };
    // The subtrees still to visit, last in first out: the first 64 on the C++ stack, so that a walk that never holds
    // more needs no `malloc`, and any more in a vector.
    struct Items {
        Item inl[64];
        size_t n = 0;
        std::vector<Item> more;
        bool empty() const { return n == 0 && more.empty(); }
        void push(Item x) {
            if (more.empty() && n < 64) inl[n++] = x;
            else more.push_back(x);
        }
        Item pop() {
            if (!more.empty()) {
                Item x = more.back();
                more.pop_back();
                return x;
            }
            return inl[--n];
        }
    } stack;
    {
        void* node = str;
        size_t start = 0;
        while (static_cast<Header*>(node)->tag == Tag_StringRope) {
            ElmStringRope* r = static_cast<ElmStringRope*>(node);
            void* leftObj = Allocator::resolveFast(r->left);
            const size_t mid = start + (leftObj ? static_cast<Header*>(leftObj)->size : 0);
            if (off < mid) {
                if (end > mid) {
                    if (void* rightObj = Allocator::resolveFast(r->right)) stack.push({rightObj, mid});
                }
                node = leftObj;
            } else {
                node = Allocator::resolveFast(r->right);
                start = mid;
                if (!node) return true;
            }
        }
        if (!leaf(node, start)) return false;
    }
    while (!stack.empty()) {
        Item it = stack.pop();
        // Items come off the stack in order of their start, so nothing after this one is in range.
        if (it.start >= end) break;
        Header* h = static_cast<Header*>(it.obj);
        if (h->tag != Tag_StringRope) {
            if (!leaf(it.obj, it.start)) return false;
            continue;
        }
        ElmStringRope* r = static_cast<ElmStringRope*>(it.obj);
        void* leftObj = Allocator::resolveFast(r->left);
        void* rightObj = Allocator::resolveFast(r->right);
        const size_t leftLen = leftObj ? static_cast<Header*>(leftObj)->size : 0;
        const size_t mid = it.start + leftLen;
        if (rightObj && mid < end && it.start + h->size > off) stack.push({rightObj, mid});
        if (leftObj && mid > off) stack.push({leftObj, it.start});
    }
    return true;
}

/// The units of a needle as one run, whatever its form: in place if `unitRun` finds a run there, and otherwise, for a
/// rope, as a UTF-16 copy that this object owns.
///
/// So a search need not handle a needle in several segments. `run` is not `ok()` only if the needle is null. A `run`
/// in place is good for as long as what `unitRun` returns, and one that is a copy lasts as long as this object. A
/// `NeedleRun` can be neither copied nor moved, because `run` may point into `owned`.
struct NeedleRun {
    UnitRun run;
    std::u16string owned;   ///< The copy, or empty if `run` is in place.

    /// Makes the run for the String `s`, which may be null.
    explicit NeedleRun(void* s) {
        run = unitRun(s);
        if (!run.ok() && s) {
            owned = toStdU16String(s);
            run.wide = reinterpret_cast<const u16*>(owned.data());
            run.bytes = nullptr;
            run.n = static_cast<u32>(owned.size());
        }
    }
    NeedleRun(const NeedleRun&) = delete;
    NeedleRun& operator=(const NeedleRun&) = delete;
};

/// Calls `onMatch(i)` for each index `i` at which the units of `nd` occur in the String `hay`, of any form, in
/// increasing order. Stops as soon as `onMatch` returns false. `overlapping` means what it does in
/// `forEachUnitMatch`, and a null `hay` or an empty `nd` has no matches. `nd` must be `ok()`, as the run of a needle
/// that is not null is, and `onMatch` must not run a GC point.
///
/// The haystack is searched segment by segment and not copied. A match inside one segment is found there. One that
/// spans segments is found in a *window*: the last `nd.n - 1` units before a segment (the *carry*), and then up to as
/// many units from its start. The window is in UTF-16, and in C++ memory from `malloc` if the needle has more than
/// 129 units.
template <class F>
inline void forEachUnitMatchSegmented(void* hay, const UnitRun& nd, bool overlapping, F&& onMatch) {
    const size_t nn = nd.n;
    if (nn == 0 || !hay) return;
    const size_t hn = static_cast<Header*>(hay)->size;
    if (nn > hn) return;
    const size_t step = overlapping ? 1 : nn;
    const size_t keep = nn - 1;  // The most units the carry holds.

    constexpr size_t kStack = 128;
    u16 carryStack[kStack];
    u16 windowStack[2 * kStack];
    std::vector<u16> carryHeap, windowHeap;
    u16* carry = carryStack;
    u16* window = windowStack;
    if (keep > kStack) {
        carryHeap.resize(keep);
        windowHeap.resize(2 * keep);
        carry = carryHeap.data();
        window = windowHeap.data();
    }
    size_t carryLen = 0;    // Units in `carry`: the last ones seen, at most `keep`.
    size_t carryStart = 0;  // The index of `carry[0]` in the haystack.
    size_t pos = 0;         // The index of the current segment's first unit.
    size_t next = 0;        // The earliest index a match may start at.

    auto needleAt = [&](size_t k) -> u16 { return nd.bytes ? nd.bytes[k] : nd.wide[k]; };

    auto segment = [&](auto p, size_t k) -> bool {
        // (a) Matches that start in the carry and end in this segment.
        if (carryLen > 0) {
            const size_t take = std::min(k, keep);
            std::memcpy(window, carry, carryLen * sizeof(u16));
            for (size_t i = 0; i < take; ++i) window[carryLen + i] = static_cast<u16>(p[i]);
            const size_t wlen = carryLen + take;
            for (size_t i = 0; i < carryLen && i + nn <= wlen; ++i) {
                const size_t g = carryStart + i;
                if (g < next) continue;
                size_t j = 0;
                while (j < nn && window[i + j] == needleAt(j)) ++j;
                if (j == nn) {
                    if (!onMatch(g)) return false;
                    next = g + step;
                }
            }
        }
        // (b) Matches wholly inside this segment, from `next` on.
        const size_t s0 = next > pos ? next - pos : 0;
        bool go = true;
        if (s0 < k) {
            auto inSeg = [&](size_t j) {
                const size_t g = pos + s0 + j;
                next = g + step;
                go = onMatch(g);
                return go;
            };
            if (nd.bytes)
                forEachUnitMatch(p + s0, k - s0, nd.bytes, nn, overlapping, inSeg);
            else
                forEachUnitMatch(p + s0, k - s0, nd.wide, nn, overlapping, inSeg);
            if (!go) return false;
        }
        // (c) The carry becomes the last `keep` units of the carry followed by this segment.
        if (keep > 0) {
            if (k >= keep) {
                for (size_t i = 0; i < keep; ++i) carry[i] = static_cast<u16>(p[k - keep + i]);
                carryLen = keep;
            } else {
                const size_t fromCarry = std::min(carryLen, keep - k);
                std::memmove(carry, carry + (carryLen - fromCarry), fromCarry * sizeof(u16));
                for (size_t i = 0; i < k; ++i) carry[fromCarry + i] = static_cast<u16>(p[i]);
                carryLen = fromCarry + k;
            }
            carryStart = pos + k - carryLen;
        }
        pos += k;
        return true;
    };
    forEachSegmentFrom(
        hay, 0, hn, [&](const u16* p, size_t k) { return segment(p, k); },
        [&](const u8* p, size_t k) { return segment(p, k); });
}

/// Returns whether the units of `str` from unit `off` begin with those of `affix`. `str` may have any form and is not
/// copied. `off + affix.n` must not exceed its length, and `affix` must be `ok()`.
inline bool unitsEqualAt(void* str, size_t off, const UnitRun& affix) {
    size_t done = 0;
    auto cmp = [&](auto p, size_t k) -> bool {
        const bool eq = affix.bytes ? unitsEqual(p, affix.bytes + done, k) : unitsEqual(p, affix.wide + done, k);
        done += k;
        return eq;
    };
    const bool all = forEachSegmentFrom(
        str, off, affix.n, [&](const u16* p, size_t k) { return cmp(p, k); },
        [&](const u8* p, size_t k) { return cmp(p, k); });
    return all && done == affix.n;
}

/// Returns whether the units of `needle` occur in `haystack`. A null `needle` occurs in anything, and any other
/// occurs in no null `haystack`.
///
/// It is not a GC point, and must not become one: the compiler's facts about kernel functions say that
/// `String.contains` never collects.
bool contains(void* needle, void* haystack);

/// Returns whether the units of `str` begin with those of `prefix`. Anything begins with a null `prefix`, and a null
/// `str` begins with no other.
///
/// A GC point, because it may make a flat copy of a rope and search that. Only a rope of 4096 to 8 Mi units is
/// copied, usually when it is searched for the second time running by `startsWith`, `endsWith`, `indexes` or `split`.
/// `eco_string_flat` caches the copy for later searches.
bool startsWith(void* prefix, void* str);

/// Returns whether the units of `str` end with those of `suffix`. Anything ends with a null `suffix`, and a null
/// `str` ends with no other. A GC point, as `startsWith` is.
bool endsWith(void* suffix, void* str);

/// Returns the Elm list of the indexes, in UTF-16 units, at which `needle` occurs in `haystack`, in increasing order.
/// The occurrences do not overlap: the search goes on after the end of each match, so `"aa"` occurs in `"aaaa"` at 0
/// and 2.
///
/// A null `haystack`, or a null or empty `needle`, gives the empty list. A GC point.
HPointer indexes(void* needle, void* haystack);

// ============================================================================
// Transformation
// ============================================================================

/// Returns `str` with each code point mapped by `CaseMap::upper` if `upper` is true, and otherwise by
/// `CaseMap::lower`.
///
/// This is Unicode's simple case mapping, which takes one code point to one, whatever is around it. The result has as
/// many units as `str`, because no mapping goes from a code point of one unit to one of two, or back. A lone
/// surrogate stays as it is. The result is a UTF-8 form if it is all ASCII and UTF-8 Strings are enabled, and
/// otherwise a UTF-16 String.
///
/// `str` must not be null or empty. A GC point.
inline HPointer caseMapGeneral(void* str, bool upper) {
    std::u16string src = toStdU16String(str);
    const u16* p = reinterpret_cast<const u16*>(src.data());
    const size_t n = src.size();
    std::vector<u16> out;
    out.reserve(n);
    u16 acc = 0;
    for (size_t i = 0; i < n;) {
        const u32 cp = nextCodePoint(p, n, i);
        const u32 m = upper ? CaseMap::upper(cp) : CaseMap::lower(cp);
        const size_t before = out.size();
        appendCodePoint(out, m);
        for (size_t k = before; k < out.size(); ++k) acc |= out[k];
    }
    if (acc < 0x80 && Allocator::instance().getConfig().utf8_strings_enabled) {
        AsciiOut ao = allocAsciiOut(out.size());
        for (size_t k = 0; k < out.size(); ++k) ao.dst[k] = static_cast<u8>(out[k]);
        return finishAsciiOut(ao);
    }
    return alloc::allocString(out.data(), out.size());
}

/// Returns whether every UTF-16 unit of `str` is below 0x80, which is true for null. A UTF-8 segment is taken to be
/// ASCII without a look at its bytes.
inline bool allUnitsAscii(void* str) {
    bool ascii = true;
    forEachSegmentEx(
        str,
        [&](const u16* q, u32 k) {
            for (u32 j = 0; j < k && ascii; ++j) ascii = q[j] < 0x80;
        },
        [](const u8*, u32) {});
    return ascii;
}

/// Returns `str` in upper case, as `caseMapGeneral` maps it, or the Empty constant if `str` is null or empty.
///
/// An all-ASCII String in a UTF-8 form gives a UTF-8 form if UTF-8 Strings are enabled. Any other all-ASCII String
/// gives a UTF-16 String. The rest go through `caseMapGeneral`. A GC point.
inline HPointer toUpper(void* str) {
    if (!str) return alloc::emptyString();
    u32 len = rawLen(str);
    if (len == 0) return alloc::emptyString();

    if (isUtf8(str) && Allocator::instance().getConfig().utf8_strings_enabled) {
        auto& allocator = Allocator::instance();
        HPointer srcHp = allocator.wrap(str);
        AsciiOut out;
        { Elm::StackRootGuard guard(&srcHp); out = allocAsciiOut(len); }
        auto pr = utf8Bytes(Allocator::resolveFast(srcHp));
        for (u32 i = 0; i < len; ++i) {
            u8 c = pr.first[i];
            out.dst[i] = (c >= 'a' && c <= 'z') ? static_cast<u8>(c - 32) : c;
        }
        return finishAsciiOut(out);
    }

    if (!allUnitsAscii(str)) return caseMapGeneral(str, /*upper=*/true);

    auto& allocator = Allocator::instance();
    HPointer srcHp = allocator.wrap(str);
    alloc::BlankString out;
    {
        Elm::StackRootGuard guard(&srcHp);
        out = alloc::allocStringBlank(len);
    }
    copyInto(Allocator::resolveFast(srcHp), out.chars);
    for (u32 i = 0; i < out.length; ++i) {
        u16 c = out.chars[i];
        if (c >= 'a' && c <= 'z') out.chars[i] = c - 32;
    }
    return out.hp;
}

/// Returns `str` in lower case, as `caseMapGeneral` maps it, or the Empty constant if `str` is null or empty.
///
/// An all-ASCII String in a UTF-8 form gives a UTF-8 form if UTF-8 Strings are enabled. Any other all-ASCII String
/// gives a UTF-16 String. The rest go through `caseMapGeneral`. A GC point.
inline HPointer toLower(void* str) {
    if (!str) return alloc::emptyString();
    u32 len = rawLen(str);
    if (len == 0) return alloc::emptyString();

    if (isUtf8(str) && Allocator::instance().getConfig().utf8_strings_enabled) {
        auto& allocator = Allocator::instance();
        HPointer srcHp = allocator.wrap(str);
        AsciiOut out;
        { Elm::StackRootGuard guard(&srcHp); out = allocAsciiOut(len); }
        auto pr = utf8Bytes(Allocator::resolveFast(srcHp));
        for (u32 i = 0; i < len; ++i) {
            u8 c = pr.first[i];
            out.dst[i] = (c >= 'A' && c <= 'Z') ? static_cast<u8>(c + 32) : c;
        }
        return finishAsciiOut(out);
    }

    if (!allUnitsAscii(str)) return caseMapGeneral(str, /*upper=*/false);

    auto& allocator = Allocator::instance();
    HPointer srcHp = allocator.wrap(str);
    alloc::BlankString out;
    {
        Elm::StackRootGuard guard(&srcHp);
        out = alloc::allocStringBlank(len);
    }
    copyInto(Allocator::resolveFast(srcHp), out.chars);
    for (u32 i = 0; i < out.length; ++i) {
        u16 c = out.chars[i];
        if (c >= 'A' && c <= 'Z') out.chars[i] = c + 32;
    }
    return out.hp;
}

/// Returns the code points of `str` in reverse order, or the Empty constant if `str` is null or empty.
///
/// The two units of a valid surrogate pair stay in order. A flat UTF-16 String of length 1 is returned as it is. A
/// UTF-8 form gives a UTF-8 form if UTF-8 Strings are enabled, and anything else gives a new UTF-16 String. A GC
/// point.
inline HPointer reverse(void* str) {
    if (!str) return alloc::emptyString();
    u32 len = rawLen(str);
    if (len == 0) return alloc::emptyString();
    if (len == 1 && isLeaf(str)) return Allocator::instance().wrap(str);

    // ASCII has no surrogate pairs, so reversing the bytes reverses the code points.
    if (isUtf8(str) && Allocator::instance().getConfig().utf8_strings_enabled) {
        auto& allocator = Allocator::instance();
        HPointer srcHp = allocator.wrap(str);
        AsciiOut out;
        { Elm::StackRootGuard guard(&srcHp); out = allocAsciiOut(len); }
        auto pr = utf8Bytes(Allocator::resolveFast(srcHp));
        for (u32 i = 0; i < len; ++i) out.dst[i] = pr.first[len - 1 - i];
        return finishAsciiOut(out);
    }

    auto& allocator = Allocator::instance();
    HPointer srcHp = allocator.wrap(str);
    alloc::BlankString out;
    {
        Elm::StackRootGuard guard(&srcHp);
        out = alloc::allocStringBlank(len);
    }
    u32 written = 0;
    forEachSegment(Allocator::resolveFast(srcHp), [&](const u16* p, u32 n) {
        // Each segment, reversed, goes just before the segments already written.
        u16* dst = out.chars + (out.length - written - n);
        for (u32 i = 0; i < n; ++i) dst[i] = p[n - 1 - i];
        written += n;
    });
    // A valid pair H L, reversed unit by unit, reads L H, so swap each L H back. A low surrogate
    // pairs only with the unit before it, so this left-to-right scan restores exactly the
    // source's valid pairs and leaves lone surrogates alone.
    for (u32 i = 0; i + 1 < out.length; ++i) {
        if (isLowSurrogate(out.chars[i]) && isHighSurrogate(out.chars[i + 1])) {
            std::swap(out.chars[i], out.chars[i + 1]);
            ++i;
        }
    }
    return out.hp;
}

/// Returns whether the UTF-16 unit `c` is white space as JavaScript's `\s` and `String.prototype.trim` define it:
/// TAB, LF, VT, FF, CR, space, U+00A0, U+1680, U+2000 to U+200A, U+2028, U+2029, U+202F, U+205F, U+3000 and U+FEFF.
/// `String.trim`, `trimLeft`, `trimRight` and `words` of elm/core use this set.
inline bool isJsWhitespace(u16 c) {
    if (c <= 0x20) return c == 0x20 || (c >= 0x09 && c <= 0x0D);
    if (c < 0xA0) return false;
    return c == 0x00A0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) || c == 0x2028 ||
           c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000 || c == 0xFEFF;
}

/// Returns `str` without the white space (`isJsWhitespace`) at its start and end, as elm/core's `String.trim` does.
///
/// The result is `str` itself if there is none to remove, and the Empty constant if nothing else is there or `str` is
/// null. Otherwise it is what `slice` gives for the rest. The whole of `str` is copied into C++ memory to look for
/// the ends. A GC point.
inline HPointer trim(void* str) {
    if (!str) return alloc::emptyString();
    if (isUtf8(str))
        GC_STATS_UTF8_WIDEN_SITE(UTF8_WIDEN_TRIM, static_cast<Header*>(str)->size);
    auto buf = toStdU16String(str);
    size_t len = buf.size();
    if (len == 0) return alloc::emptyString();

    size_t start = 0;
    while (start < len && isJsWhitespace(buf[start])) {
        ++start;
    }
    size_t end = len;
    while (end > start && isJsWhitespace(buf[end - 1])) {
        --end;
    }
    if (start >= end) return alloc::emptyString();
    if (start == 0 && end == len) return Allocator::instance().wrap(str);

    return slice(str, static_cast<i64>(start), static_cast<i64>(end));
}

/// Returns `str` without the white space at its start. What counts as white space, and the form of the result, are as
/// for `trim`. A GC point.
inline HPointer trimLeft(void* str) {
    if (!str) return alloc::emptyString();
    if (isUtf8(str))
        GC_STATS_UTF8_WIDEN_SITE(UTF8_WIDEN_TRIM, static_cast<Header*>(str)->size);
    auto buf = toStdU16String(str);
    size_t len = buf.size();
    if (len == 0) return alloc::emptyString();

    size_t start = 0;
    while (start < len && isJsWhitespace(buf[start])) {
        ++start;
    }
    if (start == 0) return Allocator::instance().wrap(str);
    if (start >= len) return alloc::emptyString();

    return slice(str, static_cast<i64>(start), static_cast<i64>(len));
}

/// Returns `str` without the white space at its end. What counts as white space, and the form of the result, are as
/// for `trim`. A GC point.
inline HPointer trimRight(void* str) {
    if (!str) return alloc::emptyString();
    if (isUtf8(str))
        GC_STATS_UTF8_WIDEN_SITE(UTF8_WIDEN_TRIM, static_cast<Header*>(str)->size);
    auto buf = toStdU16String(str);
    size_t len = buf.size();
    if (len == 0) return alloc::emptyString();

    size_t end = len;
    while (end > 0 && isJsWhitespace(buf[end - 1])) {
        --end;
    }
    if (end == len) return Allocator::instance().wrap(str);
    if (end == 0) return alloc::emptyString();

    return slice(str, 0, static_cast<i64>(end));
}

/// Returns `n` copies of `str` joined, or the Empty constant if `n` is not positive or `str` is null or empty.
///
/// The result is always a new copy, never a rope: a UTF-8 form from a UTF-8 form if UTF-8 Strings are enabled, and
/// otherwise a UTF-16 String. The total must be less than 2^32 units. A longer UTF-8 result aborts, and a longer
/// UTF-16 one, if there is memory for it, gets the length modulo 2^32. A total of 2^64 or more wraps first, and the
/// copies are then written outside the result. A GC point.
inline HPointer repeat(void* str, i64 n) {
    if (n <= 0 || !str) return alloc::emptyString();

    u32 srcLen = rawLen(str);
    if (srcLen == 0) return alloc::emptyString();

    if (isUtf8(str) && Allocator::instance().getConfig().utf8_strings_enabled) {
        size_t total = static_cast<size_t>(srcLen) * static_cast<size_t>(n);
        auto& allocator = Allocator::instance();
        HPointer srcHp = allocator.wrap(str);
        AsciiOut out;
        { Elm::StackRootGuard guard(&srcHp); out = allocAsciiOut(total); }
        auto pr = utf8Bytes(Allocator::resolveFast(srcHp));
        std::memcpy(out.dst, pr.first, srcLen);
        for (i64 i = 1; i < n; ++i)
            std::memcpy(out.dst + static_cast<size_t>(i) * srcLen, out.dst, srcLen);
        return finishAsciiOut(out);
    }

    size_t total_len = static_cast<size_t>(srcLen) * static_cast<size_t>(n);
    auto& allocator = Allocator::instance();
    HPointer srcHp = allocator.wrap(str);
    alloc::BlankString out;
    {
        Elm::StackRootGuard guard(&srcHp);
        out = alloc::allocStringBlank(total_len);
    }
    void* src = Allocator::resolveFast(srcHp);
    // Copy the source once, then copy that first copy forward.
    copyInto(src, out.chars);
    for (i64 i = 1; i < n; ++i) {
        std::memcpy(out.chars + i * srcLen, out.chars, srcLen * sizeof(u16));
    }
    return out.hp;
}

/// Returns `str` with copies of the unit `padChar` put before it to make it `n` units long.
///
/// If `str` is at least that long already, or `n` is not positive, `str` itself is returned, or the Empty constant if
/// it is null. A null `str` otherwise gives `n` copies of `padChar`. A new String is a UTF-8 form if `padChar` is
/// below 0x80, UTF-8 Strings are enabled, and `str` is null or a UTF-8 form. Otherwise it is a UTF-16 String. `n`
/// must be less than 2^32. For a larger one, a UTF-8 result aborts, and a UTF-16 one, if there is memory for it, is
/// cut to `n` modulo 2^32 units. A GC point.
inline HPointer padLeft(void* str, i64 n, u16 padChar) {
    if (n <= 0) {
        return str ? Allocator::instance().wrap(str) : alloc::emptyString();
    }
    if (!str) {
        if (padChar < 0x80 && Allocator::instance().getConfig().utf8_strings_enabled) {
            AsciiOut out = allocAsciiOut(static_cast<size_t>(n));
            for (u32 i = 0; i < out.len; ++i) out.dst[i] = static_cast<u8>(padChar);
            return finishAsciiOut(out);
        }
        alloc::BlankString out = alloc::allocStringBlank(static_cast<size_t>(n));
        for (u32 i = 0; i < out.length; ++i) out.chars[i] = padChar;
        return out.hp;
    }
    u32 len = rawLen(str);
    if (static_cast<i64>(len) >= n) return Allocator::instance().wrap(str);

    size_t pad_count = static_cast<size_t>(n) - len;

    if (padChar < 0x80 && isUtf8(str) &&
        Allocator::instance().getConfig().utf8_strings_enabled) {
        auto& allocator = Allocator::instance();
        HPointer srcHp = allocator.wrap(str);
        AsciiOut out;
        { Elm::StackRootGuard guard(&srcHp); out = allocAsciiOut(static_cast<size_t>(n)); }
        for (size_t i = 0; i < pad_count; ++i) out.dst[i] = static_cast<u8>(padChar);
        auto pr = utf8Bytes(Allocator::resolveFast(srcHp));
        std::memcpy(out.dst + pad_count, pr.first, len);
        return finishAsciiOut(out);
    }

    auto& allocator = Allocator::instance();
    HPointer srcHp = allocator.wrap(str);
    alloc::BlankString out;
    {
        Elm::StackRootGuard guard(&srcHp);
        out = alloc::allocStringBlank(static_cast<size_t>(n));
    }
    for (size_t i = 0; i < pad_count; ++i) out.chars[i] = padChar;
    copyInto(Allocator::resolveFast(srcHp), out.chars + pad_count);
    return out.hp;
}

/// Returns `str` with copies of the unit `padChar` put after it to make it `n` units long. The special cases, the
/// form of the result and the limit on `n` are those of `padLeft`. A GC point.
inline HPointer padRight(void* str, i64 n, u16 padChar) {
    if (n <= 0) {
        return str ? Allocator::instance().wrap(str) : alloc::emptyString();
    }
    if (!str) {
        if (padChar < 0x80 && Allocator::instance().getConfig().utf8_strings_enabled) {
            AsciiOut out = allocAsciiOut(static_cast<size_t>(n));
            for (u32 i = 0; i < out.len; ++i) out.dst[i] = static_cast<u8>(padChar);
            return finishAsciiOut(out);
        }
        alloc::BlankString out = alloc::allocStringBlank(static_cast<size_t>(n));
        for (u32 i = 0; i < out.length; ++i) out.chars[i] = padChar;
        return out.hp;
    }
    u32 len = rawLen(str);
    if (static_cast<i64>(len) >= n) return Allocator::instance().wrap(str);

    if (padChar < 0x80 && isUtf8(str) &&
        Allocator::instance().getConfig().utf8_strings_enabled) {
        auto& allocator = Allocator::instance();
        HPointer srcHp = allocator.wrap(str);
        AsciiOut out;
        { Elm::StackRootGuard guard(&srcHp); out = allocAsciiOut(static_cast<size_t>(n)); }
        auto pr = utf8Bytes(Allocator::resolveFast(srcHp));
        std::memcpy(out.dst, pr.first, len);
        for (u32 i = len; i < out.len; ++i) out.dst[i] = static_cast<u8>(padChar);
        return finishAsciiOut(out);
    }

    auto& allocator = Allocator::instance();
    HPointer srcHp = allocator.wrap(str);
    alloc::BlankString out;
    {
        Elm::StackRootGuard guard(&srcHp);
        out = alloc::allocStringBlank(static_cast<size_t>(n));
    }
    copyInto(Allocator::resolveFast(srcHp), out.chars);
    for (u32 i = len; i < out.length; ++i) out.chars[i] = padChar;
    return out.hp;
}

// ============================================================================
// Splitting
// ============================================================================

/// Returns the Elm list of the pieces of `str` between the occurrences of `sep`, which are found from the left and do
/// not overlap.
///
/// A null or empty `str` gives a list that holds only the empty String, whatever `sep` is. For any other `str`, a
/// null or empty `sep` gives `toList(str)`.
///
/// Each piece is made by `slice`, so a long one shares units instead of copying them. It is a slice of `str`, or of
/// the flat copy that a search of a rope may make (`startsWith`), or, if a rope is searched where it is, of the leaf
/// that holds the piece. A piece that spans several leaves is joined from a slice of each, as a rope if it has more
/// than `kRopeLeafMergeMax` units, and otherwise with `append`. A GC point.
HPointer split(void* sep, void* str);

/// Returns the Elm list of the code points of `str`, in order, each as the String that `fromChar` gives for it. A
/// null or empty `str` gives the empty list. A GC point.
HPointer toList(void* str);

// ============================================================================
// Conversion
// ============================================================================

/// Copies the units of `str` to `buf`, one `char` each, and stores their number in `*out_len`, if they are all below
/// 0x80 and there are at most `cap` of them. Returns whether it did. No nul is written after them.
///
/// On failure `*out_len` is unchanged and `buf` may hold a part of the copy. `str`, `buf` and `out_len` must not be
/// null, and `buf` must have room for `cap` bytes.
inline bool narrowAsciiToStack(void* str, char* buf, size_t cap, size_t* out_len) {
    if (isUtf8(str)) {
        auto pr = utf8Bytes(str);
        if (pr.second > cap) return false;
        std::memcpy(buf, pr.first, pr.second);
        *out_len = pr.second;
        return true;
    }
    size_t written = 0;
    bool ok = true;
    forEachSegment(str, [&](const u16* p, u32 n) {
        if (!ok) return;
        if (written + n > cap) { ok = false; return; }
        for (u32 i = 0; i < n; ++i) {
            u16 c = p[i];
            if (c > 127) { ok = false; return; }
            buf[written + i] = static_cast<char>(c);
        }
        written += n;
    });
    if (!ok) return false;
    *out_len = written;
    return true;
}

/// Returns `Just` the Int that `str` spells in decimal, or `Nothing`.
///
/// The text must be an optional `+` or `-` and then at least one decimal digit, with nothing else, not even a space.
/// That is what elm/core's `String.toInt` accepts. But here a text of more than 64 units, or a value outside the
/// range of a 64-bit Int, also gives `Nothing`. So does a null or empty `str`. A GC point if the result is `Just`.
inline HPointer toInt(void* str) {
    if (!str) return alloc::nothing();
    u32 len = rawLen(str);
    if (len == 0) return alloc::nothing();

    char buf[64];
    size_t narrowed_len;
    if (len > sizeof(buf) || !narrowAsciiToStack(str, buf, sizeof(buf), &narrowed_len)) {
        return alloc::nothing();
    }

    // `std::from_chars` accepts a leading `-` but not a `+`, so a `+` is skipped here. A digit must follow either sign,
    // or "+-5" would be read as -5.
    const char* first = buf;
    const char* digits = buf;
    if (buf[0] == '+') {
        first = digits = buf + 1;
    } else if (buf[0] == '-') {
        digits = buf + 1;
    }
    if (digits == buf + narrowed_len || *digits < '0' || *digits > '9') return alloc::nothing();

    i64 val;
    auto [end, ec] = std::from_chars(first, buf + narrowed_len, val, 10);
    if (ec != std::errc() || end != buf + narrowed_len) return alloc::nothing();

    return alloc::just(alloc::unboxedInt(val), false);
}

/// Returns `Just` the Float that `str` spells, or `Nothing`.
///
/// It follows elm/core's `String.toFloat`, which refuses a text that is empty or has white space or an `x`, `b` or
/// `o` in it, and otherwise returns what JavaScript's `Number` makes of the text, unless that is NaN. So a number too
/// large for a Float gives infinity, one too small gives 0 or a subnormal, and `Infinity`, with or without a sign, is
/// accepted.
///
/// It differs from that in a few cases:
///
/// - A text of more than 127 units gives `Nothing`.
/// - `0B1` and `0O7`, with a capital letter, give `Nothing`, where `Number` reads them as binary and octal.
/// - `0X` begins a hexadecimal number, as it does for `Number`, but a sign before it or a hexadecimal fraction is
///   accepted too: `-0X10` gives -16 and `0X1.8` gives 1.5, where `Number` gives NaN.
/// - `Infinity` followed by a nul character is accepted, mostly whatever comes after the nul.
///
/// The number is read by `strtod`, whose decimal point depends on the locale of the process. A null `str` gives
/// `Nothing`. A GC point if the result is `Just`.
inline HPointer toFloat(void* str) {
    if (!str) return alloc::nothing();
    u32 len = rawLen(str);
    if (len == 0) return alloc::nothing();

    char buf[128];
    size_t narrowed_len;
    if (len > sizeof(buf) - 1 ||
        !narrowAsciiToStack(str, buf, sizeof(buf) - 1, &narrowed_len)) {
        return alloc::nothing();
    }
    buf[narrowed_len] = '\0';

    for (size_t i = 0; i < narrowed_len; ++i) {
        char c = buf[i];
        if (c == 'x' || c == 'b' || c == 'o' || std::isspace(static_cast<unsigned char>(c))) {
            return alloc::nothing();
        }
    }
    const char* body = (buf[0] == '+' || buf[0] == '-') ? buf + 1 : buf;
    if (std::strcmp(body, "Infinity") == 0) {
        double inf = std::numeric_limits<double>::infinity();
        return alloc::justKind(alloc::unboxedFloat(buf[0] == '-' ? -inf : inf), 2);
    }
    // `strtod` also reads spellings that `Number` does not: `inf`, `infinity` and `nan` in any case, and a hexadecimal
    // number with an exponent after a `p`.
    for (const char* q = body; *q; ++q) {
        char c = *q;
        if (c == 'i' || c == 'I' || c == 'n' || c == 'N' || c == 'p' || c == 'P') {
            return alloc::nothing();
        }
    }

    // The results of `strtod` when it reports a range error are those of `Number`: an infinity on overflow, and 0 or a
    // subnormal on underflow. So the error need not be looked at.
    char* end;
    double val = std::strtod(buf, &end);
    if (end != buf + narrowed_len) return alloc::nothing();
    if (std::isnan(val)) return alloc::nothing();

    return alloc::justKind(alloc::unboxedFloat(val), 2);
}

/// Returns the decimal text of `n`, with a `-` in front if it is negative, as a String that `makeUtf8LeafFromBytes`
/// makes. A GC point.
inline HPointer fromInt(i64 n) {
    // A 64-bit integer with its sign is at most 20 characters.
    char buf[24];
    auto [end, ec] = std::to_chars(buf, buf + sizeof(buf), n);
    (void)ec;
    return makeUtf8LeafFromBytes(reinterpret_cast<const u8*>(buf),
                                 static_cast<u32>(end - buf));
}

/// Writes `n` to `buf` as JavaScript's `Number.prototype.toString` writes it, and returns the length of the text.
/// `buf` must have room for 32 bytes. No nul is written after the text.
///
/// The text is "NaN", "Infinity" or "-Infinity" for those values, and "0" for either zero. Any other value is written
/// with the fewest digits that read back as `n`. The notation is fixed if 1e-6 <= |n| < 1e21, as in "1000000000" and
/// "0.000001", and otherwise has an exponent, as in "1e+21", "1e-7" and "1.5e+300". `std::to_chars` cannot make the
/// choice between the two, because it would write 1e9 as "1e+09".
inline size_t formatFloatShortest(f64 n, char* buf) {
    if (std::isnan(n)) {
        std::memcpy(buf, "NaN", 3);
        return 3;
    }
    if (std::isinf(n)) {
        if (n > 0) {
            std::memcpy(buf, "Infinity", 8);
            return 8;
        }
        std::memcpy(buf, "-Infinity", 9);
        return 9;
    }
    if (n == 0.0) {
        buf[0] = '0';
        return 1;
    }
    // The shortest round-trip digits, as "[-]d[.ddd]e(+|-)xx".
    char sci[32];
    auto [sciEnd, ec] = std::to_chars(sci, sci + sizeof(sci), n, std::chars_format::scientific);
    (void)ec;
    const char* p = sci;
    size_t len = 0;
    if (*p == '-') {
        buf[len++] = '-';
        ++p;
    }
    char digits[20];
    int k = 0;
    for (; p < sciEnd && *p != 'e'; ++p) {
        if (*p != '.')
            digits[k++] = *p;
    }
    int exp10 = 0;
    std::from_chars(p + 1 + (p[1] == '+' ? 1 : 0), sciEnd, exp10);

    // ECMAScript Number::toString: the value is 0.d1..dk x 10^point.
    const int point = exp10 + 1;
    auto put = [&](char c) { buf[len++] = c; };
    if (k <= point && point <= 21) {
        // Integer: the digits, then zeros ("1000000000").
        for (int i = 0; i < k; ++i) put(digits[i]);
        for (int i = k; i < point; ++i) put('0');
    } else if (0 < point && point <= 21) {
        // Decimal point inside the digits ("3.14").
        for (int i = 0; i < point; ++i) put(digits[i]);
        put('.');
        for (int i = point; i < k; ++i) put(digits[i]);
    } else if (-6 < point && point <= 0) {
        // Leading zeros after the point ("0.000001").
        put('0');
        put('.');
        for (int i = point; i < 0; ++i) put('0');
        for (int i = 0; i < k; ++i) put(digits[i]);
    } else {
        // Exponent form ("1e+21", "1.5e-7").
        put(digits[0]);
        if (k > 1) {
            put('.');
            for (int i = 1; i < k; ++i) put(digits[i]);
        }
        put('e');
        const int e = point - 1;
        put(e < 0 ? '-' : '+');
        auto [expEnd, ec2] = std::to_chars(buf + len, buf + 32, e < 0 ? -e : e);
        (void)ec2;
        len = static_cast<size_t>(expEnd - buf);
    }
    return len;
}

/// Returns the text that `formatFloatShortest` writes for `n`, as a String that `makeUtf8LeafFromBytes` makes. A GC
/// point.
inline HPointer fromFloat(f64 n) {
    char buf[32];
    size_t len = formatFloatShortest(n, buf);
    return makeUtf8LeafFromBytes(reinterpret_cast<const u8*>(buf), static_cast<u32>(len));
}

/// Returns the String of the one Char `c`: what `makeUtf8LeafFromBytes` gives for the byte if `c` is below 0x80 and
/// UTF-8 Strings are enabled, and otherwise a UTF-16 String of the units that `encodeCodePoint` writes. A GC point.
inline HPointer fromChar(u32 c) {
    if (c < 0x80 && Allocator::instance().getConfig().utf8_strings_enabled) {
        u8 b = static_cast<u8>(c);
        return makeUtf8LeafFromBytes(&b, 1);
    }
    u16 buf[2];
    u32 n = encodeCodePoint(c, buf);
    return alloc::allocString(buf, n);
}

/// Returns the units of the Char `c` followed by those of `str`, copied into a new String. If `str` is null, returns
/// `fromChar(c)`.
///
/// The result is a UTF-8 form if `c` is below 0x80, `str` is a UTF-8 form and UTF-8 Strings are enabled, and
/// otherwise a UTF-16 String. A GC point.
inline HPointer cons(u32 c, void* str) {
    if (!str) return fromChar(c);
    u32 len = rawLen(str);
    u16 units[2];
    u32 n = encodeCodePoint(c, units);
    size_t total_len = static_cast<size_t>(len) + n;

    auto& allocator = Allocator::instance();

    // The result's hash state is composed first, while `str` is still good.
    u32 raw = 0;
    u64 hashed = 0;
    const BuildHashConfig& hc = buildHashConfig();
    if (hc.compose && total_len >= kStringHashSlotMinUnits) {
        ComposeCheck cc;
        cc.add(str, hc);
        if (cc.ok(hc)) {
            BuildHashing bh(hc);
            raw = composeRaw(crc32c::update16(crc32c::kEmpty, units, n), partRaw(str, bh), len);
            hashed = bh.hashed + n;
        }
    }

    if (c < 0x80 && isUtf8(str) && allocator.getConfig().utf8_strings_enabled) {
        HPointer srcHp = allocator.wrap(str);
        AsciiOut out;
        { Elm::StackRootGuard guard(&srcHp); out = allocAsciiOut(total_len); }
        out.dst[0] = static_cast<u8>(c);
        auto pr = utf8Bytes(Allocator::resolveFast(srcHp));
        std::memcpy(out.dst + 1, pr.first, pr.second);
        return giveBuiltHash(finishAsciiOut(out), raw, kBuildCons, hashed);
    }

    HPointer srcHp = allocator.wrap(str);
    alloc::BlankString out;
    {
        Elm::StackRootGuard guard(&srcHp);
        out = alloc::allocStringBlank(total_len);
    }
    for (u32 k = 0; k < n; ++k) out.chars[k] = units[k];
    if (len > 0) copyInto(Allocator::resolveFast(srcHp), out.chars + n);
    return giveBuiltHash(out.hp, raw, kBuildCons, hashed);
}

/// Returns `Just ( c, rest )`, where `c` is the first code point of `str` and `rest` is the String of the units after
/// it, or `Nothing` if `str` is null or empty.
///
/// Unless `str` is a rope, `rest` shares the units, however few they are: it is a slice of a flat UTF-16 form or of
/// the base of a slice, or a UTF-8 view. So taking `str` apart one Char at a time does not copy the remainder at each
/// step. For a rope, `rest` is what `slice` gives. If nothing is left, it is the Empty constant. A GC point unless
/// the result is `Nothing`.
HPointer uncons(void* str);

/// Returns the first code point of `str`, or -1 if `str` is null or empty. With `unconsRest`, it serves compiled code
/// that needs the parts of what `uncons` gives, but not the `Maybe` and the tuple.
int32_t unconsChar(void* str);
/// Returns the `rest` that `uncons` gives for `str`, or the Empty constant if `str` is null or empty. A GC point.
HPointer unconsRest(void* str);

// ============================================================================
// Higher-Order Operations
// ============================================================================

/// A function from a code point to an Elm value. Nothing in this component uses it.
using CharMapper = Unboxable (*)(u32);

/// A function from the code point of a Char to the code point that replaces it. `map` calls it once for each code
/// point, in order, while it reads only a copy of the String, so it may run a GC point.
using CharToCharMapper = u32 (*)(u32);

/// Returns a new UTF-16 String of the code points that `mapFunc` gives for those of `str`, in order, or the Empty
/// constant if `str` is null or empty. The result is UTF-16 even if it is all ASCII. A GC point.
HPointer map(CharToCharMapper mapFunc, void* str);

/// A test of the code point of one Char. It must not run a GC point, because the functions here that take one do not
/// root the String while they call it.
using CharPredicate = bool (*)(u32);

/// Returns the code points of `str` for which `pred` is true, in order, or the Empty constant if there are none or
/// `str` is null or empty.
///
/// If `pred` keeps everything, `str` itself is returned if it is a flat UTF-16 form, or a UTF-8 form with UTF-8
/// Strings enabled. Otherwise the result is a new String: a UTF-8 form from a UTF-8 form if UTF-8 Strings are
/// enabled, and otherwise a UTF-16 String.
///
/// For a UTF-8 form, `pred` may be called twice for each byte, first to count what is kept. It must give the same
/// answers the second time: if it kept more, they would be written outside the String. A GC point.
HPointer filter(CharPredicate pred, void* str);

/// A step of a fold: takes the code point of one Char and the accumulator, and returns the new accumulator.
///
/// It may run a GC point, since the folds read only a copy of the String. A fold hands the accumulator straight from
/// one call to the next, so it need not be rooted between them, but inside a call the function must root it as it
/// would any argument.
using CharFolder = Unboxable (*)(u32, Unboxable);

/// Returns `acc` passed through `fold` with each code point of `str`, from first to last. A null `str` gives `acc`
/// itself.
///
/// `str` is copied into C++ memory before the first call of `fold`. Nothing here allocates on the Elm heap, but this
/// is a GC point if `fold` is one.
Unboxable foldl(CharFolder fold, Unboxable acc, void* str);

/// Returns `acc` passed through `fold` with each code point of `str`, from last to first. In all else it is as
/// `foldl`.
Unboxable foldr(CharFolder fold, Unboxable acc, void* str);

/// Returns whether `pred` is true for every code point of `str`, which it is for null. Stops at the first that fails.
/// Each unit of a rope costs a walk down it, as for `charAt`.
inline bool all(CharPredicate pred, void* str) {
    if (!str) return true;
    size_t len = rawLen(str);
    for (size_t i = 0; i < len;) {
        if (!pred(codePointAt(str, len, i))) return false;
    }
    return true;
}

/// Returns whether `pred` is true for some code point of `str`, which it is not for null. Stops at the first that
/// passes. Each unit of a rope costs a walk down it, as for `charAt`.
inline bool any(CharPredicate pred, void* str) {
    if (!str) return false;
    size_t len = rawLen(str);
    for (size_t i = 0; i < len;) {
        if (pred(codePointAt(str, len, i))) return true;
    }
    return false;
}

// ============================================================================
// Utilities
// ============================================================================

inline std::u16string toStdU16String(void* str) {
    if (!str) return {};
    Header* hdr = static_cast<Header*>(str);
    if (hdr->tag == Tag_String) {
        ElmString* s = static_cast<ElmString*>(str);
        return std::u16string(reinterpret_cast<const char16_t*>(s->chars), s->header.size);
    }
    if (hdr->tag == Tag_LargeStringHeader) {
        LargeStringHeader* h = static_cast<LargeStringHeader*>(str);
        return std::u16string(reinterpret_cast<const char16_t*>(largeStringChars(h)),
                              h->header.size);
    }
    if (hdr->tag == Tag_StringSlice) {
        ElmStringSlice* slc = static_cast<ElmStringSlice*>(str);
        u32 len = slc->header.size;
        u32 offset = slc->offset;
        void* base = Allocator::resolveFast(slc->base);
        return std::u16string(reinterpret_cast<const char16_t*>(flatStringChars(base) + offset), len);
    }
    if (hdr->tag == Tag_StringUtf8View || hdr->tag == Tag_StringUtf8Leaf) {
        auto pr = utf8Bytes(str);
        GC_STATS_UTF8_WIDEN(pr.second);
        std::u16string out(pr.second, u'\0');
        if (pr.second > 0)
            Utf8::widenAscii(pr.first, pr.second, reinterpret_cast<u16*>(out.data()));
        return out;
    }
    // A rope: the walk of `forEachSegmentEx`, written out.
    std::u16string out;
    out.resize(hdr->size);
    char16_t* dst = reinterpret_cast<char16_t*>(out.data());

    std::vector<void*> stack;
    stack.reserve(ropeWalkReserve(str));
    stack.push_back(str);
    while (!stack.empty()) {
        void* top = stack.back();
        stack.pop_back();
        Header* h = static_cast<Header*>(top);
        if (h->tag == Tag_String) {
            ElmString* s = static_cast<ElmString*>(top);
            std::memcpy(dst, s->chars, s->header.size * sizeof(u16));
            dst += s->header.size;
        } else if (h->tag == Tag_LargeStringHeader) {
            LargeStringHeader* lh = static_cast<LargeStringHeader*>(top);
            std::memcpy(dst, largeStringChars(lh), lh->header.size * sizeof(u16));
            dst += lh->header.size;
        } else if (h->tag == Tag_StringSlice) {
            ElmStringSlice* slc = static_cast<ElmStringSlice*>(top);
            void* base = Allocator::resolveFast(slc->base);
            std::memcpy(dst, flatStringChars(base) + slc->offset, slc->header.size * sizeof(u16));
            dst += slc->header.size;
        } else if (h->tag == Tag_StringUtf8View || h->tag == Tag_StringUtf8Leaf) {
            auto pr = utf8Bytes(top);
            GC_STATS_UTF8_WIDEN_SITE(UTF8_WIDEN_ROPE_CHILD, pr.second);
            for (u32 k = 0; k < pr.second; ++k)
                dst[k] = static_cast<char16_t>(pr.first[k]);
            dst += pr.second;
        } else if (h->tag == Tag_StringRope) {
            ElmStringRope* r = static_cast<ElmStringRope*>(top);
            void* rightObj = Allocator::resolveFast(r->right);
            void* leftObj = Allocator::resolveFast(r->left);
            stack.push_back(rightObj);
            stack.push_back(leftObj);
        }
    }
    return out;
}

/// Returns the text of `str` encoded as UTF-8, empty for null.
///
/// A valid surrogate pair becomes one sequence of four bytes. A lone surrogate becomes the three-byte sequence of its
/// unit value, which is not valid UTF-8.
std::string toStdString(void* str);

/// One segment of a String, as `forEachSegmentEx` gives it, in a form that can be kept, so that the segments of two
/// Strings can be walked side by side.
///
/// It does not own the units. `p` is stale after the next GC point, or, if it is into a large body, stays good while
/// that String or Bytes is reachable.
struct SegView {
    const void* p;   ///< The first unit, a `u16` if `isU16` and otherwise a byte.
    u32 len;         ///< In units.
    bool isU16;
};

/// Appends the segments of `str`, in order, to `out`. Nothing for null. They stay good only as long as `SegView`
/// says.
inline void collectSegs(void* str, std::vector<SegView>& out) {
    forEachSegmentEx(
        str,
        [&](const u16* p, u32 n) { out.push_back(SegView{p, n, true}); },
        [&](const u8* p, u32 n) { out.push_back(SegView{p, n, false}); });
}

/// Returns unit `i` of the segment `s`. `i` must be less than `s.len`.
inline u16 segElemAt(const SegView& s, u32 i) {
    return s.isU16 ? static_cast<const u16*>(s.p)[i]
                   : static_cast<u16>(static_cast<const u8*>(s.p)[i]);
}

// `equalSlow` and `compareSlow` handle the pairs of forms that `equal` and `compare` do not handle inline. They are out
// of line and marked cold so that their larger frames stay out of the code of each caller.

/// Returns whether `a` and `b` hold the same units, whatever their forms. Neither may be null, and they must have the
/// same length.
[[gnu::noinline, gnu::cold]] bool equalSlow(void* a, void* b);
/// Returns what `compare` returns for `a` and `b`, whatever their forms. Neither may be null.
[[gnu::noinline, gnu::cold]] int compareSlow(void* a, void* b);

/// Returns whether `a` and `b` hold the same units, whatever their forms. Null equals only null.
///
/// Two Strings of the same length, at least `kStringHashSlotMinUnits`, whose hash slots are both filled and differ
/// are unequal, and no unit is read: the state in a slot depends only on the units. No hash is computed for this.
inline bool equal(void* a, void* b) {
    if (!a || !b) return a == b;
    Header* ha = static_cast<Header*>(a);
    Header* hb = static_cast<Header*>(b);
    if (ha->size != hb->size) return false;
    if (ha->size >= kStringHashSlotMinUnits) {
        const u32 sa = loadStringHashSlot(a);
        const u32 sb = loadStringHashSlot(b);
        if (sa != 0 && sb != 0 && sa != sb) return false;
    }

    if (ha->tag == Tag_String && hb->tag == Tag_String) {
        ElmString* sa = static_cast<ElmString*>(a);
        ElmString* sb = static_cast<ElmString*>(b);
        return std::memcmp(sa->chars, sb->chars, ha->size * sizeof(u16)) == 0;
    }

    if (isUtf8(a) && isUtf8(b)) {
        auto pa = utf8Bytes(a);
        auto pb = utf8Bytes(b);
        return pa.second == pb.second &&
               std::memcmp(pa.first, pb.first, pa.second) == 0;
    }

    return equalSlow(a, b);
}

/// Returns a number that is negative, zero or positive as `a` orders before, the same as or after `b`. Only the sign
/// means anything.
///
/// Strings order by their UTF-16 units, compared from the first as unsigned numbers. A String orders before any
/// longer String that it begins. Null orders before every String that is not null, and equals null. When one String
/// begins the other, the lengths are subtracted as signed 32-bit numbers. The sign is right if both are below 2^31,
/// and may be wrong if they are not.
inline int compare(void* a, void* b) {
    if (!a && !b) return 0;
    if (!a) return -1;
    if (!b) return 1;
    Header* ha = static_cast<Header*>(a);
    Header* hb = static_cast<Header*>(b);
    Tag ta = static_cast<Tag>(ha->tag);
    Tag tb = static_cast<Tag>(hb->tag);
    bool u8a = (ta == Tag_StringUtf8Leaf) | (ta == Tag_StringUtf8View);
    bool u8b = (tb == Tag_StringUtf8Leaf) | (tb == Tag_StringUtf8View);

    // Both UTF-8: bytes below 0x80 order as their units do, so memcmp gives the right sign.
    if (__builtin_expect(u8a & u8b, 1)) {
        const u8* pa;
        u32 la;
        const u8* pb;
        u32 lb;
        if (ta == Tag_StringUtf8Leaf) {
            pa = static_cast<ElmStringUtf8Leaf*>(a)->bytes;
            la = ha->size;
        } else {
            auto p = utf8Bytes(a);
            pa = p.first;
            la = p.second;
        }
        if (tb == Tag_StringUtf8Leaf) {
            pb = static_cast<ElmStringUtf8Leaf*>(b)->bytes;
            lb = hb->size;
        } else {
            auto p = utf8Bytes(b);
            pb = p.first;
            lb = p.second;
        }
        u32 m = la < lb ? la : lb;
        int c = std::memcmp(pa, pb, m);
        if (c != 0) return c;
        return static_cast<int>(la) - static_cast<int>(lb);
    }

    if (ta == Tag_String && tb == Tag_String) {
        const u16* pa = static_cast<ElmString*>(a)->chars;
        const u16* pb = static_cast<ElmString*>(b)->chars;
        u32 m = ha->size < hb->size ? ha->size : hb->size;
        for (u32 i = 0; i < m; ++i) {
            if (pa[i] != pb[i]) return static_cast<int>(pa[i]) - static_cast<int>(pb[i]);
        }
        return static_cast<int>(ha->size) - static_cast<int>(hb->size);
    }

    return compareSlow(a, b);
}

} // namespace StringOps
} // namespace Elm

#endif // ECO_STRING_OPS_H
