//===- BytesExports.cpp - C-linkage exports for Bytes module ---------------===//
//
// The compiler can turn many elm/bytes encoders and decoders into code that reads or writes the bytes directly, which
// is called bytes fusion. The rest are ordinary Elm values that must be interpreted when the program runs, and this
// file does that for native programs. It implements the Bytes functions declared in `KernelExports.h`, which states
// their contracts, and the two functions of `allocator/ElmBytesRuntime.h` with which fused code writes the parts of an
// encoder that were not fused.
//
// An encoder is a tree: a value of the Elm type `Bytes.Encode.Encoder`, whose nodes are numbers, Strings, Bytes and
// sequences of encoders. Each node is a Custom object, and its constructor index is an `EncoderTag`. Elm code builds
// nodes with the constructors of that type, and the `write_*` functions here build nodes of the same layout, so both
// are read the same way. Encoding first asks the root for its size in bytes, then allocates one buffer of that size
// and writes the tree into it without allocating on the Elm heap again. The size is found without a walk, because a
// sequence node and a String node hold theirs in field 0.
//
// A decoder is a closure that takes the Bytes and an offset, and returns `Tuple2(newOffset, value)`, the offset first.
// `decode` applies one at offset 0. A read that fails does not return: it throws `Elm::BytesDecodeFailure`, as
// `Bytes.Decode.fail` does, and the nearest enclosing `decode` catches it and returns Nothing. So no Elm code between
// the two has to test for failure.
//
// Endianness arrives in two forms. The `isLE` of a read is a Bool, True for little-endian. The encoder node of a
// multi-byte number holds a value of the Elm type `Endianness`, whose constructor 0 is `LE` and 1 is `BE`.
//
// A pointer into a heap object, such as the `data` of a `ByteBufferView`, may be stale after an allocation on the Elm
// heap, which may move the object. The functions here finish with such a pointer before they allocate, or find it
// again afterwards from a rooted word.
//
//===----------------------------------------------------------------------===//

#include "../KernelExports.h"
#include "../ExportHelpers.hpp"
#include "allocator/BytesOps.hpp"
#include "allocator/StringOps.hpp"
#include "allocator/RootSet.hpp"
#include "allocator/RuntimeExports.h"
#include "platform/Scheduler.hpp"
#include <bit>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

// The reads and writes below copy a number's bytes as the host holds them, and swap them only for big-endian data.
// That is right only on a little-endian host.
static_assert(std::endian::native == std::endian::little,
              "Eco assumes a little-endian host (Bytes swaps, HPointer layout)");

// `allocator/ElmBytesRuntime.h` owns this function and its contract, and declares it with an `HPtr` parameter. Here
// the parameter is the bits of that `HPtr`.
extern "C" uint32_t elm_bytebuffer_len(uint64_t bb);

// These repeat declarations of `allocator/RuntimeExports.h`, which states the contracts. Only
// `eco_apply_closure_typed` is called here.
namespace Elm { struct EvalParamLayout; }
extern "C" HPtr eco_apply_closure_typed(HPtr closure_hptr, int64_t* typed_args,
                                        uint32_t num_args,
                                        const Elm::EvalParamLayout* args_layout);
extern "C" size_t eco_gc_stack_range_point();
extern "C" void   eco_gc_push_stack_range(uint64_t* base, size_t count, uint64_t hpointer_mask);
extern "C" void   eco_gc_restore_stack_range_point(size_t saved);

using namespace Elm;
using namespace Elm::Kernel;

// ============================================================================
// Helpers
// ============================================================================
//
// The `make...` functions here and below return the word of the object they allocate. The word is not rooted.

/// Returns whether `isLE`, the word of a Bool, is True, which asks a read for little-endian order.
static bool isLittleEndian(uint64_t isLE) {
    return Elm::boolValueBits(isLE) != 0;
}

/// Allocates and returns `Tuple2(a, b)` with both fields unboxed Ints.
static uint64_t makeTuple2_ii(int64_t a, int64_t b) {
    Tuple2* t = static_cast<Tuple2*>(
        eco_alloc_with_roots(Tag_Tuple2, sizeof(Tuple2), nullptr, 0, 0));
    // 2-bit kinds: slot 0 Int (01) + slot 1 Int (01) = 0b0101 = 5
    t->header.unboxed = 5;
    t->a.i = a;
    t->b.i = b;
    return Export::encode(Allocator::instance().wrap(t));
}

/// Allocates and returns `Tuple2(a, b)` with `a` an unboxed Int and `b` an unboxed Float.
static uint64_t makeTuple2_if(int64_t a, double b) {
    Tuple2* t = static_cast<Tuple2*>(
        eco_alloc_with_roots(Tag_Tuple2, sizeof(Tuple2), nullptr, 0, 0));
    // 2-bit kinds: slot 0 Int (01) + slot 1 Float (10) = 0b1001 = 9
    t->header.unboxed = 9;
    t->a.i = a;
    t->b.f = b;
    return Export::encode(Allocator::instance().wrap(t));
}

/// Allocates and returns `Tuple2(a, b)` with `a` an unboxed Int and `b` boxed. `b` is rooted across the allocation.
static uint64_t makeTuple2_ip(int64_t a, HPointer b) {
    // The mask 0x2 marks only slot 1, `b`, as an HPointer.
    uint64_t roots[2] = { static_cast<uint64_t>(a), 0 };
    std::memcpy(&roots[1], &b, sizeof(b));
    Tuple2* t = static_cast<Tuple2*>(
        eco_alloc_with_roots(Tag_Tuple2, sizeof(Tuple2), roots, 2, 0x2));
    std::memcpy(&b, &roots[1], sizeof(b));
    t->header.unboxed = 1;  // slot 0 Int (01) + slot 1 boxed (00)
    t->a.i = a;
    t->b.p = b;
    return Export::encode(Allocator::instance().wrap(t));
}

/// Returns a view of the bytes of the Bytes value whose word is `bytes`, whether it is stored flat, large or as a
/// slice. The empty Bytes, an embedded constant, gives a null `data` and a length of 0.
///
/// The view must not be used after an allocation on the Elm heap.
static alloc::ByteBufferView resolveByteBufferView(uint64_t bytes) {
    return alloc::byteBufferView(alloc::resolveBytesOrNull(Export::decode(bytes)));
}

// ============================================================================
// Encoder trees
// ============================================================================

/// The kind of an encoder node, which is its constructor index.
///
/// The values are the positions of the constructors in the declaration of the Elm type `Bytes.Encode.Encoder`. Elm
/// code builds nodes too, so they must stay the same as that declaration. The compiler does not check it.
enum EncoderTag : u16 {
    ENC_I8   = 0,
    ENC_I16  = 1,
    ENC_I32  = 2,
    ENC_U8   = 3,
    ENC_U16  = 4,
    ENC_U32  = 5,
    ENC_F32  = 6,
    ENC_F64  = 7,
    ENC_SEQ  = 8,
    ENC_UTF8 = 9,
    ENC_BYTES = 10,
};

/// Returns whether `endianness`, a value of the Elm type `Endianness`, is `BE`.
///
/// Neither constructor of that type has fields, so the value is not a heap object: its word holds the constructor
/// index, 0 for `LE` and 1 for `BE`.
static bool endiannessHPointerToBool(HPointer endianness) {
    return nullConsTagBits(hpBits(endianness)) == 1;
}

/// Returns the number of bytes that `writeEncoder` writes for the encoder node `c`, or 0 if its constructor index is
/// not an `EncoderTag`. `c` must not be null.
///
/// The tree below `c` is not walked. A sequence node, `Seq Int (List Encoder)`, and a String node, `Utf8 Int String`,
/// hold their size in field 0, which is trusted. Does not allocate.
static size_t encoderSize(Custom* c) {
    switch (c->ctor) {
        case ENC_I8:   return 1;
        case ENC_I16:  return 2;
        case ENC_I32:  return 4;
        case ENC_U8:   return 1;
        case ENC_U16:  return 2;
        case ENC_U32:  return 4;
        case ENC_F32:  return 4;
        case ENC_F64:  return 8;
        case ENC_SEQ:  return static_cast<size_t>(c->values[0].i);
        case ENC_UTF8: return static_cast<size_t>(c->values[0].i);
        case ENC_BYTES: {
            void* bbPtr = alloc::resolveBytesOrNull(c->values[0].p);
            return alloc::byteBufferLength(bbPtr);
        }
        default: return 0;
    }
}

/// Writes the bytes of the encoder tree `encoder` into `buf`, starting at `offset`, and advances `offset` past them. A
/// node whose constructor index is not an `EncoderTag` writes nothing.
///
/// Neither pointer may be null, except that `buf` may be if there is nothing to write. `buf` must have room for
/// `encoderSize(encoder)` bytes from `offset`, which is not checked. A surrogate that is not part of a high-low pair
/// is written as three bytes, which are not valid UTF-8. Calls itself for each element of a sequence, so the depth of
/// the C++ stack grows with the nesting of sequences.
///
/// Does not allocate on the Elm heap, so `buf` and `encoder` may point into it.
static void writeEncoder(Custom* encoder, u8* buf, size_t& offset) {

    // In the node of a multi-byte number, field 0 is the `Endianness` and field 1 the unboxed Int or Float.
    switch (encoder->ctor) {
        case ENC_I8:
        case ENC_U8: {
            buf[offset++] = static_cast<u8>(encoder->values[0].i & 0xFF);
            break;
        }
        case ENC_I16:
        case ENC_U16: {
            bool be = endiannessHPointerToBool(encoder->values[0].p);
            uint16_t val = static_cast<uint16_t>(encoder->values[1].i);
            if (be) val = __builtin_bswap16(val);
            std::memcpy(buf + offset, &val, 2);
            offset += 2;
            break;
        }
        case ENC_I32:
        case ENC_U32: {
            bool be = endiannessHPointerToBool(encoder->values[0].p);
            uint32_t val = static_cast<uint32_t>(encoder->values[1].i);
            if (be) val = __builtin_bswap32(val);
            std::memcpy(buf + offset, &val, 4);
            offset += 4;
            break;
        }
        case ENC_F32: {
            bool be = endiannessHPointerToBool(encoder->values[0].p);
            float val = static_cast<float>(encoder->values[1].f);
            uint32_t bits;
            std::memcpy(&bits, &val, 4);
            if (be) bits = __builtin_bswap32(bits);
            std::memcpy(buf + offset, &bits, 4);
            offset += 4;
            break;
        }
        case ENC_F64: {
            bool be = endiannessHPointerToBool(encoder->values[0].p);
            double val = encoder->values[1].f;
            uint64_t bits;
            std::memcpy(&bits, &val, 8);
            if (be) bits = __builtin_bswap64(bits);
            std::memcpy(buf + offset, &bits, 8);
            offset += 8;
            break;
        }
        case ENC_SEQ: {
            for (alloc::ListCursor l(encoder->values[1].p); !l.done(); l.next()) {
                void* subPtr = Allocator::resolveFast(l.current().p);
                writeEncoder(static_cast<Custom*>(subPtr), buf, offset);
            }
            break;
        }
        case ENC_UTF8: {
            // The empty String is an embedded constant, which must not be resolved.
            if (alloc::isEmptyString(encoder->values[1].p)) {
                break;
            }
            void* strPtr = Allocator::resolveFast(encoder->values[1].p);

            // A String stored as UTF-8 holds only ASCII, so its bytes are already the encoding.
            if (Elm::StringOps::isUtf8(strPtr)) {
                auto pr = Elm::StringOps::utf8Bytes(strPtr);
                std::memcpy(buf + offset, pr.first, pr.second);
                offset += pr.second;
                break;
            }

            // Flat UTF-16 is read in place, which is safe because nothing below allocates on the Elm heap. A slice or
            // a rope is copied to C++ memory. The loop must write exactly the bytes that the String width function
            // counts, because the buffer was sized with that count.
            const u16* chars = nullptr;
            size_t nchars = 0;
            std::u16string snapshot_storage;
            if (Elm::StringOps::isLeaf(strPtr)) {
                alloc::U16View s = alloc::flatStringView(strPtr);
                chars = s.chars;
                nchars = s.length;
            } else {
                snapshot_storage = Elm::StringOps::toStdU16String(strPtr);
                chars = reinterpret_cast<const u16*>(snapshot_storage.data());
                nchars = snapshot_storage.size();
            }
            for (size_t i = 0; i < nchars; i++) {
                u16 ch = chars[i];
                if (ch >= 0xD800 && ch <= 0xDBFF && i + 1 < nchars) {
                    u16 lo = chars[i + 1];
                    if (lo >= 0xDC00 && lo <= 0xDFFF) {
                        uint32_t cp = 0x10000 + ((ch - 0xD800) << 10) + (lo - 0xDC00);
                        buf[offset++] = static_cast<u8>(0xF0 | ((cp >> 18) & 0x07));
                        buf[offset++] = static_cast<u8>(0x80 | ((cp >> 12) & 0x3F));
                        buf[offset++] = static_cast<u8>(0x80 | ((cp >> 6) & 0x3F));
                        buf[offset++] = static_cast<u8>(0x80 | (cp & 0x3F));
                        i++;
                        continue;
                    }
                }
                if (ch < 0x80) {
                    buf[offset++] = static_cast<u8>(ch);
                } else if (ch < 0x800) {
                    buf[offset++] = static_cast<u8>(0xC0 | ((ch >> 6) & 0x1F));
                    buf[offset++] = static_cast<u8>(0x80 | (ch & 0x3F));
                } else {
                    buf[offset++] = static_cast<u8>(0xE0 | ((ch >> 12) & 0x0F));
                    buf[offset++] = static_cast<u8>(0x80 | ((ch >> 6) & 0x3F));
                    buf[offset++] = static_cast<u8>(0x80 | (ch & 0x3F));
                }
            }
            break;
        }
        case ENC_BYTES: {
            void* bbPtr = alloc::resolveBytesOrNull(encoder->values[0].p);
            auto vbb = alloc::byteBufferView(bbPtr);
            if (vbb.length > 0) std::memcpy(buf + offset, vbb.data, vbb.length);
            offset += vbb.length;
            break;
        }
    }
}

// ============================================================================
// Widths and host endianness
// ============================================================================

extern "C" {

HPtr Elm_Kernel_Bytes_width(HPtr bytes) {
    return HPtr::fromBits(static_cast<uint64_t>(elm_bytebuffer_len(bytes.toBits())));
}

// The host is tested when the Task is built, not when it runs. The answer cannot change and finding it does no IO, so
// a Task that has already succeeded is enough.
HPtr Elm_Kernel_Bytes_getHostEndianness(HPtr le, HPtr be) {
    uint16_t test = 1;
    bool isLE = (*reinterpret_cast<uint8_t*>(&test) == 1);
    HPointer result = Export::decode((isLE ? le : be).toBits());
    return HPtr::fromBits(Export::encode(
        Elm::Platform::Scheduler::instance().taskSucceed(result)));
}

int64_t Elm_Kernel_Bytes_getStringWidth(HPtr str) {
    uint64_t strBits = str.toBits();
    HPointer h = Export::decode(strBits);
    if (Elm::alloc::isEmptyString(h)) {
        return 0;
    }
    void* ptr = Export::toPtr(strBits);
    if (!ptr) return 0;

    // A String stored as UTF-8 holds only ASCII, so its width is its length.
    if (Elm::StringOps::isUtf8(ptr)) {
        return static_cast<int64_t>(Elm::StringOps::length(ptr));
    }

    // Flat UTF-16 is read in place, which is safe because nothing below allocates on the Elm heap. A slice or a rope
    // is copied to C++ memory. The count must be what `writeEncoder` writes, 3 bytes for a lone surrogate included.
    const u16* chars_data = nullptr;
    size_t utf16_length = 0;
    std::u16string snapshot_storage;
    if (Elm::StringOps::isLeaf(ptr)) {
        alloc::U16View s = alloc::flatStringView(ptr);
        chars_data = s.chars;
        utf16_length = s.length;
    } else {
        snapshot_storage = Elm::StringOps::toStdU16String(ptr);
        chars_data = reinterpret_cast<const u16*>(snapshot_storage.data());
        utf16_length = snapshot_storage.size();
    }
    if (utf16_length == 0) return 0;

    int64_t utf8_bytes = 0;
    for (size_t i = 0; i < utf16_length; i++) {
        uint16_t codeUnit = chars_data[i];
        if (codeUnit >= 0xD800 && codeUnit <= 0xDBFF) {
            if (i + 1 < utf16_length) {
                uint16_t lo = chars_data[i + 1];
                if (lo >= 0xDC00 && lo <= 0xDFFF) {
                    utf8_bytes += 4;
                    i++;
                    continue;
                }
            }
            utf8_bytes += 3;
        } else if (codeUnit >= 0xDC00 && codeUnit <= 0xDFFF) {
            utf8_bytes += 3;
        } else if (codeUnit < 0x80) {
            utf8_bytes += 1;
        } else if (codeUnit < 0x800) {
            utf8_bytes += 2;
        } else {
            utf8_bytes += 3;
        }
    }
    return utf8_bytes;
}

// ============================================================================
// Encoding and decoding
// ============================================================================

/// Prints to stderr that an encoding of `size` bytes is larger than a Bytes value can be, and aborts.
[[noreturn]] static void bytesTooLarge(size_t size) {
    std::fprintf(stderr, "eco: Bytes.Encode: an encoding of %zu bytes exceeds the 4 GiB Bytes limit\n", size);
    std::abort();
}

/// Returns `size`, the number of bytes in an encoding, or aborts with a message if it is over `UINT32_MAX`. The
/// length of a Bytes value is held in 32 bits, so none can be longer.
static size_t checkedEncodingSize(size_t size) {
    if (size > UINT32_MAX) bytesTooLarge(size);
    return size;
}

// The next two functions are declared in `allocator/ElmBytesRuntime.h`, which states their contracts.

extern "C" u32 elm_encoder_size(HPtr encoderVal) {
    HPointer h = Export::decode(encoderVal.toBits());
    Custom* enc = static_cast<Custom*>(Allocator::resolveFast(h));
    return static_cast<u32>(checkedEncodingSize(encoderSize(enc)));
}

extern "C" u32 elm_encoder_write_into(HPtr encoderVal, u8* dst) {
    HPointer h = Export::decode(encoderVal.toBits());
    Custom* enc = static_cast<Custom*>(Allocator::resolveFast(h));
    size_t offset = 0;
    writeEncoder(enc, dst, offset);
    // This check comes after the bytes are written, so it does not protect `dst`. `elm_encoder_size`, with which
    // `dst` is to be sized, aborts for such an encoding first.
    return static_cast<u32>(checkedEncodingSize(offset));
}

HPtr Elm_Kernel_Bytes_encode(HPtr encoderVal) {
    HPointer h = Export::decode(encoderVal.toBits());

    size_t totalSize = checkedEncodingSize(encoderSize(static_cast<Custom*>(Allocator::resolveFast(h))));

    // The allocation may move the encoder, so it is rooted meanwhile and resolved again afterwards.
    alloc::BlankByteBuffer dst;
    {
        StackRootRangeGuard guard(&h, 1, 0x1);
        dst = alloc::allocByteBufferBlank(totalSize);
    }

    Custom* encoder = static_cast<Custom*>(Allocator::resolveFast(h));
    size_t offset = 0;
    writeEncoder(encoder, dst.bytes, offset);
    return HPtr::fromBits(Export::encode(dst.hp));
}

/// Runs the decoder function `decoder` on `bytes` from offset 0. Returns whether it succeeded, and then sets `pair` to
/// the pair of the new offset and the value, which is not rooted. May collect.
static bool runDecoder(HPtr decoder, HPtr bytes, HPointer& pair) {
    // The arguments are the Bytes, a boxed value, and the offset 0, a raw Int. The decoder may be a closure that
    // already holds some arguments, such as a multi-byte read holding its `isLE`, and `eco_apply_closure_typed`
    // handles that.
    static constexpr auto kLayoutBoxedInt = Elm::makeEvalParamLayout<2>(0, {0, 1});
    const auto* layout = Elm::asLayout(&kLayoutBoxedInt);
    int64_t args[2] = { static_cast<int64_t>(bytes.toBits()), 0 };

    // A failing read or `fail` throws from however deep it is called, and the exception can unwind compiled Elm code
    // and the runtime functions that apply closures. Such code can push entries on the thread's two root stacks and its
    // scratch stack, and pop them only when it returns normally. The throw skips those pops, so all three stacks are
    // put back here as they were on entry.
    const EcoRootMark rootMark = ecoRootMark();
    const int64_t scratchMark = eco_scratch_mark();
    uint64_t result;
    try {
        result = eco_apply_closure_typed(decoder, args, 2, layout).toBits();
    } catch (const Elm::BytesDecodeFailure&) {
        ecoRootRelease(rootMark);
        eco_scratch_abandon(scratchMark);
        return false;
    }

    // An embedded constant in place of the pair has no object to resolve, and is taken as a failure.
    pair = Export::decode(result);
    return pair.ptr_ind == 0;
}

HPtr Elm_Kernel_Bytes_decode(HPtr decoder, HPtr bytes) {
    HPointer pair;
    if (!runDecoder(decoder, bytes, pair)) {
        return HPtr::fromBits(Export::encode(alloc::nothing()));  // ordinary Maybe: any type, the caller knows it is not nullable
    }

    // The value is copied from the pair to the `Just` with its slot kind, so a raw Int, Float or Char stays raw. The
    // pair is rooted while the `Just` is allocated.
    size_t justSize = sizeof(Custom) + sizeof(Unboxable);
    justSize = (justSize + 7) & ~7;

    uint64_t roots[1];
    std::memcpy(&roots[0], &pair, sizeof(pair));
    Custom* just = static_cast<Custom*>(
        eco_alloc_with_roots(Tag_Custom, justSize, roots, 1, 0x1));
    std::memcpy(&pair, &roots[0], sizeof(pair));
    just->header.size = 1;
    just->ctor = 0;  // Just

    Tuple2* tuple = static_cast<Tuple2*>(Allocator::resolveFast(pair));

    uint32_t bKind = Elm::tupleFieldKind(tuple->header.unboxed, 1);
    just->unboxed = bKind;
    just->values[0] = tuple->b;

    return HPtr::fromBits(Export::encode(Allocator::instance().wrap(just)));
}

HPtr Elm_Kernel_Bytes_decodeNullable(HPtr decoder, HPtr bytes, HPtr nullWord) {
    HPointer pair;
    if (!runDecoder(decoder, bytes, pair)) return nullWord;
    const Tuple2* tuple = static_cast<const Tuple2*>(Allocator::resolveFast(pair));
    assert(Elm::tupleFieldKind(tuple->header.unboxed, 1) == 0 && "the payload of a nullable type is boxed");
    return HPtr::fromHPointer(tuple->b.p);
}

HPtr Elm_Kernel_Bytes_decodeFailure() {
    throw Elm::BytesDecodeFailure{};
}

// ============================================================================
// Reads
// ============================================================================
//
// `isLE` or `length` comes before the Bytes and the offset because the Elm decoder is the read applied to that
// argument alone, which leaves a function of the Bytes and the offset.
//
// A read of a multi-byte number copies the bytes into an unsigned integer, swaps them if the order asked for is
// big-endian, and then reinterprets the bits.

/// Fails the current read by throwing `Elm::BytesDecodeFailure`.
///
/// It never returns. The return type lets a read write `return decoderNothing();`.
[[noreturn]] static HPtr decoderNothing() {
    throw Elm::BytesDecodeFailure{};
}

HPtr Elm_Kernel_Bytes_read_i8(HPtr bytes, int64_t offset) {
    auto v = resolveByteBufferView(bytes.toBits());
    if (offset < 0 || static_cast<size_t>(offset) + 1 > v.length) return decoderNothing();
    int8_t val = static_cast<int8_t>(v.data[offset]);
    return HPtr::fromBits(makeTuple2_ii(offset + 1, static_cast<int64_t>(val)));
}

HPtr Elm_Kernel_Bytes_read_u8(HPtr bytes, int64_t offset) {
    auto v = resolveByteBufferView(bytes.toBits());
    if (offset < 0 || static_cast<size_t>(offset) + 1 > v.length) return decoderNothing();
    return HPtr::fromBits(makeTuple2_ii(offset + 1, static_cast<int64_t>(v.data[offset])));
}

HPtr Elm_Kernel_Bytes_read_i16(HPtr isLE, HPtr bytes, int64_t offset) {
    auto v = resolveByteBufferView(bytes.toBits());
    if (offset < 0 || static_cast<size_t>(offset) + 2 > v.length) return decoderNothing();
    bool le = isLittleEndian(isLE.toBits());
    uint16_t raw;
    std::memcpy(&raw, v.data + offset, 2);
    if (!le) raw = __builtin_bswap16(raw);
    return HPtr::fromBits(makeTuple2_ii(offset + 2,
        static_cast<int64_t>(static_cast<int16_t>(raw))));
}

HPtr Elm_Kernel_Bytes_read_i32(HPtr isLE, HPtr bytes, int64_t offset) {
    auto v = resolveByteBufferView(bytes.toBits());
    if (offset < 0 || static_cast<size_t>(offset) + 4 > v.length) return decoderNothing();
    bool le = isLittleEndian(isLE.toBits());
    uint32_t raw;
    std::memcpy(&raw, v.data + offset, 4);
    if (!le) raw = __builtin_bswap32(raw);
    return HPtr::fromBits(makeTuple2_ii(offset + 4,
        static_cast<int64_t>(static_cast<int32_t>(raw))));
}

HPtr Elm_Kernel_Bytes_read_u16(HPtr isLE, HPtr bytes, int64_t offset) {
    auto v = resolveByteBufferView(bytes.toBits());
    if (offset < 0 || static_cast<size_t>(offset) + 2 > v.length) return decoderNothing();
    bool le = isLittleEndian(isLE.toBits());
    uint16_t raw;
    std::memcpy(&raw, v.data + offset, 2);
    if (!le) raw = __builtin_bswap16(raw);
    return HPtr::fromBits(makeTuple2_ii(offset + 2, static_cast<int64_t>(raw)));
}

HPtr Elm_Kernel_Bytes_read_u32(HPtr isLE, HPtr bytes, int64_t offset) {
    auto v = resolveByteBufferView(bytes.toBits());
    if (offset < 0 || static_cast<size_t>(offset) + 4 > v.length) return decoderNothing();
    bool le = isLittleEndian(isLE.toBits());
    uint32_t raw;
    std::memcpy(&raw, v.data + offset, 4);
    if (!le) raw = __builtin_bswap32(raw);
    return HPtr::fromBits(makeTuple2_ii(offset + 4, static_cast<int64_t>(raw)));
}

HPtr Elm_Kernel_Bytes_read_f32(HPtr isLE, HPtr bytes, int64_t offset) {
    auto v = resolveByteBufferView(bytes.toBits());
    if (offset < 0 || static_cast<size_t>(offset) + 4 > v.length) return decoderNothing();
    bool le = isLittleEndian(isLE.toBits());
    uint32_t bits;
    std::memcpy(&bits, v.data + offset, 4);
    if (!le) bits = __builtin_bswap32(bits);
    float fval;
    std::memcpy(&fval, &bits, 4);
    return HPtr::fromBits(makeTuple2_if(offset + 4, static_cast<double>(fval)));
}

HPtr Elm_Kernel_Bytes_read_f64(HPtr isLE, HPtr bytes, int64_t offset) {
    auto v = resolveByteBufferView(bytes.toBits());
    if (offset < 0 || static_cast<size_t>(offset) + 8 > v.length) return decoderNothing();
    bool le = isLittleEndian(isLE.toBits());
    uint64_t bits;
    std::memcpy(&bits, v.data + offset, 8);
    if (!le) bits = __builtin_bswap64(bits);
    double dval;
    std::memcpy(&dval, &bits, 8);
    return HPtr::fromBits(makeTuple2_if(offset + 8, dval));
}

HPtr Elm_Kernel_Bytes_read_bytes(int64_t length, HPtr bytes, int64_t offset) {
    auto v = resolveByteBufferView(bytes.toBits());
    if (offset < 0 || length < 0 || static_cast<size_t>(offset) + static_cast<size_t>(length) > v.length) return decoderNothing();
    HPointer srcHP = Export::decode(bytes.toBits());
    // Despite the name, a short range is copied rather than made a slice. `srcHP` need not be rooted here, because it
    // is not used after the call.
    HPointer sliceHP = alloc::makeByteBufferSlice(srcHP,
        static_cast<u32>(offset), static_cast<u32>(length));
    return HPtr::fromBits(makeTuple2_ip(offset + length, sliceHP));
}

HPtr Elm_Kernel_Bytes_read_string(int64_t length, HPtr bytes, int64_t offset) {
    // A zero length succeeds at any offset, so it is taken before the bounds check. The empty String is an embedded
    // constant, and a String object of length 0 must not be made (`alloc::emptyString`).
    if (length == 0) {
        return HPtr::fromBits(makeTuple2_ip(offset, alloc::emptyString()));
    }

    HPointer srcHP = Export::decode(bytes.toBits());
    auto src_view = alloc::byteBufferView(alloc::resolveBytesOrNull(srcHP));
    if (offset < 0 || length < 0 ||
        static_cast<size_t>(offset) + static_cast<size_t>(length) > src_view.length) {
        return decoderNothing();
    }

    // Fused decoders use the same function, through `elm_utf8_decode`, so both accept the same bytes and make the same
    // forms of String.
    HPointer result;
    if (!Elm::decodeUtf8Bytes(srcHP, static_cast<u32>(offset), static_cast<u32>(length), result)) {
        return decoderNothing();
    }
    return HPtr::fromBits(makeTuple2_ip(offset + length, result));
}

// ============================================================================
// Encoder nodes
// ============================================================================
//
// Each node made here has the layout of the Elm `Encoder` constructor with the same index, which is what `encoderSize`
// and `writeEncoder` read. A number is stored whole, and `writeEncoder` narrows it if the kind is narrower.

/// Allocates and returns an encoder node of kind `tag` whose one field is `value`, an unboxed Int.
static uint64_t makeEncoder1(u16 tag, int64_t value) {
    size_t size = sizeof(Custom) + sizeof(Unboxable);
    size = (size + 7) & ~7;
    Custom* enc = static_cast<Custom*>(
        eco_alloc_with_roots(Tag_Custom, size, nullptr, 0, 0));
    enc->header.size = 1;
    enc->ctor = tag;
    enc->unboxed = 1;  // slot 0 Int (01)
    enc->values[0].i = value;
    return Export::encode(Allocator::instance().wrap(enc));
}

/// Allocates and returns an encoder node of kind `tag` for a multi-byte integer: field 0 is `endianness`, the word of
/// an `Endianness` value, and field 1 is `value`, an unboxed Int.
static uint64_t makeEncoder2_pi(u16 tag, uint64_t endianness, int64_t value) {
    HPointer endHP = Export::decode(endianness);
    size_t size = sizeof(Custom) + 2 * sizeof(Unboxable);
    size = (size + 7) & ~7;

    uint64_t roots[2];
    std::memcpy(&roots[0], &endHP, sizeof(endHP));
    roots[1] = static_cast<uint64_t>(value);

    Custom* enc = static_cast<Custom*>(
        eco_alloc_with_roots(Tag_Custom, size, roots, 2, 0x1));
    enc->header.size = 2;
    enc->ctor = tag;
    enc->unboxed = 4;  // slot 0 boxed (00) + slot 1 Int (01) = 0b0100
    std::memcpy(&enc->values[0].p, &roots[0], sizeof(HPointer));
    enc->values[1].i = static_cast<int64_t>(roots[1]);
    return Export::encode(Allocator::instance().wrap(enc));
}

/// Allocates and returns an encoder node of kind `tag` for a floating-point number: field 0 is `endianness`, the word
/// of an `Endianness` value, and field 1 is `value`, an unboxed Float.
static uint64_t makeEncoder2_pf(u16 tag, uint64_t endianness, double value) {
    HPointer endHP = Export::decode(endianness);
    size_t size = sizeof(Custom) + 2 * sizeof(Unboxable);
    size = (size + 7) & ~7;

    uint64_t roots[1];
    std::memcpy(&roots[0], &endHP, sizeof(endHP));

    Custom* enc = static_cast<Custom*>(
        eco_alloc_with_roots(Tag_Custom, size, roots, 1, 0x1));
    std::memcpy(&endHP, &roots[0], sizeof(endHP));
    enc->header.size = 2;
    enc->ctor = tag;
    enc->unboxed = 8;  // slot 0 boxed (00) + slot 1 Float (10) = 0b1000
    enc->values[0].p = endHP;
    enc->values[1].f = value;
    return Export::encode(Allocator::instance().wrap(enc));
}

/// Allocates and returns an encoder node of kind `tag` whose one field is the boxed value with the word `ptr`, which
/// is rooted across the allocation. Nothing calls it.
static uint64_t makeEncoder1_p(u16 tag, uint64_t ptr) {
    HPointer payload = Export::decode(ptr);
    size_t size = sizeof(Custom) + sizeof(Unboxable);
    size = (size + 7) & ~7;

    uint64_t roots[1];
    std::memcpy(&roots[0], &payload, sizeof(payload));

    Custom* enc = static_cast<Custom*>(
        eco_alloc_with_roots(Tag_Custom, size, roots, 1, 0x1));
    std::memcpy(&payload, &roots[0], sizeof(payload));
    enc->header.size = 1;
    enc->ctor = tag;
    enc->unboxed = 0;
    enc->values[0].p = payload;
    return Export::encode(Allocator::instance().wrap(enc));
}

/// Allocates and returns a String encoder node: field 0 is the number of bytes `str` takes in UTF-8, an unboxed Int,
/// and field 1 is `str`, which is rooted across the allocation.
static uint64_t makeEncoderUtf8(HPtr str) {
    int64_t utf8Size = Elm_Kernel_Bytes_getStringWidth(str);

    HPointer strHP = Export::decode(str.toBits());
    size_t size = sizeof(Custom) + 2 * sizeof(Unboxable);
    size = (size + 7) & ~7;

    uint64_t roots[1];
    std::memcpy(&roots[0], &strHP, sizeof(strHP));

    Custom* enc = static_cast<Custom*>(
        eco_alloc_with_roots(Tag_Custom, size, roots, 1, 0x1));
    std::memcpy(&strHP, &roots[0], sizeof(strHP));
    enc->header.size = 2;
    enc->ctor = ENC_UTF8;
    enc->unboxed = 1;  // slot 0 Int (01) + slot 1 boxed (00)
    enc->values[0].i = utf8Size;
    enc->values[1].p = strHP;
    return Export::encode(Allocator::instance().wrap(enc));
}

/// Allocates and returns a Bytes encoder node whose one field is the Bytes value with the word `bytes`, which is
/// rooted across the allocation.
static uint64_t makeEncoderBytes(uint64_t bytes) {
    HPointer payload = Export::decode(bytes);
    size_t size = sizeof(Custom) + sizeof(Unboxable);
    size = (size + 7) & ~7;

    uint64_t roots[1];
    std::memcpy(&roots[0], &payload, sizeof(payload));

    Custom* enc = static_cast<Custom*>(
        eco_alloc_with_roots(Tag_Custom, size, roots, 1, 0x1));
    std::memcpy(&payload, &roots[0], sizeof(payload));
    enc->header.size = 1;
    enc->ctor = ENC_BYTES;
    enc->unboxed = 0;
    enc->values[0].p = payload;
    return Export::encode(Allocator::instance().wrap(enc));
}

HPtr Elm_Kernel_Bytes_write_i8(int64_t value) {
    return HPtr::fromBits(makeEncoder1(ENC_I8, value));
}

HPtr Elm_Kernel_Bytes_write_i16(HPtr endianness, int64_t value) {
    return HPtr::fromBits(makeEncoder2_pi(ENC_I16, endianness.toBits(), value));
}

HPtr Elm_Kernel_Bytes_write_i32(HPtr endianness, int64_t value) {
    return HPtr::fromBits(makeEncoder2_pi(ENC_I32, endianness.toBits(), value));
}

HPtr Elm_Kernel_Bytes_write_u8(int64_t value) {
    return HPtr::fromBits(makeEncoder1(ENC_U8, value));
}

HPtr Elm_Kernel_Bytes_write_u16(HPtr endianness, int64_t value) {
    return HPtr::fromBits(makeEncoder2_pi(ENC_U16, endianness.toBits(), value));
}

HPtr Elm_Kernel_Bytes_write_u32(HPtr endianness, int64_t value) {
    return HPtr::fromBits(makeEncoder2_pi(ENC_U32, endianness.toBits(), value));
}

HPtr Elm_Kernel_Bytes_write_f32(HPtr endianness, double value) {
    return HPtr::fromBits(makeEncoder2_pf(ENC_F32, endianness.toBits(), value));
}

HPtr Elm_Kernel_Bytes_write_f64(HPtr endianness, double value) {
    return HPtr::fromBits(makeEncoder2_pf(ENC_F64, endianness.toBits(), value));
}

HPtr Elm_Kernel_Bytes_write_bytes(HPtr bytes) {
    return HPtr::fromBits(makeEncoderBytes(bytes.toBits()));
}

HPtr Elm_Kernel_Bytes_write_string(HPtr str) {
    return HPtr::fromBits(makeEncoderUtf8(str));
}

} // extern "C"
