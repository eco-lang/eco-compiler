// C++ code that works with Elm's `Bytes` would otherwise have to deal with each way that the heap holds such a
// value. This component gives it operations that take any of them: building a Bytes value, reading numbers and text
// out of one, joining and cutting them, and converting them to and from lists, Base64 and hexadecimal.
//
// A Bytes value is an immutable sequence of bytes. As a heap object it has one of three forms: a `ByteBuffer`,
// which holds its bytes itself; a *large* value, a `LargeByteHeader` whose bytes are in a separate body that no
// collection moves; and a *slice*, an `ElmByteBufferSlice`, which names a range of the bytes of a value of one of
// the other two forms. The empty Bytes is not an object. It is the Empty constant that `alloc::emptyBytes` returns.
//
// A `void*` parameter for a Bytes value takes the address of an object of any form, or null for the empty Bytes, as
// `alloc::resolveBytesOrNull` gives it. One for a String takes the address of any form of String, or null for the
// empty String. Nothing checks that the object has the right type. Offsets and indexes count bytes from 0. A decoder
// in `BytesOps` returns an Elm `Maybe`, which is `Nothing` if the input or the offset is not accepted.
//
// A *GC point* is a call that may run a collection, which may move or free objects. `HeapHelpers.hpp` gives the
// rules for code that calls one. For the functions here they mean this:
//
// - A function in `BytesOps` that returns an `HPointer` is a GC point, except when the result is an embedded
//   constant, such as the empty Bytes or `Nothing`, or is one of the arguments itself. The functions that return
//   anything else never collect.
//
// - An argument must be current, as that file defines it: an `HPointer` or an address that a GC point may have made
//   stale must be read again from a root, or resolved again, before it is passed. The caller need not root a Bytes
//   value, String or list for the sake of a call to a function in `BytesOps`, because the function copies or roots
//   what it needs of it before it allocates. `fromData`, which takes the address of plain bytes, reads them after it
//   allocates.
//
// - That does not correct the caller's own variables. After a GC point, any raw heap address that the caller holds
//   may be stale, the arguments included, and so may any `HPointer` that it has not rooted, unless it is an embedded
//   constant. The result is not rooted either.
//
// Where a comment says that a list or a `Just` holds a *raw* Int or Float, the number itself is in the slot, marked
// with its kind, and not in a heap object of its own.
//
// A Bytes value has at most `UINT32_MAX` bytes. Making a longer one aborts the process, except where a comment says
// that the length is not checked. The functions that allocate use the calling thread's heap, so that thread must have
// one.

#ifndef ECO_BYTES_OPS_H
#define ECO_BYTES_OPS_H

#include "Allocator.hpp"
#include "HeapHelpers.hpp"
#include <bit>
#include <cstring>
#include <vector>

// The encoders and decoders copy numbers in the host's byte order and swap them only for `Endianness::BE`.
static_assert(std::endian::native == std::endian::little,
              "Eco assumes a little-endian host (Bytes swaps, HPointer layout)");

namespace Elm {
namespace BytesOps {

// ============================================================================
// Endianness
// ============================================================================

/// The order in which the bytes of a multi-byte number are laid out. A one-byte number has only one order, and its
/// encoders and decoders ignore this.
enum class Endianness {
    LE,  ///< Least significant byte first.
    BE   ///< Most significant byte first.
};

// ============================================================================
// Width
// ============================================================================

/// How many bytes an encoded integer occupies. The value of each enumerator is that number of bytes, and the
/// integer encoders and decoders use it as one, so it must not be changed. They do not check that a `Width` is one
/// of these three.
enum class Width {
    W8   = 1,
    W16  = 2,
    W32  = 4,
};

// ============================================================================
// Creation
// ============================================================================

/// Returns the empty Bytes, which is the Empty constant. Never collects.
inline HPointer empty() {
    return alloc::allocByteBuffer(nullptr, 0);
}

/// Returns a new Bytes value with one byte for each element of the Elm list `list`, in order, or the empty Bytes if
/// the list is empty.
///
/// The elements must be raw Ints, which is not checked. Each byte is the low 8 bits of its element, so a value
/// outside 0 to 255 wraps. Nor is the length checked: a list of more than `UINT32_MAX` elements gives a value with
/// a wrong length. A GC point unless the list is empty.
HPointer fromList(HPointer list);

/// Returns a new Bytes value holding a copy of the `length` bytes at `data`, or the empty Bytes if `length` is 0. A
/// GC point unless `length` is 0.
///
/// The bytes are read after the last collection that the allocation can run, so `data` must not point into the
/// collected heap, unless it points into a large body whose String or Bytes a root keeps alive. It must not be null
/// unless `length` is 0, which is not checked.
inline HPointer fromData(const u8* data, size_t length) {
    return alloc::allocByteBuffer(data, length);
}

/// Returns a new Bytes value holding a copy of the bytes of `vec`, or the empty Bytes if it is empty. A GC point
/// unless `vec` is empty.
inline HPointer fromVector(const std::vector<u8>& vec) {
    return alloc::allocByteBuffer(vec.data(), vec.size());
}

/// Returns the UTF-8 encoding of the String `str`, exactly as `encodeUtf8` does.
HPointer fromString(void* str);

// ============================================================================
// Access
// ============================================================================

/// Returns the number of bytes in `buf`.
inline i64 length(void* buf) {
    return static_cast<i64>(alloc::byteBufferLength(buf));
}

/// Returns the byte of `buf` at `index`, from 0 to 255, or -1 if `index` is negative or not below the length.
inline i64 getAt(void* buf, i64 index) {
    auto v = alloc::byteBufferView(buf);
    if (index < 0 || static_cast<size_t>(index) >= v.length) {
        return -1;
    }
    return static_cast<i64>(v.data[index]);
}

/// Returns the bytes of `buf` from `start` up to but not including `end`.
///
/// Each bound is first clamped to between 0 and the length of `buf`. A negative bound therefore means 0, not a
/// count from the end. If `start` is then not below `end`, the result is the empty Bytes. Otherwise this is a GC
/// point, and the result is what `alloc::makeByteBufferSlice` gives: a copy of a range shorter than
/// `alloc::MAKE_BYTEBUFFER_SLICE_MIN_LEN` bytes, and a slice for any other, even the whole of `buf`. A slice shares
/// the bytes of `buf`, or those of its base if `buf` is itself a slice, and keeps all of that value alive.
inline HPointer slice(void* buf, i64 start, i64 end) {
    auto& allocator = Allocator::instance();
    size_t buf_len = alloc::byteBufferLength(buf);
    i64 len = static_cast<i64>(buf_len);

    start = std::max(i64(0), std::min(start, len));
    end = std::max(i64(0), std::min(end, len));
    if (start >= end) return empty();

    u32 slice_len = static_cast<u32>(end - start);
    HPointer baseHP = allocator.wrap(buf);
    return alloc::makeByteBufferSlice(baseHP, static_cast<u32>(start), slice_len);
}

// ============================================================================
// Integers
// ============================================================================

/// Returns a new Bytes value of `width` bytes holding the low `width` bytes of `value`, in the order that `endian`
/// gives. The higher bytes of `value` are dropped. A GC point.
inline HPointer encodeUnsignedInt(u64 value, Width width, Endianness endian) {
    size_t w = static_cast<size_t>(width);
    u8 bytes[4];

    // The value is copied out in host order and swapped only for BE, which relies on the `static_assert` above.
    switch (width) {
        case Width::W8: {
            bytes[0] = static_cast<u8>(value & 0xFF);
            break;
        }
        case Width::W16: {
            u16 v16 = static_cast<u16>(value);
            if (endian == Endianness::BE) v16 = __builtin_bswap16(v16);
            std::memcpy(bytes, &v16, 2);
            break;
        }
        case Width::W32: {
            u32 v32 = static_cast<u32>(value);
            if (endian == Endianness::BE) v32 = __builtin_bswap32(v32);
            std::memcpy(bytes, &v32, 4);
            break;
        }
    }

    return alloc::allocByteBuffer(bytes, w);
}

/// Returns a new Bytes value of `width` bytes holding the low `width` bytes of the two's complement form of
/// `value`, as `encodeUnsignedInt` does. A GC point.
inline HPointer encodeSignedInt(i64 value, Width width, Endianness endian) {
    return encodeUnsignedInt(static_cast<u64>(value), width, endian);
}

/// Returns `Just` the unsigned integer in the `width` bytes of `buf` that start at `offset`, read in the order that
/// `endian` gives, or `Nothing` if `offset` is negative or those bytes do not all lie in `buf`. The `Just` holds a
/// raw Int. A GC point unless the result is `Nothing`.
inline HPointer decodeUnsignedInt(void* buf, i64 offset, Width width, Endianness endian) {
    auto v = alloc::byteBufferView(buf);
    size_t w = static_cast<size_t>(width);
    size_t off = static_cast<size_t>(offset);

    if (offset < 0 || off + w > v.length) {
        return alloc::nothing();
    }

    u64 value = 0;
    switch (width) {
        case Width::W8: {
            value = v.data[off];
            break;
        }
        case Width::W16: {
            u16 v16;
            std::memcpy(&v16, v.data + off, 2);
            if (endian == Endianness::BE) v16 = __builtin_bswap16(v16);
            value = v16;
            break;
        }
        case Width::W32: {
            u32 v32;
            std::memcpy(&v32, v.data + off, 4);
            if (endian == Endianness::BE) v32 = __builtin_bswap32(v32);
            value = v32;
            break;
        }
    }

    return alloc::just(alloc::unboxedInt(static_cast<i64>(value)), false);
}

/// Returns `Just` the two's complement integer in the `width` bytes of `buf` that start at `offset`, read in the
/// order that `endian` gives and sign-extended, or `Nothing` if `offset` is negative or those bytes do not all lie
/// in `buf`. The `Just` holds a raw Int. A GC point unless the result is `Nothing`.
inline HPointer decodeSignedInt(void* buf, i64 offset, Width width, Endianness endian) {
    auto v = alloc::byteBufferView(buf);
    size_t w = static_cast<size_t>(width);
    size_t off = static_cast<size_t>(offset);

    if (offset < 0 || off + w > v.length) {
        return alloc::nothing();
    }

    i64 signed_value;
    switch (width) {
        case Width::W8:
            signed_value = static_cast<int8_t>(v.data[off]);
            break;
        case Width::W16: {
            u16 v16;
            std::memcpy(&v16, v.data + off, 2);
            if (endian == Endianness::BE) v16 = __builtin_bswap16(v16);
            signed_value = static_cast<int16_t>(v16);
            break;
        }
        case Width::W32: {
            u32 v32;
            std::memcpy(&v32, v.data + off, 4);
            if (endian == Endianness::BE) v32 = __builtin_bswap32(v32);
            signed_value = static_cast<int32_t>(v32);
            break;
        }
    }

    return alloc::just(alloc::unboxedInt(signed_value), false);
}

// ============================================================================
// Floats
// ============================================================================

/// Returns a new Bytes value of 4 bytes holding `value`, converted to a 32-bit IEEE 754 float, in the order that
/// `endian` gives. The conversion may lose precision. A GC point.
inline HPointer encodeFloat32(f64 value, Endianness endian) {
    float f = static_cast<float>(value);
    u32 bits;
    std::memcpy(&bits, &f, 4);
    if (endian == Endianness::BE) bits = __builtin_bswap32(bits);
    u8 bytes[4];
    std::memcpy(bytes, &bits, 4);
    return alloc::allocByteBuffer(bytes, 4);
}

/// Returns a new Bytes value of 8 bytes holding `value` as a 64-bit IEEE 754 float, in the order that `endian`
/// gives. A GC point.
inline HPointer encodeFloat64(f64 value, Endianness endian) {
    u64 bits;
    std::memcpy(&bits, &value, 8);
    if (endian == Endianness::BE) bits = __builtin_bswap64(bits);
    u8 bytes[8];
    std::memcpy(bytes, &bits, 8);
    return alloc::allocByteBuffer(bytes, 8);
}

/// Returns `Just` the 32-bit IEEE 754 float in the 4 bytes of `buf` that start at `offset`, read in the order that
/// `endian` gives and widened to 64 bits, or `Nothing` if `offset` is negative or those bytes do not all lie in
/// `buf`. The `Just` holds a raw Float. A GC point unless the result is `Nothing`.
inline HPointer decodeFloat32(void* buf, i64 offset, Endianness endian) {
    auto v = alloc::byteBufferView(buf);
    size_t off = static_cast<size_t>(offset);

    if (offset < 0 || off + 4 > v.length) {
        return alloc::nothing();
    }

    u32 bits;
    std::memcpy(&bits, v.data + off, 4);
    if (endian == Endianness::BE) bits = __builtin_bswap32(bits);
    float f;
    std::memcpy(&f, &bits, 4);

    return alloc::justKind(alloc::unboxedFloat(static_cast<f64>(f)), 2);
}

/// Returns `Just` the 64-bit IEEE 754 float in the 8 bytes of `buf` that start at `offset`, read in the order that
/// `endian` gives, or `Nothing` if `offset` is negative or those bytes do not all lie in `buf`. The `Just` holds a
/// raw Float. A GC point unless the result is `Nothing`.
inline HPointer decodeFloat64(void* buf, i64 offset, Endianness endian) {
    auto v = alloc::byteBufferView(buf);
    size_t off = static_cast<size_t>(offset);

    if (offset < 0 || off + 8 > v.length) {
        return alloc::nothing();
    }

    u64 bits;
    std::memcpy(&bits, v.data + off, 8);
    if (endian == Endianness::BE) bits = __builtin_bswap64(bits);
    f64 d;
    std::memcpy(&d, &bits, 8);

    return alloc::justKind(alloc::unboxedFloat(d), 2);
}

// ============================================================================
// String Conversion
// ============================================================================

/// Returns `Just` the String that the UTF-8 bytes of `buf` encode, or `Nothing` if they do not pass the check
/// described here. Empty input gives `Just` the empty String. Any other String is in UTF-16, even if it is all
/// ASCII. A GC point unless the result is `Nothing`.
///
/// The check is only of the shape of each sequence: a lead byte of the form 0xxxxxxx, 110xxxxx, 1110xxxx or 11110xxx,
/// then 0, 1, 2 or 3 continuation bytes of the form 10xxxxxx, all before the end. `decodeUtf8Bytes` is the strict
/// decoder. Here overlong forms, encoded surrogates and values above 0x10FFFF pass. Some of these give a String that
/// is not sound:
///
/// - A value above 0x10FFFF gives two units that are not a valid surrogate pair.
///
/// - A four-byte sequence is always counted as two units, but an overlong one, whose value is at most 0xFFFF,
///   writes only one. For each such sequence the String is one unit too long, and has one more unit at its end whose
///   contents are undefined.
HPointer decodeUtf8(void* buf);

/// Returns a new Bytes value holding the UTF-8 encoding of the String `str`, or the empty Bytes if `str` is empty.
/// A GC point unless `str` is empty.
///
/// A high surrogate followed by a low one is encoded as the code point that the pair stands for. Any other
/// surrogate is encoded on its own as a three-byte sequence, which is not well-formed UTF-8.
HPointer encodeUtf8(void* str);

// ============================================================================
// List Conversion
// ============================================================================

/// Returns an Elm list of the bytes of `buf`, in order, each a raw Int from 0 to 255. Every element is a separate
/// list cell, and so a separate allocation. A GC point unless `buf` is empty.
HPointer toList(void* buf);

// ============================================================================
// Concatenation
// ============================================================================

/// Returns the bytes of `a` followed by those of `b`.
///
/// If either is empty the result is the other one itself, not a copy, and nothing collects. Otherwise the result is
/// a new value holding a copy of both, never a slice, and this is a GC point.
inline HPointer append(void* a, void* b) {
    auto& allocator = Allocator::instance();
    size_t len_a = alloc::byteBufferLength(a);
    size_t len_b = alloc::byteBufferLength(b);

    // `wrap` must not be given null, which stands for the empty Bytes here.
    if (len_a == 0) return b ? allocator.wrap(b) : alloc::emptyBytes();
    if (len_b == 0) return allocator.wrap(a);

    size_t total_len = len_a + len_b;

    HPointer aHP = allocator.wrap(a);
    HPointer bHP = allocator.wrap(b);

    alloc::BlankByteBuffer dst;
    {
        HPointer roots[2] = { aHP, bHP };
        StackRootRangeGuard guard(roots, 2, 0x3);
        dst = alloc::allocByteBufferBlank(total_len);
        aHP = roots[0];
        bHP = roots[1];
    }

    // Nothing from here on collects, so `dst.bytes` and both views stay good, and the new value is written in full
    // before the next GC point, as `BlankByteBuffer` requires.
    auto va = alloc::byteBufferView(Allocator::resolveFast(aHP));
    auto vb = alloc::byteBufferView(Allocator::resolveFast(bHP));
    std::memcpy(dst.bytes, va.data, len_a);
    std::memcpy(dst.bytes + len_a, vb.data, len_b);
    return dst.hp;
}

/// Returns the bytes of all the Bytes values in the Elm list `bufferList`, joined in order, or the empty Bytes if
/// there are none. Any other result is a new value holding a copy, even if only one element has bytes.
///
/// Each element must be a Bytes value, which is not checked. A GC point unless the result is the empty Bytes.
HPointer concat(HPointer bufferList);

// ============================================================================
// Utilities
// ============================================================================

/// Returns a copy of the bytes of `buf`. The copy is in C++ memory, so it stays good across collections.
inline std::vector<u8> toVector(void* buf) {
    auto v = alloc::byteBufferView(buf);
    return std::vector<u8>(v.data, v.data + v.length);
}

/// Returns whether `a` and `b` hold the same bytes, whatever their forms.
inline bool equal(void* a, void* b) {
    auto va = alloc::byteBufferView(a);
    auto vb = alloc::byteBufferView(b);
    if (va.length != vb.length) return false;
    return std::memcmp(va.data, vb.data, va.length) == 0;
}

/// Returns a 32-bit hash of the bytes of `buf`, which does not depend on its form. The hash starts at 0, and for
/// each byte in turn it is multiplied by 31 and the byte is added, modulo 2^32.
inline u32 hash(void* buf) {
    auto v = alloc::byteBufferView(buf);
    u32 h = 0;
    for (size_t i = 0; i < v.length; ++i) {
        h = h * 31 + v.data[i];
    }
    return h;
}

// ============================================================================
// Base64
// ============================================================================

/// Returns the bytes of `buf` as a String in Base64, with the alphabet `A`-`Z`, `a`-`z`, `0`-`9`, `+`, `/` and with
/// `=` as padding, or the empty String if `buf` is empty. Any other result is in UTF-16. A GC point unless `buf` is
/// empty.
///
/// The String must have at most `UINT32_MAX` units, which limits `buf` to just under 3 GiB. Nothing checks this,
/// and a longer `buf` gives a String with a wrong length.
HPointer toBase64(void* buf);

/// Returns `Just` the bytes that the Base64 String `str` encodes, or `Nothing` if it does not pass the check
/// described here. An empty `str` gives `Just` the empty Bytes. A GC point unless the result is `Nothing`.
///
/// The length of `str` must be a multiple of 4, each unit must be from the alphabet that `toBase64` uses or `=`,
/// and neither of the first two units of a group of 4 may be `=`. The check goes no further: `=` is accepted in the
/// last two places of any group, not only of the last one, and the bits left over by padding need not be zero. A
/// group whose third unit is `=` and whose fourth is not gives two bytes, the second made from the fourth unit
/// alone.
HPointer fromBase64(void* str);

// ============================================================================
// Hexadecimal
// ============================================================================

/// Returns the bytes of `buf` as a String of lowercase hexadecimal digits, two for each byte with the high digit
/// first, or the empty String if `buf` is empty. Any other result is in UTF-16. A GC point unless `buf` is empty.
///
/// The String must have at most `UINT32_MAX` units, which limits `buf` to just under 2 GiB. Nothing checks this,
/// and a longer `buf` gives a String with a wrong length.
HPointer toHex(void* buf);

/// Returns `Just` the bytes that the hexadecimal String `str` encodes, two digits for each byte with the high digit
/// first, or `Nothing` if it has an odd number of units or a unit that is not a hexadecimal digit. The digits may
/// be in upper or lower case. An empty `str` gives `Just` the empty Bytes. A GC point unless the result is
/// `Nothing`.
HPointer fromHex(void* str);

} // namespace BytesOps

/// Decodes the `length` bytes at `offset` in the Bytes value `bytes` as UTF-8. Stores the String in `out` and
/// returns true, or returns false and leaves `out` alone if they are not valid UTF-8. Defined in
/// ElmBytesRuntime.cpp.
///
/// The check is strict: it refuses truncated and overlong sequences, stray continuation bytes, encoded surrogates
/// and values above 0x10FFFF. The range must lie within `bytes`, which is not checked. If `length` is 0 the String
/// is the empty one, and `bytes` is not looked at.
///
/// If UTF-8 Strings are enabled in the allocator's configuration, text that is all ASCII and has at least
/// `HeapConfig::utf8_view_min_len` bytes becomes a UTF-8 view, which shares the bytes of `bytes` and keeps them
/// alive. If they are enabled, shorter ASCII text is copied by `StringOps::makeUtf8LeafFromBytes`, normally into a
/// UTF-8 leaf with a hash slot. All other text becomes a UTF-16 String.
///
/// A GC point, unless `length` is 0 or the result is false. `bytes` must be current. The caller's own copy may be
/// stale afterwards. `out` is not rooted.
bool decodeUtf8Bytes(HPointer bytes, u32 offset, u32 length, HPointer& out);

} // namespace Elm

#endif // ECO_BYTES_OPS_H
