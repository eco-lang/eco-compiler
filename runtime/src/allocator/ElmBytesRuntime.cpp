#include "ElmBytesRuntime.h"
#include "Heap.hpp"
#include "HeapHelpers.hpp"
#include "Allocator.hpp"
#include "ListOps.hpp"
#include "StringOps.hpp"
#include "BytesOps.hpp"
#include "RuntimeExports.h"
#include "Utf8.hpp"
#include <cstring>
#include <string>
#include <vector>

// Outside `namespace Elm`, names from it other than `HPtr` are qualified, because the header also declares `u8` and
// `u32` at global scope.

// ============================================================================
// Conversions between words, HPointers and object addresses
// ============================================================================

namespace {

/// Returns the HPointer whose word is `val`.
inline Elm::HPointer u64ToHPointer(uint64_t val) {
    Elm::HPointer hp;
    std::memcpy(&hp, &val, sizeof(hp));
    return hp;
}

/// Returns the word of `hp`.
inline uint64_t hpointerToU64(Elm::HPointer hp) {
    uint64_t result;
    std::memcpy(&result, &hp, sizeof(result));
    return result;
}

/// Returns the address of the heap object that the word `val` refers to, or null if `val` is an embedded constant. The
/// address is stale after the next GC point.
///
/// `val` must not be 0, which is neither a constant nor a reference and is not caught here.
inline void* u64ToPtr(uint64_t val) {
    Elm::HPointer hp = u64ToHPointer(val);
    if (hp.ptr_ind != 0) {
        return nullptr;
    }
    return Elm::Allocator::resolveFast(hp);
}

} // anonymous namespace

// ============================================================================
// Elm::ByteBuffer Operations
// ============================================================================

extern "C" {

HPtr elm_alloc_bytebuffer(u32 byteCount) {
    Elm::alloc::BlankByteBuffer bb = Elm::alloc::allocByteBufferBlank(byteCount);
    return Elm::HPtr::fromBits(hpointerToU64(bb.hp));
}

u32 elm_bytebuffer_len(HPtr bbVal) {
    void* ptr = u64ToPtr(bbVal.toBits());
    if (!ptr) return 0;
    return static_cast<u32>(Elm::alloc::byteBufferLength(ptr));
}

u8* elm_bytebuffer_data(HPtr bbVal) {
    void* ptr = u64ToPtr(bbVal.toBits());
    if (!ptr) return nullptr;
    return const_cast<u8*>(Elm::alloc::byteBufferData(ptr));
}

void elm_bytebuffer_with_data(HPtr bbVal, elm_bytebuffer_callback fn, void* ctx) {
    if (!fn) return;
    void* ptr = u64ToPtr(bbVal.toBits());
    if (!ptr) {
        fn(nullptr, 0, ctx);
        return;
    }
    auto v = Elm::alloc::byteBufferView(ptr);
    fn(v.data, static_cast<u32>(v.length), ctx);
}

void elm_bytebuffer_builder_begin(HPtr bbVal) {
    void* ptr = u64ToPtr(bbVal.toBits());
    if (!ptr) return;
    Elm::alloc::mark_as_builder(static_cast<Elm::Header*>(ptr));
}

void elm_bytebuffer_builder_end(HPtr bbVal) {
    void* ptr = u64ToPtr(bbVal.toBits());
    if (!ptr) return;
    Elm::alloc::clear_builder(static_cast<Elm::Header*>(ptr));
}

// ============================================================================
// String Operations (UTF-8 encoding/decoding)
// ============================================================================

u32 elm_utf8_width(HPtr strVal) {
    Elm::HPointer hp = u64ToHPointer(strVal.toBits());
    if (Elm::alloc::isEmptyString(hp)) {
        return 0;
    }

    void* ptr = u64ToPtr(strVal.toBits());
    if (!ptr) return 0;

    // A UTF-8 form holds only ASCII, so its length in units is its width in bytes.
    if (Elm::StringOps::isUtf8(ptr)) {
        return static_cast<u32>(Elm::StringOps::length(ptr));
    }

    // Copied out to C++ memory so that every other form (flat, large, slice or rope) is read the same way. The loop
    // must count what the loop in `elm_utf8_copy` writes, because callers size the destination with it.
    auto buf = Elm::StringOps::toStdU16String(ptr);
    size_t len = buf.size();
    if (len == 0) return 0;

    u32 utf8_len = 0;
    for (size_t i = 0; i < len; ++i) {
        u32 codepoint;
        uint16_t c = buf[i];

        if (c >= 0xD800 && c <= 0xDBFF && i + 1 < len) {
            uint16_t c2 = buf[i + 1];
            if (c2 >= 0xDC00 && c2 <= 0xDFFF) {
                codepoint = 0x10000 + ((c - 0xD800) << 10) + (c2 - 0xDC00);
                ++i;
            } else {
                codepoint = c;
            }
        } else {
            codepoint = c;
        }

        if (codepoint < 0x80) {
            utf8_len += 1;
        } else if (codepoint < 0x800) {
            utf8_len += 2;
        } else if (codepoint < 0x10000) {
            utf8_len += 3;
        } else {
            utf8_len += 4;
        }
    }

    return utf8_len;
}

u32 elm_utf8_copy(HPtr strVal, u8* dst) {
    Elm::HPointer hp = u64ToHPointer(strVal.toBits());
    if (Elm::alloc::isEmptyString(hp)) {
        return 0;
    }

    void* ptr = u64ToPtr(strVal.toBits());
    if (!ptr) return 0;

    // A UTF-8 form holds only ASCII, which is already its UTF-8 encoding.
    if (Elm::StringOps::isUtf8(ptr)) {
        auto pr = Elm::StringOps::utf8Bytes(ptr);
        std::memcpy(dst, pr.first, pr.second);
        return pr.second;
    }

    auto buf = Elm::StringOps::toStdU16String(ptr);
    size_t len = buf.size();
    if (len == 0) return 0;

    u8* start = dst;
    for (size_t i = 0; i < len; ++i) {
        u32 codepoint;
        uint16_t c = buf[i];

        if (c >= 0xD800 && c <= 0xDBFF && i + 1 < len) {
            uint16_t c2 = buf[i + 1];
            if (c2 >= 0xDC00 && c2 <= 0xDFFF) {
                codepoint = 0x10000 + ((c - 0xD800) << 10) + (c2 - 0xDC00);
                ++i;
            } else {
                codepoint = c;
            }
        } else {
            codepoint = c;
        }

        if (codepoint < 0x80) {
            *dst++ = static_cast<u8>(codepoint);
        } else if (codepoint < 0x800) {
            *dst++ = static_cast<u8>(0xC0 | (codepoint >> 6));
            *dst++ = static_cast<u8>(0x80 | (codepoint & 0x3F));
        } else if (codepoint < 0x10000) {
            *dst++ = static_cast<u8>(0xE0 | (codepoint >> 12));
            *dst++ = static_cast<u8>(0x80 | ((codepoint >> 6) & 0x3F));
            *dst++ = static_cast<u8>(0x80 | (codepoint & 0x3F));
        } else {
            *dst++ = static_cast<u8>(0xF0 | (codepoint >> 18));
            *dst++ = static_cast<u8>(0x80 | ((codepoint >> 12) & 0x3F));
            *dst++ = static_cast<u8>(0x80 | ((codepoint >> 6) & 0x3F));
            *dst++ = static_cast<u8>(0x80 | (codepoint & 0x3F));
        }
    }

    return static_cast<u32>(dst - start);
}

HPtr elm_utf8_decode(HPtr buffer, u32 offset, u32 len) {
    Elm::HPointer result;
    if (!Elm::decodeUtf8Bytes(u64ToHPointer(buffer.toBits()), offset, len, result)) {
        return Elm::HPtr::fromBits(0);
    }
    return Elm::HPtr::fromBits(hpointerToU64(result));
}

// ============================================================================
// Maybe Operations
// ============================================================================

HPtr elm_maybe_nothing() {
    Elm::HPointer nothing = Elm::alloc::nothing();
    return Elm::HPtr::fromBits(hpointerToU64(nothing));
}

HPtr elm_maybe_just(HPtr value) {
    Elm::HPointer hp = u64ToHPointer(value.toBits());

    Elm::Unboxable wrapped;
    wrapped.p = hp;

    Elm::HPointer justVal = Elm::alloc::just(wrapped, true);  // true: boxed
    return Elm::HPtr::fromBits(hpointerToU64(justVal));
}

// ============================================================================
// List Operations
// ============================================================================

HPtr elm_list_reverse(HPtr listVal) {
    Elm::HPointer list = u64ToHPointer(listVal.toBits());

    Elm::HPointer reversed = Elm::ListOps::reverse(list);

    return Elm::HPtr::fromBits(hpointerToU64(reversed));
}

} // extern "C"

// ============================================================================
// UTF-8 decoding shared with the Bytes kernel
// ============================================================================

namespace Elm {

bool decodeUtf8Bytes(HPointer srcHP, u32 offset, u32 length, HPointer& out) {
    if (length == 0) {
        out = alloc::emptyString();
        return true;
    }
    auto& allocator = Allocator::instance();

    // `src` is a raw pointer, good until the first allocation.
    auto src_view = alloc::byteBufferView(alloc::resolveBytesOrNull(srcHP));
    const u8* src = src_view.data + offset;

    // The scan is strict, so in input that it accepts every multi-byte sequence lies wholly inside the range. That is
    // why the transcode below need not check for the end of the range within a sequence.
    Elm::Utf8::ScanResult scan = Elm::Utf8::scan(src, static_cast<size_t>(length));
    if (!scan.valid) {
        return false;
    }

    const auto& cfg = allocator.getConfig();
    if (cfg.utf8_strings_enabled && scan.ascii) {
        HPointer result;
        if (static_cast<size_t>(length) >= cfg.utf8_view_min_len) {
            // `makeUtf8View` takes an offset into the Bytes value itself, even if that is a slice, and does its own
            // rooting.
            result = Elm::StringOps::makeUtf8View(
                srcHP, static_cast<u32>(offset), static_cast<u32>(length));
        } else {
            // `srcHP` is not rooted here. `makeUtf8LeafFromBytes` copies bytes inside the heap range before it
            // allocates. It may read other bytes, such as those of an external body, after it allocates, so they must
            // stay readable until it returns. The hash slot is asked for because a short decoded String is likely to be
            // a name or a key, which is hashed again and again.
            result = Elm::StringOps::makeUtf8LeafFromBytes(
                src, static_cast<u32>(length), /*slot=*/true);
        }
        out = result;
        return true;
    }

    size_t utf16Count = scan.utf16Units;

    size_t strAllocSize = flatStringByteSize(utf16Count, sizeof(u16));

    uint64_t roots[1];
    std::memcpy(&roots[0], &srcHP, sizeof(srcHP));
    ElmString* str = static_cast<ElmString*>(
        eco_alloc_with_roots(Tag_String, strAllocSize, roots, 1, 0x1));
    std::memcpy(&srcHP, &roots[0], sizeof(srcHP));
    str->header.size = static_cast<u32>(utf16Count);
    initStringHashSlot(str);

    // The source may have moved, so its bytes are found again. `str` is not rooted, so nothing from here on may
    // allocate on the Elm heap.
    src_view = alloc::byteBufferView(Allocator::resolveFast(srcHP));
    src = src_view.data + offset;

    size_t srcPos = 0, dstPos = 0;
    while (srcPos < static_cast<size_t>(length)) {
        uint8_t byte = src[srcPos];
        uint32_t codepoint;
        if (byte < 0x80) {
            codepoint = byte;
            srcPos++;
        } else if (byte < 0xE0) {
            codepoint = (byte & 0x1F) << 6;
            codepoint |= (src[srcPos + 1] & 0x3F);
            srcPos += 2;
        } else if (byte < 0xF0) {
            codepoint = (byte & 0x0F) << 12;
            codepoint |= (src[srcPos + 1] & 0x3F) << 6;
            codepoint |= (src[srcPos + 2] & 0x3F);
            srcPos += 3;
        } else {
            codepoint = (byte & 0x07) << 18;
            codepoint |= (src[srcPos + 1] & 0x3F) << 12;
            codepoint |= (src[srcPos + 2] & 0x3F) << 6;
            codepoint |= (src[srcPos + 3] & 0x3F);
            srcPos += 4;
        }

        if (codepoint <= 0xFFFF) {
            str->chars[dstPos++] = static_cast<u16>(codepoint);
        } else {
            codepoint -= 0x10000;
            str->chars[dstPos++] = static_cast<u16>(0xD800 + (codepoint >> 10));
            str->chars[dstPos++] = static_cast<u16>(0xDC00 + (codepoint & 0x3FF));
        }
    }
    assert(dstPos == utf16Count);

    out = allocator.wrap(str);
    return true;
}

} // namespace Elm
