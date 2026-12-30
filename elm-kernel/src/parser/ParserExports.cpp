//===- ParserExports.cpp - C-linkage exports for Parser module ------------===//
//
// The C++ kernels of elm/parser. Each one inspects the source String at an offset: it tests a character, compares or
// searches for a text, or reads a run of digits. `KernelExports.h` says what each returns, and how offsets, rows and
// columns are counted.
//
// None of these kernels copies or flattens the source String, which may be long. Each reads the String where it lies,
// through a `ParserStr`, which gives the UTF-16 unit at an index whatever form the String has. The forms that hold
// bytes hold only ASCII, so a byte is the unit of the same value.
//
// A `ParserStr` holds raw addresses, which the next allocation may make stale. So a kernel does all its reading first,
// and allocates its result or calls a closure, where it does either, only after that.
//
// The kernels that read digits require an offset that is not negative, and do not check it. The others test for a
// negative one.
//
//===----------------------------------------------------------------------===//

#include "../KernelExports.h"
#include "../ExportHelpers.hpp"
#include "allocator/Heap.hpp"
#include "allocator/HeapHelpers.hpp"
#include "allocator/RuntimeExports.h"
#include "allocator/StringOps.hpp"

#include <cassert>

using namespace Elm;
using namespace Elm::Kernel;
using namespace Elm::alloc;

namespace {

/// The slot kinds of a pair of raw Ints. Each field takes 2 bits, the first field the lowest, and kind 1 is Int.
constexpr u32 TUPLE2_INT_INT       = 0x5;
/// The slot kinds of a triple of raw Ints, in the same encoding.
constexpr u32 TUPLE3_INT_INT_INT   = 0x15;

/// A read-only view of an Elm String as `len` UTF-16 units, read by index.
///
/// A String held in one run is read through `wide` (UTF-16 units) or `narrow` (ASCII bytes), and a rope through `rope`.
/// At most one of the three is set, and `parserView` sets them. With none set, the view is that of the empty String.
///
/// Reading a rope costs little while the reads stay in one leaf. A read outside the leaf last used walks down again
/// from the root, one step for each level, and so does the first read through a new view.
///
/// A view does not own the String. It is good until the next allocation on the Elm heap or call of a closure, either
/// of which may move the String.
struct ParserStr {
    const u16* wide = nullptr;   ///< The units of a UTF-16 leaf, large String or slice, or null.
    const u8* narrow = nullptr;  ///< The bytes of a UTF-8 leaf or view, or null.
    void* rope = nullptr;        ///< The root of a rope, or null.
    int64_t len = 0;

    /// Returns the unit at index `i`, which must be at least 0 and less than `len`. This is not checked.
    u16 at(int64_t i) const {
        if (wide) return wide[i];
        if (narrow) return static_cast<u16>(narrow[i]);
        if (i < segStart || i >= segEnd) seek(i);
        const int64_t j = i - segStart;
        return segWide ? segWide[j] : static_cast<u16>(segNarrow[j]);
    }
    /// Returns whether the view was made from a String object, which may have no units, and not from the constant `""`.
    bool valid() const { return wide != nullptr || narrow != nullptr || rope != nullptr; }

private:
    // The rope leaf that `at` last read, and the range [segStart, segEnd) of the rope's units that it holds. The range
    // is empty until the first read. These are a cache that the `const` functions fill, so they are mutable. The two
    // pointers go stale when `rope` does, and the one that does not fit the leaf's form is null.
    mutable const u16* segWide = nullptr;
    mutable const u8* segNarrow = nullptr;
    mutable int64_t segStart = 0;
    mutable int64_t segEnd = 0;

    /// Makes the leaf that holds unit `i` of the rope the current one. `rope` must be set, and `i` less than `len`.
    void seek(int64_t i) const {
        void* obj = rope;
        int64_t base = 0;
        while (alloc::getTag(obj) == Tag_StringRope) {
            ElmStringRope* r = static_cast<ElmStringRope*>(obj);
            void* left = Allocator::resolveFast(r->left);
            const int64_t leftLen = left ? static_cast<Header*>(left)->size : 0;
            if (i - base < leftLen) {
                obj = left;
            } else {
                base += leftLen;
                obj = Allocator::resolveFast(r->right);
            }
        }
        StringOps::UnitRun run = StringOps::unitRun(obj);
        segWide = run.wide;
        segNarrow = run.bytes;
        segStart = base;
        segEnd = base + run.n;
    }
};

/// Returns a view of the String `hp`. An embedded constant gives the view of the empty String, `""` being the only
/// String that is one. Does not allocate.
inline ParserStr parserView(HPointer hp) {
    ParserStr v;
    if (alloc::isEmbeddedConstant(hp)) return v;
    void* obj = Allocator::resolveFast(hp);
    if (StringOps::isUtf8(obj)) {
        auto pr = StringOps::utf8Bytes(obj);
        v.narrow = pr.first;
        v.len = static_cast<int64_t>(pr.second);
        return v;
    }
    auto [p, n] = StringOps::singleSegmentView(obj);
    if (p) {
        v.wide = p;
        v.len = static_cast<int64_t>(n);
        return v;
    }
    assert(alloc::getTag(obj) == Tag_StringRope && "parserView: not a String");
    v.rope = obj;
    v.len = static_cast<Header*>(obj)->size;
    return v;
}

/// Returns a view of the String `str`, as `parserView` does.
inline ParserStr resolveString(HPtr str) {
    HPointer hp;
    uint64_t bits = str.toBits();
    std::memcpy(&hp, &bits, sizeof(hp));
    return parserView(hp);
}

/// Returns the length of `s` in UTF-16 units.
inline int64_t stringLen(const ParserStr& s) { return s.len; }

/// Returns whether `c` is a surrogate, high or low.
inline bool isSurrogate(u16 c) {
    return (c & 0xF800) == 0xD800;
}

/// Moves `offset` forwards to `target`, and `row` and `col` past the characters between them. Does nothing if `offset`
/// is not less than `target`.
///
/// The unit after a surrogate is passed without being looked at, so it does not change the row or column, unless it is
/// at `target`, where the walk stops. `target` must not be more than the length of `s`, nor `offset` negative.
inline void advancePosition(const ParserStr& s, int64_t& offset, int64_t target,
                            int64_t& row, int64_t& col) {
    while (offset < target) {
        u16 code = s.at(offset++);
        if (code == 0x000A) {
            col = 1;
            row++;
        } else {
            col++;
            if (isSurrogate(code) && offset < target) {
                offset++;
            }
        }
    }
}

/// Returns the Elm pair `(a, b)`, with both Ints raw. A GC point.
inline HPtr intIntTuple(int64_t a, int64_t b) {
    return HPtr::fromBits(Export::encode(
        tuple2(unboxedInt(a), unboxedInt(b), TUPLE2_INT_INT)));
}

/// Returns the Elm triple `(a, b, c)`, with the three Ints raw. A GC point.
inline HPtr intIntIntTuple(int64_t a, int64_t b, int64_t c) {
    return HPtr::fromBits(Export::encode(
        tuple3(unboxedInt(a), unboxedInt(b), unboxedInt(c), TUPLE3_INT_INT_INT)));
}

} // namespace

extern "C" {

HPtr Elm_Kernel_Parser_isAsciiCode(int64_t code, int64_t offset, HPtr str) {
    ParserStr s = resolveString(str);
    i64 len = stringLen(s);
    bool result = (offset >= 0 && offset < len && s.at(offset) == code);
    return HPtr::fromBits(Export::encodeBoxedBool(result));
}

int64_t Elm_Kernel_Parser_isSubChar(HPtr closure, int64_t offset, HPtr str) {
    ParserStr s = resolveString(str);
    i64 len = stringLen(s);
    if (offset < 0 || offset >= len) {
        return -1;
    }

    // The Char is the code point of a valid pair, and otherwise the one unit at `offset`, a lone surrogate included.
    // The offset moves by 2 for any surrogate. That follows elm/parser's JavaScript kernel, which takes up to two units
    // from `offset` as the Char when the first is a surrogate, without testing that they form a pair.
    u16 c0 = s.at(offset);
    i64 advance = isSurrogate(c0) ? 2 : 1;
    u32 codePoint = c0;
    if ((c0 & 0xFC00) == 0xD800 && offset + 1 < len) {
        u16 c1 = s.at(offset + 1);
        if ((c1 & 0xFC00) == 0xDC00) {
            codePoint = 0x10000u + ((c0 - 0xD800u) << 10) + (c1 - 0xDC00u);
        }
    }

    // The Char is passed raw, as kind 3. The predicate may be a partial application, whose evaluator takes more than
    // the Char; `eco_apply_closure_typed` adds the captured values. The call may collect, so `s` is stale after it.
    static constexpr auto kLayoutChar1 = Elm::makeEvalParamLayout<1>(0, {3});
    const auto* layout = Elm::asLayout(&kLayoutChar1);
    int64_t args[1] = { static_cast<int64_t>(codePoint) };
    HPtr result = eco_apply_closure_typed(closure, args, 1, layout);
    if (!Export::decodeBoxedBool(result.toBits())) {
        return -1;
    }

    if (codePoint == '\n') {
        return -2;
    }
    return offset + advance;
}

HPtr Elm_Kernel_Parser_isSubString(HPtr target, int64_t offset, int64_t row,
                                   int64_t col, HPtr str) {
    ParserStr small = resolveString(target);
    ParserStr big = resolveString(str);
    i64 smallLen = stringLen(small);
    i64 bigLen = stringLen(big);

    bool isGood = (offset >= 0 && offset + smallLen <= bigLen);

    for (i64 i = 0; isGood && i < smallLen;) {
        u16 code = big.at(offset);
        isGood = (small.at(i++) == big.at(offset++));
        if (!isGood) break;

        if (code == 0x000A) {
            row++;
            col = 1;
        } else {
            col++;
            // The unit after a surrogate must match too, but does not move the row or column.
            if (isSurrogate(code) && i < smallLen) {
                isGood = (small.at(i++) == big.at(offset++));
            }
        }
    }

    i64 resultOffset = isGood ? offset : -1;
    return intIntIntTuple(resultOffset, row, col);
}

HPtr Elm_Kernel_Parser_findSubString(HPtr target, int64_t offset, int64_t row,
                                     int64_t col, HPtr str) {
    ParserStr small = resolveString(target);
    ParserStr big = resolveString(str);
    i64 smallLen = stringLen(small);
    i64 bigLen = stringLen(big);

    // Tries each position in turn, which can take time proportional to the product of the two lengths.
    i64 index = -1;
    if (smallLen == 0) {
        index = (offset <= bigLen) ? offset : -1;
    } else if (offset >= 0) {
        for (i64 pos = offset; pos + smallLen <= bigLen; pos++) {
            bool match = true;
            for (i64 j = 0; j < smallLen; j++) {
                if (small.at(j) != big.at(pos + j)) {
                    match = false;
                    break;
                }
            }
            if (match) {
                index = pos;
                break;
            }
        }
    }

    i64 target_end = (index < 0) ? bigLen : (index + smallLen);
    // A negative `offset` cannot be read at, and leaves the row and column as they were.
    if (big.valid() && offset >= 0) {
        advancePosition(big, offset, target_end, row, col);
    }

    return intIntIntTuple(index, row, col);
}

int64_t Elm_Kernel_Parser_chompBase10(int64_t offset, HPtr str) {
    ParserStr s = resolveString(str);
    i64 len = stringLen(s);
    while (offset < len) {
        u16 code = s.at(offset);
        if (code < 0x30 || code > 0x39) {
            break;
        }
        offset++;
    }
    return offset;
}

HPtr Elm_Kernel_Parser_consumeBase(int64_t base, int64_t offset, HPtr str) {
    ParserStr s = resolveString(str);
    i64 len = stringLen(s);
    const u64 ubase = static_cast<u64>(base);
    // Unsigned, so that a value too large for an Int wraps modulo 2^64, where signed overflow would be undefined. The
    // wrap is a deliberate difference from elm/parser's JavaScript kernel, which adds up the digits as a floating-point
    // number and so can lose low digits instead.
    u64 total = 0;
    while (offset < len) {
        i64 digit = static_cast<i64>(s.at(offset)) - 0x30;
        if (digit < 0 || digit >= base) {
            break;
        }
        total = ubase * total + static_cast<u64>(digit);
        offset++;
    }
    return intIntTuple(offset, static_cast<i64>(total));
}

HPtr Elm_Kernel_Parser_consumeBase16(int64_t offset, HPtr str) {
    ParserStr s = resolveString(str);
    i64 len = stringLen(s);
    // Unsigned for the same reason as in `consumeBase`.
    u64 total = 0;
    while (offset < len) {
        u16 code = s.at(offset);
        u64 digit;
        if (code >= 0x30 && code <= 0x39) {
            digit = code - 0x30;
        } else if (code >= 0x41 && code <= 0x46) {
            digit = code - 55;           // 'A' (0x41) → 10
        } else if (code >= 0x61 && code <= 0x66) {
            digit = code - 87;           // 'a' (0x61) → 10
        } else {
            break;
        }
        total = 16 * total + digit;
        offset++;
    }
    return intIntTuple(offset, static_cast<i64>(total));
}

} // extern "C"
