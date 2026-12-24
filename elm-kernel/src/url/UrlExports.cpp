//===- UrlExports.cpp - C-linkage exports for Url module -------------------===//
//
// The C++ kernels behind elm/url's `Url.percentEncode` and `Url.percentDecode`. `KernelExports.h` says what each
// returns.
//
// Percent-encoding writes a byte as `%` and two hexadecimal digits. It is defined on bytes, and an Elm String is a
// sequence of UTF-16 units, so both kernels first copy the argument to UTF-8 with `StringOps::toStdString`. The copy
// is outside the Elm heap and the argument is not read again, so neither needs a root.
//
// The decoder checks the decoded bytes with a UTF-8 decoder of its own, `utf8ToUtf16`, because
// `alloc::allocStringFromUTF8` accepts malformed input without reporting it.
//
// The results match those of JavaScript's `encodeURIComponent` and `decodeURIComponent`, which elm/url's own
// JavaScript kernels call, except for a lone surrogate: a UTF-16 surrogate that is not half of a pair. `toStdString`
// writes one as three bytes that are not valid UTF-8. The encoder escapes those bytes, where `encodeURIComponent`
// throws. The decoder rejects them and returns `Nothing`, although `decodeURIComponent` does not reject a lone
// surrogate.

#include "../KernelExports.h"
#include "../ExportHelpers.hpp"
#include "allocator/Heap.hpp"
#include "allocator/HeapHelpers.hpp"
#include "allocator/StringOps.hpp"
#include <string>
#include <sstream>
#include <iomanip>
#include <vector>

using namespace Elm;
using namespace Elm::Kernel;

namespace {

/// Returns the text of the String at `ptr` as UTF-8, as `StringOps::toStdString` does. A null `ptr` is the empty
/// String.
std::string elmStringToStd(void* ptr) {
    return Elm::StringOps::toStdString(ptr);
}

/// Returns whether the byte `c` must be escaped, which is whether it is outside `A-Za-z0-9-_.!~*'()`.
inline bool shouldEncode(char c) {
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
        return false;
    }
    switch (c) {
        case '-': case '_': case '.': case '!':
        case '~': case '*': case '\'': case '(':
        case ')':
            return false;
    }
    return true;
}

/// Returns the value of the hexadecimal digit `c`, in either case, or -1 if `c` is not one.
inline int hexToInt(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    return -1;
}

/// Decodes the UTF-8 `bytes` into UTF-16 units in `result`, and returns whether they were valid UTF-8.
///
/// Overlong forms (more bytes than the value needs), encoded surrogates, values above U+10FFFF, bad lead or
/// continuation bytes and a sequence cut off by the end are invalid. `result` is cleared first. When the function
/// returns false, `result` holds the units decoded before the invalid sequence.
bool utf8ToUtf16(const std::string& bytes, std::vector<u16>& result) {
    result.clear();
    size_t i = 0;

    while (i < bytes.size()) {
        u8 b0 = static_cast<u8>(bytes[i++]);
        u32 codepoint;

        if ((b0 & 0x80) == 0) {
            codepoint = b0;
        }
        else if ((b0 & 0xE0) == 0xC0) {
            if (i >= bytes.size()) return false;
            u8 b1 = static_cast<u8>(bytes[i++]);
            if ((b1 & 0xC0) != 0x80) return false;
            codepoint = ((b0 & 0x1F) << 6) | (b1 & 0x3F);
            if (codepoint < 0x80) return false;
        }
        else if ((b0 & 0xF0) == 0xE0) {
            if (i + 1 >= bytes.size()) return false;
            u8 b1 = static_cast<u8>(bytes[i++]);
            u8 b2 = static_cast<u8>(bytes[i++]);
            if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80) return false;
            codepoint = ((b0 & 0x0F) << 12) | ((b1 & 0x3F) << 6) | (b2 & 0x3F);
            if (codepoint < 0x800) return false;
            if (codepoint >= 0xD800 && codepoint <= 0xDFFF) return false;
        }
        else if ((b0 & 0xF8) == 0xF0) {
            if (i + 2 >= bytes.size()) return false;
            u8 b1 = static_cast<u8>(bytes[i++]);
            u8 b2 = static_cast<u8>(bytes[i++]);
            u8 b3 = static_cast<u8>(bytes[i++]);
            if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80 || (b3 & 0xC0) != 0x80) return false;
            codepoint = ((b0 & 0x07) << 18) | ((b1 & 0x3F) << 12) | ((b2 & 0x3F) << 6) | (b3 & 0x3F);
            if (codepoint < 0x10000 || codepoint > 0x10FFFF) return false;
        }
        else {
            return false;
        }

        if (codepoint < 0x10000) {
            result.push_back(static_cast<u16>(codepoint));
        }
        else {
            codepoint -= 0x10000;
            result.push_back(static_cast<u16>(0xD800 | (codepoint >> 10)));
            result.push_back(static_cast<u16>(0xDC00 | (codepoint & 0x3FF)));
        }
    }

    return true;
}

} // anonymous namespace

extern "C" {

HPtr Elm_Kernel_Url_percentEncode(HPtr str) {
    void* ptr = Export::toPtr(str.toBits());
    std::string input = elmStringToStd(ptr);

    std::ostringstream encoded;
    encoded.fill('0');
    encoded << std::hex << std::uppercase;

    for (unsigned char c : input) {
        if (shouldEncode(c)) {
            encoded << '%' << std::setw(2) << static_cast<int>(c);
        } else {
            encoded << c;
        }
    }

    HPointer result = alloc::allocStringFromUTF8(encoded.str());
    return HPtr::fromBits(Export::encode(result));
}

HPtr Elm_Kernel_Url_percentDecode(HPtr str) {
    void* ptr = Export::toPtr(str.toBits());
    std::string input = elmStringToStd(ptr);

    std::string decoded;
    decoded.reserve(input.length());

    for (size_t i = 0; i < input.length(); i++) {
        if (input[i] == '%') {
            if (i + 2 >= input.length()) {
                return HPtr::fromBits(Export::encode(alloc::nothing()));
            }
            int high = hexToInt(input[i + 1]);
            int low = hexToInt(input[i + 2]);
            if (high < 0 || low < 0) {
                return HPtr::fromBits(Export::encode(alloc::nothing()));
            }
            decoded += static_cast<char>((high << 4) | low);
            i += 2;
        } else {
            decoded += input[i];
        }
    }

    std::vector<u16> units;
    if (!utf8ToUtf16(decoded, units)) {
        return HPtr::fromBits(Export::encode(alloc::nothing()));
    }

    // `decodedStr` needs no root here: `alloc::just` roots its argument while it allocates.
    HPointer decodedStr = alloc::allocString(units.data(), units.size());
    Unboxable val;
    val.p = decodedStr;
    HPointer result = alloc::just(val, true);  // true: the value is a heap word
    return HPtr::fromBits(Export::encode(result));
}

} // extern "C"
