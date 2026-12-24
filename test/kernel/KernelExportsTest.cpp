// Compiled Elm code calls the kernels as C functions, by symbol name, so neither the C++ compiler nor the linker checks
// that the two sides agree on what each argument and result word means. These tests call those functions directly, so
// that a wrong representation can show up here and not as a wrong answer from a compiled program.
//
// The functions are some of the `extern "C"` entry points of `KernelExports.h` for Bytes, String, Char, Utils, Basics,
// Bitwise and List, and some of the functions of `ElmBytesRuntime.h`, the runtime support for compiled Bytes encoders
// and decoders. A few checks call `Kernel::Utils` in C++.
//
// The tests that use the heap first call `initAllocator`, some through a helper, which gives them an empty one. Most of
// the heap words they hold are not rooted: they rely on allocating too little to start a collection. Little-endian
// order is given in two ways, as the kernels take it: the Bool True to a read, and the constructor `LE` of
// `Endianness`, whose index is 0, to an encoder. `BE` has index 1.
//
// What each test checks, by the label its name starts with:
//
// - K1: for a `u8`, a `u16`, a Bytes and a String encoder, the size `elm_encoder_size` gives, and that
//   `elm_encoder_write_into` returns the same number. The bytes written are not looked at.
// - K2: the bytes of a `u16` in both orders and of a `u32` in big-endian order.
// - K3: the UTF-8 bytes of a String that holds a surrogate pair.
// - K4: the bytes of an encoder made from a slice.
// - K5: that an encoding of 10,000 bytes is a large Bytes object of that length.
// - K6: the offset and value that `read_u16` (little-endian) and `read_u8` return, and that both throw past the end.
// - K7: that a read of 40 bytes as Bytes gives a slice, with the right offset, first byte and last byte.
// - K8: the offset and the length of a String read from UTF-8 that holds a four-byte sequence.
// - K8b: the result of `read_string` on each row of a table of valid and invalid UTF-8, in three kinds of source.
// - K8c: the heap form of the String that `read_string` makes.
// - K8d: that `read_string` and `elm_utf8_decode` give the same result for each row of that table.
// - K9: the length of an empty and a flat String, a slice, and what `makeRope` returns, whose form is not checked.
// - K10: that the String folds call their function once for each code point, a lone surrogate included.
// - K11, K13: that the length of a slice of Bytes can be asked for.
// - K12: the length and data functions of `ElmBytesRuntime.h` on small Bytes, and the first two on large Bytes.
// - K14, K15: integer division by 0 and by -1, and shift counts outside 0 to 63.
// - K16: nine Char, String, List and Utils kernels, each with a code point above 0xFFFF.
// - K17: the order of Chars.
// - K18: the case mapping of Chars and Strings.
// - K19: the order of Floats, and their conversion to Int.
//
// K11 and K13 are registered apart from the others, in a suite that runs each test in a child process.
//
// Among what is not tested: a collection during a call; `Bytes.decode`; the reads and encoders of signed numbers and
// Floats; the reads of 32-bit numbers; `read_u16` in big-endian order; an encoder for a sequence; and a String read of
// length 0.

#include "KernelExportsTest.hpp"
#include "../../runtime/src/allocator/Heap.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/RuntimeExports.h"
#include "../../runtime/src/allocator/BytesOps.hpp"
#include "../../runtime/src/allocator/StringOps.hpp"
#include "../../elm-kernel/src/core/Utils.hpp"
#include "../../runtime/src/allocator/ElmBytesRuntime.h"
#include "../../elm-kernel/src/KernelExports.h"
#include "../../elm-kernel/src/ExportHelpers.hpp"
#include "../allocator/TestHelpers.hpp"
#include "../TestSuite.hpp"
#include <cmath>
#include <limits>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <iostream>

using namespace Elm;
namespace Ex = Elm::Kernel::Export;

namespace {

/// Returns a new Bytes value holding a copy of `v`. It is not rooted.
static HPtr bbFromVec(const std::vector<u8>& v) {
    return HPtr::fromHPointer(BytesOps::fromVector(v));
}
/// Returns a new UTF-16 String holding a copy of `s`, or `""` if `s` is empty. It is not rooted.
static HPtr strFromU16(const std::u16string& s) {
    return HPtr::fromHPointer(
        alloc::allocString(reinterpret_cast<const u16*>(s.data()), s.size()));
}
/// Returns the value of the boxed Int that `h` refers to. `h` must refer to one, which is not checked.
static int64_t decodeBoxedInt(HPtr h) {
    void* p = Allocator::instance().resolve(h.toHPointer());
    return static_cast<ElmInt*>(p)->value;
}
/// Returns whether `r` is Nothing, given that it is either Nothing or a heap object.
///
/// A read reports failure by throwing, so none should return Nothing. The tests use this to check that.
static bool isNothing(HPtr r) { return r.toHPointer().constant != 0; }
/// Returns the pair that `r` refers to, valid until the next allocation. `r` must refer to a `Tuple2`, which is not
/// checked.
static Tuple2* asTuple(HPtr r) {
    return static_cast<Tuple2*>(Allocator::instance().resolve(r.toHPointer()));
}

/// Returns a new boxed Int, one more than the accumulator, so that a fold counts how often it calls its function.
///
/// This is an evaluator, the function a closure calls with its arguments. `args[0]`, the Char, is not read. `args[1]`
/// is the accumulator, the word of a boxed Int.
static void* countFoldEvaluator(void* args[]) {
    HPtr accH = HPtr::fromBits(reinterpret_cast<uint64_t>(args[1]));
    ElmInt* acc = static_cast<ElmInt*>(Allocator::instance().resolve(accH.toHPointer()));
    return reinterpret_cast<void*>(eco_alloc_int(acc->value + 1).toBits());
}

// ---- K1 to K5: encoders ----------------------------------------------------

/// K1: checks that `elm_encoder_size` gives the expected size for four encoders, and that `elm_encoder_write_into`
/// returns that size. The bytes written are not checked.
static void test_encoder_size_matches_write() {
    initAllocator();
    // `LE` has no fields, so it is a constant that holds its constructor index and not a heap object.
    HPtr le = HPtr::fromBits(nullConsWordFor(0));
    struct Case { HPtr enc; u32 size; };
    Case cases[] = {
        {Elm_Kernel_Bytes_write_u8(65), 1},
        {Elm_Kernel_Bytes_write_u16(le, 0x1234), 2},
        {Elm_Kernel_Bytes_write_bytes(bbFromVec({1, 2, 3, 4, 5})), 5},
        {Elm_Kernel_Bytes_write_string(strFromU16(u"hi")), 2},
    };
    for (auto& c : cases) {
        u32 sz = elm_encoder_size(c.enc);
        TEST_ASSERT(sz == c.size);
        std::vector<u8> buf(sz + 8, 0);
        TEST_ASSERT(elm_encoder_write_into(c.enc, buf.data()) == sz);
    }
}

/// K2: checks the encoded bytes of a `u16` in both orders, and of a `u32` in big-endian order.
static void test_encoder_endianness_bytes() {
    initAllocator();
    // Neither constructor has fields, so each is a constant that holds its constructor index and not a heap object.
    HPtr be = HPtr::fromBits(nullConsWordFor(1));  // BE
    HPtr le = HPtr::fromBits(nullConsWordFor(0));  // LE
    HPtr encBE = Elm_Kernel_Bytes_encode(Elm_Kernel_Bytes_write_u16(be, 0x1234));
    TEST_ASSERT(elm_bytebuffer_len(encBE) == 2);
    u8* p = elm_bytebuffer_data(encBE);
    TEST_ASSERT(p[0] == 0x12 && p[1] == 0x34);
    HPtr encLE = Elm_Kernel_Bytes_encode(Elm_Kernel_Bytes_write_u16(le, 0x1234));
    p = elm_bytebuffer_data(encLE);
    TEST_ASSERT(p[0] == 0x34 && p[1] == 0x12);
    HPtr enc32 = Elm_Kernel_Bytes_encode(Elm_Kernel_Bytes_write_u32(be, 0x01020304));
    TEST_ASSERT(elm_bytebuffer_len(enc32) == 4);
    p = elm_bytebuffer_data(enc32);
    TEST_ASSERT(p[0] == 0x01 && p[1] == 0x02 && p[2] == 0x03 && p[3] == 0x04);
}

/// K3: checks that a String encoder writes a surrogate pair as one UTF-8 sequence of four bytes.
static void test_encoder_utf8_astral() {
    initAllocator();
    std::u16string s;
    s.push_back(u'a');
    s.push_back(0xD83D);  // high surrogate of U+1F600
    s.push_back(0xDE00);  // low surrogate
    s.push_back(u'b');
    HPtr enc = Elm_Kernel_Bytes_encode(Elm_Kernel_Bytes_write_string(strFromU16(s)));
    TEST_ASSERT(elm_bytebuffer_len(enc) == 6);
    u8* p = elm_bytebuffer_data(enc);
    const u8 want[6] = {0x61, 0xF0, 0x9F, 0x98, 0x80, 0x62};
    for (int i = 0; i < 6; ++i) TEST_ASSERT(p[i] == want[i]);
}

/// K4: checks that an encoder made from a slice writes the bytes of the slice, and not those of the start of its base.
static void test_encoder_embeds_slice() {
    auto& alloc = initAllocator();
    std::vector<u8> data(64);
    for (size_t i = 0; i < data.size(); ++i) data[i] = static_cast<u8>(i);
    HPointer bufHP = BytesOps::fromVector(data);
    HPointer sliceHP = BytesOps::slice(alloc.resolve(bufHP), 10, 50);
    HPtr enc = Elm_Kernel_Bytes_encode(
        Elm_Kernel_Bytes_write_bytes(HPtr::fromHPointer(sliceHP)));
    TEST_ASSERT(elm_bytebuffer_len(enc) == 40);
    u8* p = elm_bytebuffer_data(enc);
    for (int i = 0; i < 40; ++i) TEST_ASSERT(p[i] == 10 + i);
}

/// K5: checks that an encoding above the large-object threshold, 8 KiB by default, gives a large Bytes object of the
/// right length. Its bytes are not checked.
static void test_encode_large_routes_large_header() {
    auto& alloc = initAllocator();
    HPtr big = bbFromVec(std::vector<u8>(10000, 0x5A));
    HPtr enc = Elm_Kernel_Bytes_encode(Elm_Kernel_Bytes_write_bytes(big));
    TEST_ASSERT(elm_bytebuffer_len(enc) == 10000);
    TEST_ASSERT(alloc::getTag(alloc.resolve(enc.toHPointer())) == Tag_LargeByteHeader);
}

// ---- K6 to K8: reads -------------------------------------------------------

/// Calls `read` and returns whether it threw `Elm::BytesDecodeFailure`. Any other exception passes through.
///
/// A read that fails throws, and in a program `Bytes.decode` catches the exception. The tests call reads without it, so
/// they catch the exception here.
template <typename F>
static bool readThrowsDecodeFailure(F&& read) {
    try {
        (void)read();
    } catch (const Elm::BytesDecodeFailure&) {
        return true;
    }
    return false;
}

/// K6: checks the pair, new offset then value, that `read_u16` in little-endian order and `read_u8` return, and that
/// both throw when the bytes run out, as `Elm_Kernel_Bytes_decodeFailure` always does.
static void test_decoder_read_primitives() {
    initAllocator();
    HPtr trueLE = HPtr::fromBits(Ex::encodeBoxedBool(true));
    HPtr bb = bbFromVec({0x34, 0x12, 0xFF, 0x00, 0x11});
    HPtr r16 = Elm_Kernel_Bytes_read_u16(trueLE, bb, 0);
    TEST_ASSERT(!isNothing(r16));
    Tuple2* t16 = asTuple(r16);
    TEST_ASSERT(t16->a.i == 2 && t16->b.i == 0x1234);
    HPtr r8 = Elm_Kernel_Bytes_read_u8(bb, 2);
    TEST_ASSERT(!isNothing(r8));
    Tuple2* t8 = asTuple(r8);
    TEST_ASSERT(t8->a.i == 3 && t8->b.i == 0xFF);
    // Only one byte is left at offset 4.
    TEST_ASSERT(readThrowsDecodeFailure([&] { return Elm_Kernel_Bytes_read_u16(trueLE, bb, 4); }));
    TEST_ASSERT(readThrowsDecodeFailure([&] { return Elm_Kernel_Bytes_read_u8(bb, 5); }));
    TEST_ASSERT(readThrowsDecodeFailure([&] { return Elm_Kernel_Bytes_decodeFailure(); }));
}

/// K7: checks that `read_bytes` of 40 bytes returns the new offset and a slice, whose first and last bytes are right. A
/// range of 1 to 31 bytes would be copied instead, which is not tested.
static void test_decoder_read_bytes_slice() {
    auto& alloc = initAllocator();
    std::vector<u8> data(50);
    for (size_t i = 0; i < data.size(); ++i) data[i] = static_cast<u8>(i);
    HPtr bb = bbFromVec(data);
    HPtr r = Elm_Kernel_Bytes_read_bytes(40, bb, 0);
    TEST_ASSERT(!isNothing(r));
    Tuple2* t = asTuple(r);
    TEST_ASSERT(t->a.i == 40);
    void* sliceObj = alloc.resolve(t->b.p);
    TEST_ASSERT(alloc::getTag(sliceObj) == Tag_ByteBufferSlice);
    TEST_ASSERT(BytesOps::getAt(sliceObj, 0) == 0 && BytesOps::getAt(sliceObj, 39) == 39);
}

/// K8: checks that six bytes of UTF-8 with a four-byte sequence in the middle give a String of length 4, because a code
/// point above 0xFFFF takes two UTF-16 units. The units themselves are not checked here.
static void test_decoder_read_string_utf8() {
    auto& alloc = initAllocator();
    HPtr bb = bbFromVec({0x61, 0xF0, 0x9F, 0x98, 0x80, 0x62});
    HPtr r = Elm_Kernel_Bytes_read_string(6, bb, 0);
    TEST_ASSERT(!isNothing(r));
    Tuple2* t = asTuple(r);
    TEST_ASSERT(t->a.i == 6);
    void* strObj = alloc.resolve(t->b.p);
    TEST_ASSERT(StringOps::length(strObj) == 4);
}

// ---- K9, K10, K12, K16 to K18: Strings, Chars and Bytes access --------------

/// K9: checks `Elm_Kernel_String_length` on `""`, a flat String, a slice, and what `makeRope` returns for two flat
/// Strings. The tag of the slice is checked, and that of the last is not.
static void test_string_length_all_forms() {
    auto& alloc = initAllocator();
    TEST_ASSERT(Elm_Kernel_String_length(HPtr::fromHPointer(alloc::emptyString())) == 0);
    TEST_ASSERT(Elm_Kernel_String_length(strFromU16(u"hello")) == 5);
    HPointer base = alloc::allocString(std::u16string(500, u'a'));
    HPointer sliceHP = StringOps::slice(alloc.resolve(base), 100, 300);
    TEST_ASSERT(alloc::getTag(alloc.resolve(sliceHP)) == Tag_StringSlice);
    TEST_ASSERT(Elm_Kernel_String_length(HPtr::fromHPointer(sliceHP)) == 200);
    HPointer l = alloc::allocString(std::u16string(u"foo"));
    HPointer rgt = alloc::allocString(std::u16string(u"bar"));
    alloc.getRootSet().addRoot(&l);
    alloc.getRootSet().addRoot(&rgt);
    HPointer rope = StringOps::makeRope(l, rgt);
    TEST_ASSERT(Elm_Kernel_String_length(HPtr::fromHPointer(rope)) == 6);
    alloc.getRootSet().removeRoot(&rgt);
    alloc.getRootSet().removeRoot(&l);
}

/// K10: checks that `foldl` and `foldr` call their function once for each Char, which is a whole code point, so a
/// surrogate pair counts once. Only the number of calls is checked, not the Chars passed.
static void test_string_foldl_astral_count() {
    initAllocator();
    HPtr closure = eco_alloc_closure_fn(reinterpret_cast<void*>(&countFoldEvaluator), 2, /*result_kind=*/0);
    HPtr acc0 = eco_alloc_int(0);
    std::u16string s;
    s.push_back(u'a');
    s.push_back(0xD83D);
    s.push_back(0xDE00);
    s.push_back(u'b');
    HPtr result = Elm_Kernel_String_foldl(closure, acc0, strFromU16(s));
    TEST_ASSERT(decodeBoxedInt(result) == 3);
    HPtr resultR = Elm_Kernel_String_foldr(closure, eco_alloc_int(0), strFromU16(s));
    TEST_ASSERT(decodeBoxedInt(resultR) == 3);
    // A surrogate without a partner is a Char of its own.
    std::u16string lone;
    lone.push_back(0xD83D);
    lone.push_back(u'a');
    TEST_ASSERT(decodeBoxedInt(Elm_Kernel_String_foldl(closure, eco_alloc_int(0), strFromU16(lone))) == 2);
    TEST_ASSERT(decodeBoxedInt(Elm_Kernel_String_foldr(closure, eco_alloc_int(0), strFromU16(lone))) == 2);
}

/// Returns a copy of the UTF-16 units of the String `str`, which must not be `""`: that is a constant, with no object
/// to resolve.
static std::u16string unitsOf(HPtr str) {
    void* p = Allocator::instance().resolve(str.toHPointer());
    if (!p) return {};
    return StringOps::toStdU16String(p);
}

/// K16: checks nine Char, String, List and Utils kernels, each with a code point above 0xFFFF, which is one Char but
/// two UTF-16 units in a String. The check of `equal_Char` would also pass if only the low 16 bits were compared.
///
/// A Char argument is passed in 64 bits, whose upper half native code leaves unspecified. Some calls here set bits in
/// that half, and check that they are ignored.
static void test_char_code_point_kernels() {
    initAllocator();
    // A code outside 0 to 0x10FFFF gives U+FFFD. A surrogate is passed through.
    TEST_ASSERT(Elm_Kernel_Char_fromCode(-1) == 0xFFFDu);
    TEST_ASSERT(Elm_Kernel_Char_fromCode(0x110000) == 0xFFFDu);
    TEST_ASSERT(Elm_Kernel_Char_fromCode(0x1F600) == 0x1F600u);
    TEST_ASSERT(Elm_Kernel_Char_fromCode(0x10FFFF) == 0x10FFFFu);
    TEST_ASSERT(Elm_Kernel_Char_fromCode(0xD800) == 0xD800u);
    TEST_ASSERT(Elm_Kernel_Char_toCode((0xABCDull << 32) | 0x1F600u) == 0x1F600);
    TEST_ASSERT(Ex::decodeBoxedBool(Elm_Kernel_Utils_lt_Char(0xFFFFu, 0x10000u).toBits()));
    TEST_ASSERT(Ex::decodeBoxedBool(Elm_Kernel_Utils_equal_Char((1ull << 40) | 0x1F600u, 0x1F600u).toBits()));

    std::u16string emojiB;
    emojiB.push_back(0xD83D);
    emojiB.push_back(0xDE00);
    emojiB.push_back(u'b');

    // `cons` writes the Char as a surrogate pair.
    HPtr consd = Elm_Kernel_String_cons(0x1F600u, strFromU16(u"b"));
    TEST_ASSERT(unitsOf(consd) == emojiB);

    // `uncons` takes both units of the pair, so one unit is left.
    HPtr unc = Elm_Kernel_String_uncons(strFromU16(emojiB));
    Custom* just = static_cast<Custom*>(Allocator::instance().resolve(unc.toHPointer()));
    TEST_ASSERT(just != nullptr);
    Tuple2* t = static_cast<Tuple2*>(Allocator::instance().resolve(just->values[0].p));
    TEST_ASSERT(t->a.c == 0x1F600u);
    TEST_ASSERT(static_cast<u64>(t->a.i) == 0x1F600u);  // The upper half of the slot is 0.
    TEST_ASSERT(StringOps::length(Allocator::instance().resolve(t->b.p)) == 1);

    // `reverse` keeps the two units of the pair in order.
    std::u16string aEmojiB;
    aEmojiB.push_back(u'a');
    aEmojiB += emojiB;
    std::u16string bEmojiA;
    bEmojiA.push_back(u'b');
    bEmojiA.push_back(0xD83D);
    bEmojiA.push_back(0xDE00);
    bEmojiA.push_back(u'a');
    TEST_ASSERT(unitsOf(Elm_Kernel_String_reverse(strFromU16(aEmojiB))) == bEmojiA);

    // The head slot holds the code point with the upper half 0.
    HPtr cell = Elm_Kernel_List_cons_Char((0xABCDull << 32) | 0x1F600u,
                                          HPtr::fromHPointer(alloc::listNil()));
    Cons* c = static_cast<Cons*>(Allocator::instance().resolve(cell.toHPointer()));
    TEST_ASSERT(static_cast<u64>(c->head.i) == 0x1F600u);

    // `fromList` writes the astral Char as a surrogate pair. Slot kind 3 is a raw Char.
    HPointer l = alloc::listNil();
    Allocator::instance().getRootSet().addRoot(&l);
    l = alloc::cons(alloc::unboxedChar(u'b'), l, static_cast<u8>(3));
    l = alloc::cons(alloc::unboxedChar(0x1F600u), l, static_cast<u8>(3));
    l = alloc::cons(alloc::unboxedChar(u'a'), l, static_cast<u8>(3));
    TEST_ASSERT(unitsOf(Elm_Kernel_String_fromList(HPtr::fromHPointer(l))) == aEmojiB);
    Allocator::instance().getRootSet().removeRoot(&l);
}

/// K17: checks that Chars are ordered by code point: by the `lt`, `ge` and `compare` kernels for raw Chars, and by the
/// general `compare` on boxed Chars and on lists of Chars.
///
/// The Chars include U+E000 and U+1F600, for which the order of UTF-16 units would be the opposite: the first unit of
/// U+1F600 is 0xD83D.
static void test_char_ordering_kernels() {
    initAllocator();
    const uint32_t R = 0x52, S = 0x53, T = 0x54;
    auto lt = [](uint32_t a, uint32_t b) { return Ex::decodeBoxedBool(Elm_Kernel_Utils_lt_Char(a, b).toBits()); };
    auto ge = [](uint32_t a, uint32_t b) { return Ex::decodeBoxedBool(Elm_Kernel_Utils_ge_Char(a, b).toBits()); };
    auto ord = [](uint64_t enc) { return enc == Kernel::Utils::getOrderLT() ? -1 : enc == Kernel::Utils::getOrderGT() ? 1 : 0; };
    const uint32_t order[] = {R, S, T, 0xE000u, 0x1F600u};
    for (size_t i = 0; i + 1 < sizeof order / sizeof order[0]; i++) {
        TEST_ASSERT(lt(order[i], order[i + 1]) && !lt(order[i + 1], order[i]));
        TEST_ASSERT(ge(order[i + 1], order[i]) && !ge(order[i], order[i + 1]));
        TEST_ASSERT(ord(Elm_Kernel_Utils_compare_Char(order[i], order[i + 1]).toBits()) == -1);
        TEST_ASSERT(ord(Elm_Kernel_Utils_compare_Char(order[i + 1], order[i]).toBits()) == 1);
    }
    // The upper half of an argument is ignored.
    TEST_ASSERT(ord(Elm_Kernel_Utils_compare_Char((1ull << 40) | 0xE000u, 0xE000u).toBits()) == 0);
    TEST_ASSERT(ord(Elm_Kernel_Utils_compare_Char((1ull << 40) | 0xE000u, 0x1F600u).toBits()) == -1);
    auto& rs = Allocator::instance().getRootSet();
    // Two boxed Chars.
    {
        HPointer a = eco_alloc_char(0xE000u).toHPointer();
        rs.addRoot(&a);
        HPointer b = eco_alloc_char(0x1F600u).toHPointer();
        rs.addRoot(&b);
        TEST_ASSERT(ord(Elm_Kernel_Utils_compare(HPtr::fromHPointer(a), HPtr::fromHPointer(b)).toBits()) == -1);
        TEST_ASSERT(ord(Elm_Kernel_Utils_compare(HPtr::fromHPointer(b), HPtr::fromHPointer(a)).toBits()) == 1);
        rs.removeRoot(&b);
        rs.removeRoot(&a);
    }
    // Two lists of raw Chars that differ in the second element.
    {
        HPointer l1 = alloc::listNil(), l2 = alloc::listNil();
        rs.addRoot(&l1);
        rs.addRoot(&l2);
        l1 = alloc::cons(alloc::unboxedChar(0xE000u), l1, static_cast<u8>(3));
        l1 = alloc::cons(alloc::unboxedChar(S), l1, static_cast<u8>(3));
        l2 = alloc::cons(alloc::unboxedChar(0x1F600u), l2, static_cast<u8>(3));
        l2 = alloc::cons(alloc::unboxedChar(S), l2, static_cast<u8>(3));
        TEST_ASSERT(ord(Elm_Kernel_Utils_compare(HPtr::fromHPointer(l1), HPtr::fromHPointer(l2)).toBits()) == -1);
        TEST_ASSERT(ord(Elm_Kernel_Utils_compare(HPtr::fromHPointer(l2), HPtr::fromHPointer(l1)).toBits()) == 1);
        rs.removeRoot(&l2);
        rs.removeRoot(&l1);
    }
    // Two lists, one with a boxed head and one with a raw head, in both argument orders. Elm code never makes such a
    // list, because a Char in a list is always raw. The comparison handles one all the same, so it is built here,
    // inside a scope that turns off the checks of list slots.
    {
        G1SyntheticHeapScope g1Synthetic;
        HPointer boxedHead = eco_alloc_char(0xE000u).toHPointer();
        rs.addRoot(&boxedHead);
        HPointer l1 = alloc::listNil(), l2 = alloc::listNil();
        rs.addRoot(&l1);
        rs.addRoot(&l2);
        l1 = alloc::cons(alloc::boxed(boxedHead), l1, static_cast<u8>(0));
        l2 = alloc::cons(alloc::unboxedChar(0x1F600u), l2, static_cast<u8>(3));
        TEST_ASSERT(ord(Elm_Kernel_Utils_compare(HPtr::fromHPointer(l1), HPtr::fromHPointer(l2)).toBits()) == -1);
        TEST_ASSERT(ord(Elm_Kernel_Utils_compare(HPtr::fromHPointer(l2), HPtr::fromHPointer(l1)).toBits()) == 1);
        rs.removeRoot(&l2);
        rs.removeRoot(&l1);
        rs.removeRoot(&boxedHead);
    }
}

/// K18: checks some mappings of the upper-case and lower-case kernels for Chars and Strings.
///
/// They use Unicode's simple case mapping, which gives one code point for each code point and ignores context. So sharp
/// s and the fi ligature have no upper-case form here, and a sigma at the end of a word gets the ordinary lower-case
/// form.
static void test_case_mapping_kernels() {
    initAllocator();
    TEST_ASSERT(Elm_Kernel_Char_toUpper(0xDF) == 0xDF && Elm_Kernel_Char_toCode(0xDF) == 0xDF);
    TEST_ASSERT(Elm_Kernel_Char_toLocaleUpper(0xDF) == 0xDF);
    TEST_ASSERT(Elm_Kernel_Char_toUpper(0xE9) == 0xC9 && Elm_Kernel_Char_toLower(0x416) == 0x436);
    TEST_ASSERT(Elm_Kernel_Char_toUpper((0xABCDull << 32) | 'a') == 'A');

    TEST_ASSERT(unitsOf(Elm_Kernel_String_toUpper(strFromU16(u"straße"))) == u"STRAßE");
    TEST_ASSERT(unitsOf(Elm_Kernel_String_toUpper(strFromU16(u"ﬁx"))) == u"ﬁX");
    TEST_ASSERT(unitsOf(Elm_Kernel_String_toLower(strFromU16(u"ΟΔΟΣ"))) == u"οδοσ");
    TEST_ASSERT(unitsOf(Elm_Kernel_String_toUpper(strFromU16(u"x\U00010428"))) == u"X\U00010400");
    // The upper-case forms of these two letters are ASCII, so the result has a UTF-8 form if those are turned on.
    HPtr up = Elm_Kernel_String_toUpper(strFromU16(u"ſı"));
    TEST_ASSERT(unitsOf(up) == u"SI");
    if (Allocator::instance().getConfig().utf8_strings_enabled) {
        TEST_ASSERT(StringOps::isUtf8(Allocator::instance().resolve(up.toHPointer())));
    }
    // A word that ends in sigma, cut from a longer String. A range this short is copied, so the input is a flat String.
    HPtr slice = Elm_Kernel_String_slice(1, 3, strFromU16(u"xΑΣx"));
    TEST_ASSERT(unitsOf(slice) == u"ΑΣ");
    TEST_ASSERT(unitsOf(Elm_Kernel_String_toLower(slice)) == u"ασ");
}

/// K12: checks `elm_bytebuffer_len` and `elm_bytebuffer_data` on a small and a large Bytes value, and
/// `elm_bytebuffer_with_data` on the small one. Of the bytes, it checks the first, and the last of the small value.
static void test_elm_bytebuffer_runtime_flat_large() {
    initAllocator();
    HPtr flat = bbFromVec({10, 20, 30});
    TEST_ASSERT(elm_bytebuffer_len(flat) == 3);
    u8* d = elm_bytebuffer_data(flat);
    TEST_ASSERT(d[0] == 10 && d[2] == 30);
    HPtr large = bbFromVec(std::vector<u8>(10000, 0x7E));
    TEST_ASSERT(elm_bytebuffer_len(large) == 10000);
    TEST_ASSERT(elm_bytebuffer_data(large)[0] == 0x7E);
    struct Ctx { u32 len; u8 first; };
    Ctx c{0, 0};
    elm_bytebuffer_with_data(flat, [](const u8* p, u32 n, void* v) {
        Ctx* cc = static_cast<Ctx*>(v);
        cc->len = n;
        cc->first = n ? p[0] : 0;
    }, &c);
    TEST_ASSERT(c.len == 3 && c.first == 10);
}

// ---- K11, K13: the length of a slice ---------------------------------------
//
// A slice is a different heap object from a plain Bytes buffer, so a length function that accepts only the buffer fails
// on it, and may abort the process. These two tests guard against that. Each runs in a child process, so an abort is
// reported as one failed test. The length functions accept a slice, so the tests are expected to pass, although their
// names say that they fail.

/// Resets the heap and returns a slice of 40 bytes, those from 10 up to 50 of a 64-byte Bytes value. It is not rooted.
static HPtr makeByteSlice() {
    auto& alloc = initAllocator();
    std::vector<u8> data(64);
    for (size_t i = 0; i < data.size(); ++i) data[i] = static_cast<u8>(i);
    HPointer bufHP = BytesOps::fromVector(data);
    HPointer sliceHP = BytesOps::slice(alloc.resolve(bufHP), 10, 50);
    return HPtr::fromHPointer(sliceHP);
}

/// K11: checks that `elm_bytebuffer_len` of a 40-byte slice is 40.
static void test_elm_bytebuffer_len_on_slice() {
    HPtr slice = makeByteSlice();
    TEST_ASSERT(elm_bytebuffer_len(slice) == 40);
}

/// K13: checks that `Elm_Kernel_Bytes_width` of a 40-byte slice is 40. The result is a raw number, although its C type
/// is `HPtr`.
static void test_bytes_width_on_slice() {
    HPtr slice = makeByteSlice();
    int64_t w = static_cast<int64_t>(Elm_Kernel_Bytes_width(slice).toBits());
    TEST_ASSERT(w == 40);
}

// ---- K8b: the result of read_string ----------------------------------------
//
// A read of n bytes as a String must succeed exactly when those n bytes are complete, valid UTF-8, and must not use any
// byte outside them. The table below gives the expected result for a number of byte strings, and each is read from
// three kinds of source, `GoldenShape`, that differ in what follows the bytes.

/// A byte string to decode as UTF-8, and the expected result.
struct DecodeGolden {
    const char* name;
    std::vector<u8> prefix;   ///< The bytes to decode, all of them.
    bool nothing;             ///< Whether the read must fail.
    std::vector<u16> units;   ///< The expected UTF-16 units. Empty if the read must fail.
};

/// The kind of Bytes value the bytes of a `DecodeGolden` are read from.
///
/// `Padded` has four zero bytes after them. `Unpadded` ends with them, so a decoder that reads too far leaves the
/// value. `Slice` is a slice that ends with them, and in its base three 0x80 bytes follow, which a decoder that reads
/// too far could take as the rest of a truncated sequence.
enum class GoldenShape { Padded, Unpadded, Slice };

/// Returns the name of `s` for messages. The text is a string constant.
static const char* goldenShapeName(GoldenShape s) {
    switch (s) {
        case GoldenShape::Padded: return "padded";
        case GoldenShape::Unpadded: return "unpadded";
        case GoldenShape::Slice: return "slice";
    }
    return "?";
}

/// The number of `A` bytes put before the bytes to decode in the `Slice` shape. It is the least length for which
/// `alloc::makeByteBufferSlice` makes a slice and not a copy, `alloc::MAKE_BYTEBUFFER_SLICE_MIN_LEN`.
static constexpr size_t kSliceFiller = 32;

/// Reads all of `prefix` as a String from a source of shape `shape`. Returns false if the read throws
/// `Elm::BytesDecodeFailure`, and otherwise true, with the UTF-16 units of the String in `outUnits`.
///
/// On failure `outUnits` is unchanged. In the `Slice` shape the filler is read too, and its units are left out of
/// `outUnits` without being checked. Throws, as a failed test, if the source of that shape is not a slice, if the read
/// returns Nothing, or if the offset it returns is not the number of bytes asked for.
static bool decodeGoldenUnits(const std::vector<u8>& prefix, GoldenShape shape,
                              std::vector<u16>& outUnits) {
    HPtr src;
    int64_t len = static_cast<int64_t>(prefix.size());
    size_t skip = 0;
    if (shape == GoldenShape::Padded) {
        std::vector<u8> padded = prefix;
        padded.insert(padded.end(), {0, 0, 0, 0});
        src = bbFromVec(padded);
    } else if (shape == GoldenShape::Unpadded) {
        src = bbFromVec(prefix);
    } else {
        std::vector<u8> parent(kSliceFiller, 'A');
        parent.insert(parent.end(), prefix.begin(), prefix.end());
        parent.insert(parent.end(), {0x80, 0x80, 0x80});
        HPointer parentHp = BytesOps::fromVector(parent);
        HPointer sliceHp = alloc::makeByteBufferSlice(
            parentHp, 0, static_cast<u32>(kSliceFiller + prefix.size()));
        TEST_ASSERT(alloc::getTag(Allocator::instance().resolve(sliceHp)) ==
                    Tag_ByteBufferSlice);
        src = HPtr::fromHPointer(sliceHp);
        len += static_cast<int64_t>(kSliceFiller);
        skip = kSliceFiller;
    }
    HPtr r;
    try {
        r = Elm_Kernel_Bytes_read_string(len, src, 0);
    } catch (const Elm::BytesDecodeFailure&) {
        return false;
    }
    TEST_ASSERT(!isNothing(r));
    Tuple2* t = asTuple(r);
    TEST_ASSERT(t->a.i == len);
    void* strObj = Allocator::instance().resolve(t->b.p);
    size_t n = StringOps::length(strObj);
    outUnits.clear();
    for (size_t i = skip; i < n; ++i) outUnits.push_back(StringOps::charAt(strObj, i));
    return true;
}

/// Builds the table of byte strings that K8b and K8d decode. In a row's name, `u` stands before a code point, and
/// `trunc` means a truncated sequence, with its full length. `overlong` is a sequence longer than its code point needs,
/// with its length, and `bad_cont` one with a wrong second byte.
static std::vector<DecodeGolden> decodeGoldenBattery() {
    return {
        // Valid ASCII, below, at and above 32 bytes, the length from which a view is made instead of a copy
        {"ascii_1",   {'x'}, false, {'x'}},
        {"ascii_5",   {'h','e','l','l','o'}, false, {'h','e','l','l','o'}},
        {"ascii_31",  std::vector<u8>(31, 'a'), false, std::vector<u16>(31, u'a')},
        {"ascii_32",  std::vector<u8>(32, 'b'), false, std::vector<u16>(32, u'b')},
        {"ascii_33",  std::vector<u8>(33, 'c'), false, std::vector<u16>(33, u'c')},
        // Valid, not ASCII: mostly the first and last code points of each sequence length
        {"u0080",     {0xC2, 0x80}, false, {0x0080}},
        {"u07FF",     {0xDF, 0xBF}, false, {0x07FF}},
        {"u0800",     {0xE0, 0xA0, 0x80}, false, {0x0800}},
        {"uFFFF",     {0xEF, 0xBF, 0xBF}, false, {0xFFFF}},
        {"u10000",    {0xF0, 0x90, 0x80, 0x80}, false, {0xD800, 0xDC00}},
        {"u10FFFF",   {0xF4, 0x8F, 0xBF, 0xBF}, false, {0xDBFF, 0xDFFF}},
        {"mixed_astral", {'A', 0xF0, 0x9F, 0x98, 0x80, 'B'}, false,
                         {u'A', 0xD83D, 0xDE00, u'B'}},
        // Invalid
        {"bare_cont",     {0x80}, true, {}},
        {"bare_cont_bf",  {0xBF}, true, {}},
        {"lead_f8",       {0xF8}, true, {}},
        {"lead_ff",       {0xFF}, true, {}},
        {"cont_then_abc", {0x80, 'A', 'B', 'C'}, true, {}},
        {"trunc_2",       {0xC2}, true, {}},
        {"trunc_3",       {0xE2, 0x82}, true, {}},
        {"trunc_3_lead",  {0xE2}, true, {}},
        {"trunc_4",       {0xF0, 0x9F, 0x98}, true, {}},
        {"trunc_4_lead",  {0xF0}, true, {}},
        {"trunc_4_two",   {0xF0, 0x9F}, true, {}},
        {"ascii_trunc_2", {'A', 0xC3}, true, {}},
        {"ascii_trunc_4", {'A', 0xF0, 0x9F, 0x98}, true, {}},
        {"overlong_2",    {0xC0, 0x80}, true, {}},
        {"overlong_3",    {0xE0, 0x80, 0x80}, true, {}},
        {"overlong_4",    {0xF0, 0x80, 0x80, 0x80}, true, {}},
        {"surrogate",     {0xED, 0xA0, 0x80}, true, {}},
        {"gt_10FFFF",     {0xF4, 0x90, 0x80, 0x80}, true, {}},
        {"bad_cont",      {0xC2, 0x00}, true, {}},
        {"bad_cont_mid",  {0xC3, 'A'}, true, {}},
    };
}

/// K8b: checks that `read_string` gives the expected failure or units for each row of the table, in each of the three
/// shapes. A difference from the table does not stop the test: those found are reported in one failure at the end,
/// unless a check inside `decodeGoldenUnits` fails first.
///
/// If the environment variable `W0_CAPTURE_GOLDENS` is set, it prints the results instead of comparing them with the
/// table. Only the checks inside `decodeGoldenUnits` can fail then.
static void test_decoder_read_string_goldens() {
    initAllocator();
    std::vector<DecodeGolden> battery = decodeGoldenBattery();

    bool CAPTURE = std::getenv("W0_CAPTURE_GOLDENS") != nullptr;
    std::string failures;
    for (GoldenShape shape : {GoldenShape::Padded, GoldenShape::Unpadded, GoldenShape::Slice}) {
        for (auto& g : battery) {
            std::vector<u16> units;
            bool ok = decodeGoldenUnits(g.prefix, shape, units);
            if (CAPTURE) {
                std::cout << "WGOLDEN|" << goldenShapeName(shape) << "|" << g.name << "|"
                          << (ok ? "SOME" : "NOTHING") << "|len=" << units.size()
                          << "|";
                for (u16 u : units) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "%04X ", u);
                    std::cout << buf;
                }
                std::cout << std::endl;
                continue;
            }
            auto fail = [&](const char* what, size_t i, unsigned got, unsigned want) {
                char buf[200];
                std::snprintf(buf, sizeof buf, "\n  [%s] golden %s: %s at %zu: got %04X, want %04X",
                              goldenShapeName(shape), g.name, what, i, got, want);
                failures += buf;
            };
            if (ok != !g.nothing) {
                fail("Just/Nothing", 0, ok, !g.nothing);
                continue;
            }
            if (ok) {
                if (units.size() != g.units.size()) {
                    fail("length", 0, static_cast<unsigned>(units.size()),
                         static_cast<unsigned>(g.units.size()));
                    continue;
                }
                for (size_t i = 0; i < units.size(); ++i) {
                    if (units[i] != g.units[i]) fail("code unit", i, units[i], g.units[i]);
                }
            }
        }
    }
    if (!failures.empty()) TEST_FAIL(("read_string goldens diverged:" + failures).c_str());
}

// ---- K8d: read_string and compiled decoders ---------------------------------

/// K8d: checks that `elm_utf8_decode` and `read_string` agree on each row of the table, on whether the read fails and
/// on the units. A row where they differ does not stop the test: those found are reported in one failure at the end,
/// unless a check inside `decodeGoldenUnits` fails first.
///
/// The compiler turns some decoders into code that calls `elm_utf8_decode`, and leaves the rest to `read_string`. A
/// program must get the same result either way. `elm_utf8_decode` returns the word 0 for invalid UTF-8 and does not
/// throw.
static void test_decoder_read_string_agrees_with_fused() {
    initAllocator();
    std::string failures;
    for (auto& g : decodeGoldenBattery()) {
        // The bytes start at offset 1, after a byte that is never valid UTF-8, so that a decoder which ignores the
        // offset fails on the valid rows.
        HPtr buf = elm_alloc_bytebuffer(static_cast<u32>(g.prefix.size() + 1));
        u8* data = elm_bytebuffer_data(buf);
        data[0] = 0xFF;
        if (!g.prefix.empty()) std::memcpy(data + 1, g.prefix.data(), g.prefix.size());
        HPtr fused = elm_utf8_decode(buf, 1, static_cast<u32>(g.prefix.size()));
        bool fusedOk = fused.toBits() != 0;
        std::vector<u16> fusedUnits;
        if (fusedOk) {
            void* s = Allocator::instance().resolve(fused.toHPointer());
            size_t n = StringOps::length(s);
            for (size_t i = 0; i < n; ++i) fusedUnits.push_back(StringOps::charAt(s, i));
        }
        std::vector<u16> kernelUnits;
        bool kernelOk = decodeGoldenUnits(g.prefix, GoldenShape::Unpadded, kernelUnits);
        if (fusedOk != kernelOk) {
            failures += std::string("\n  ") + g.name + ": fused " +
                        (fusedOk ? "Just" : "Nothing") + ", kernel " +
                        (kernelOk ? "Just" : "Nothing");
        } else if (fusedOk && fusedUnits != kernelUnits) {
            failures += std::string("\n  ") + g.name + ": code units differ";
        }
    }
    if (!failures.empty())
        TEST_FAIL(("kernel read_string disagrees with fused elm_utf8_decode:" + failures).c_str());
}

// ---- K8c: the form of a decoded String --------------------------------------

/// Reads `length` bytes at `offset` in `srcBuf` as a String, and checks that its heap tag is `expectTag` and its text,
/// in UTF-8, is `expectContent`. `bytesVec` is not used. A read that fails throws `Elm::BytesDecodeFailure` out of this
/// function.
static void expectDecodeTag(const std::vector<u8>& bytesVec, int64_t length,
                            HPtr srcBuf, int64_t offset, Tag expectTag,
                            const std::string& expectContent) {
    HPtr r = Elm_Kernel_Bytes_read_string(length, srcBuf, offset);
    TEST_ASSERT(!isNothing(r));
    Tuple2* t = asTuple(r);
    void* strObj = Allocator::instance().resolve(t->b.p);
    TEST_ASSERT(alloc::getTag(strObj) == expectTag);
    TEST_ASSERT(StringOps::toStdString(strObj) == expectContent);
    (void)bytesVec;
}

/// K8c: checks which heap form `read_string` gives a String, by whether the bytes are ASCII, their number, the kind of
/// source, and whether the UTF-8 forms are turned on.
///
/// The case with a non-ASCII character checks only the tag and the length. The last case resets the heap with the UTF-8
/// forms turned off.
static void test_decoder_read_string_representation() {
    auto& alloc = initAllocator();

    // ASCII, 40 bytes: a view, which shares the source's bytes.
    {
        std::vector<u8> v(40, 'a');
        HPtr bb = bbFromVec(v);
        expectDecodeTag(v, 40, bb, 0, Tag_StringUtf8View, std::string(40, 'a'));
    }
    // ASCII, 5 bytes: a leaf, which holds a copy.
    {
        std::vector<u8> v = {'h','e','l','l','o'};
        HPtr bb = bbFromVec(v);
        expectDecodeTag(v, 5, bb, 0, Tag_StringUtf8Leaf, "hello");
    }
    // ASCII on both sides of the limit, `HeapConfig::utf8_view_min_len`, which is 32 by default.
    {
        std::vector<u8> v31(31, 'x'); HPtr b31 = bbFromVec(v31);
        expectDecodeTag(v31, 31, b31, 0, Tag_StringUtf8Leaf, std::string(31, 'x'));
        std::vector<u8> v32(32, 'y'); HPtr b32 = bbFromVec(v32);
        expectDecodeTag(v32, 32, b32, 0, Tag_StringUtf8View, std::string(32, 'y'));
    }
    // Not ASCII: UTF-16, although the bytes are more than the limit.
    {
        std::vector<u8> v(40, 'a');
        v[10] = 0xC3; v[11] = 0xA9;  // U+00E9
        HPtr bb = bbFromVec(v);
        // The two bytes of U+00E9 become one unit, so 40 bytes give 39.
        HPtr r = Elm_Kernel_Bytes_read_string(40, bb, 0);
        TEST_ASSERT(!isNothing(r));
        void* s = alloc.resolve(asTuple(r)->b.p);
        TEST_ASSERT(alloc::getTag(s) == Tag_String);
        TEST_ASSERT(StringOps::length(s) == 39);
    }
    // From a slice, which covers 60 bytes from offset 10. The first 50 of them are read.
    {
        std::vector<u8> v(100, 'a');
        for (size_t i = 0; i < 100; ++i) v[i] = static_cast<u8>('A' + (i % 26));
        HPtr bb = bbFromVec(v);
        HPointer sliceHP = alloc::makeByteBufferSlice(bb.toHPointer(), 10, 60);
        TEST_ASSERT(alloc::getTag(alloc.resolve(sliceHP)) == Tag_ByteBufferSlice);
        std::string expect((const char*)v.data() + 10, 50);
        expectDecodeTag(v, 50, HPtr::fromHPointer(sliceHP), 0,
                        Tag_StringUtf8View, expect);
    }
    // From a large Bytes value.
    {
        std::vector<u8> v(9000, 0);
        for (size_t i = 0; i < v.size(); ++i) v[i] = static_cast<u8>('a' + (i % 26));
        HPtr bb = bbFromVec(v);
        TEST_ASSERT(alloc::getTag(alloc.resolve(bb.toHPointer())) == Tag_LargeByteHeader);
        std::string expect((const char*)v.data(), 100);
        expectDecodeTag(v, 100, bb, 0, Tag_StringUtf8View, expect);
    }
    // With the UTF-8 forms turned off: UTF-16, although the bytes are ASCII.
    {
        HeapConfig cfg;
        cfg.utf8_strings_enabled = false;
        auto& a2 = initAllocator(cfg);
        std::vector<u8> v(40, 'a');
        HPtr bb = bbFromVec(v);
        HPtr r = Elm_Kernel_Bytes_read_string(40, bb, 0);
        void* s = a2.resolve(asTuple(r)->b.p);
        TEST_ASSERT(alloc::getTag(s) == Tag_String);
        TEST_ASSERT(StringOps::toStdString(s) == std::string(40, 'a'));
    }
}

}  // namespace

// ---- K14, K15: integer division and shift counts ---------------------------
//
// Native code often divides and shifts inline instead of calling these kernels, and both must give the same results.
// These tests check only the kernels. In C++ the edge cases are undefined behaviour unless the kernels guard against
// them, and an unguarded division can end the process with a signal. The edge-case operands are volatile so that the
// compiler cannot work out the results in advance.

/// K14: checks that division by 0 gives 0 for `idiv`, `remainderBy` and `modBy`; that dividing the smallest Int by -1
/// wraps to itself, with a remainder of 0; and that, for -7 and a positive divisor, `idiv` and `remainderBy` truncate
/// while `modBy` gives a positive result. A negative modulus other than -1 is not tested. `modBy 0` giving 0 is
/// intended.
static void test_kernel_int_division_total() {
    volatile int64_t minInt = INT64_MIN, neg1 = -1, zero = 0, seven = 7;
    TEST_ASSERT(Elm_Kernel_Basics_idiv(minInt, neg1) == INT64_MIN);
    TEST_ASSERT(Elm_Kernel_Basics_idiv(seven, neg1) == -7);
    TEST_ASSERT(Elm_Kernel_Basics_idiv(seven, zero) == 0);
    TEST_ASSERT(Elm_Kernel_Basics_idiv(-seven, 2) == -3);
    TEST_ASSERT(Elm_Kernel_Basics_remainderBy(neg1, minInt) == 0);
    TEST_ASSERT(Elm_Kernel_Basics_remainderBy(zero, seven) == 0);
    TEST_ASSERT(Elm_Kernel_Basics_remainderBy(4, -seven) == -3);
    TEST_ASSERT(Elm_Kernel_Basics_modBy(neg1, minInt) == 0);
    TEST_ASSERT(Elm_Kernel_Basics_modBy(4, -seven) == 1);
    TEST_ASSERT(Elm_Kernel_Basics_modBy(zero, seven) == 0);
}

/// K15: checks the three shifts with counts of 64 and 65, and the left shift also with 100 and -1.
///
/// The results show that the left shift and the zero-filling right shift take these counts modulo 64. `shiftRightBy` is
/// applied only to -1, which stays -1 for any count from 0 to 63, so its checks do not show which count was used.
static void test_kernel_shift_count_mod_64() {
    volatile int64_t c64 = 64, c65 = 65, c100 = 100, cm1 = -1, one = 1, neg1 = -1;
    TEST_ASSERT(Elm_Kernel_Bitwise_shiftLeftBy(c64, one) == 1);
    TEST_ASSERT(Elm_Kernel_Bitwise_shiftLeftBy(c65, one) == 2);
    TEST_ASSERT(Elm_Kernel_Bitwise_shiftLeftBy(c100, one) == (int64_t{1} << 36));
    TEST_ASSERT(Elm_Kernel_Bitwise_shiftLeftBy(cm1, one) == INT64_MIN);
    TEST_ASSERT(Elm_Kernel_Bitwise_shiftRightBy(c64, neg1) == -1);
    TEST_ASSERT(Elm_Kernel_Bitwise_shiftRightBy(c65, neg1) == -1);
    TEST_ASSERT(Elm_Kernel_Bitwise_shiftRightZfBy(c64, neg1) == UINT64_MAX);
    TEST_ASSERT(Elm_Kernel_Bitwise_shiftRightZfBy(c65, neg1) == static_cast<uint64_t>(INT64_MAX));
}

/// K19: checks how the kernels order Floats and convert them to Int.
///
/// - `compare` is a total order, in which NaN equals NaN and is above every number, and -0 equals +0.
/// - `lt`, `gt` and `ge` on two boxed Floats follow IEEE 754, so they are false when one is NaN.
/// - `round` takes a tie towards positive infinity.
/// - A conversion gives 0 for NaN, and the nearest Int for a number outside the Int range.
///
/// `floor` and `ceiling` are tested only on NaN and, for `floor`, negative infinity. Inline native code has its own
/// versions of these operations, which are not tested here; `test/eco-divergence/src/FloatIeeeSemanticsTest.elm` tests
/// Float semantics in compiled programs.
static void test_float_kernels_semantics() {
    initAllocator();
    auto ord = [](uint64_t enc) {
        return enc == Kernel::Utils::getOrderLT() ? -1 : enc == Kernel::Utils::getOrderGT() ? 1 : 0;
    };
    const double nan = std::nan("");
    TEST_ASSERT(ord(Elm_Kernel_Utils_compare_Float(nan, 1.0).toBits()) == 1);
    TEST_ASSERT(ord(Elm_Kernel_Utils_compare_Float(1.0, nan).toBits()) == -1);
    TEST_ASSERT(ord(Elm_Kernel_Utils_compare_Float(nan, nan).toBits()) == 0);
    TEST_ASSERT(ord(Elm_Kernel_Utils_compare_Float(-0.0, 0.0).toBits()) == 0);
    TEST_ASSERT(ord(Elm_Kernel_Utils_compare_Float(1.0, 2.0).toBits()) == -1);
    TEST_ASSERT(ord(Elm_Kernel_Utils_compare_Float(2.0, 2.0).toBits()) == 0);
    // Two boxed Floats, one of them NaN.
    {
        auto& A = Allocator::instance();
        HPointer a = eco_alloc_float(nan).toHPointer();
        A.getRootSet().addRoot(&a);
        HPointer b = eco_alloc_float(1.0).toHPointer();
        A.getRootSet().addRoot(&b);
        TEST_ASSERT(ord(Elm_Kernel_Utils_compare(HPtr::fromHPointer(a), HPtr::fromHPointer(b)).toBits()) == 1);
        TEST_ASSERT(ord(Elm_Kernel_Utils_compare(HPtr::fromHPointer(b), HPtr::fromHPointer(a)).toBits()) == -1);
        TEST_ASSERT(!Kernel::Utils::lt(A.resolve(b), A.resolve(a)));
        TEST_ASSERT(!Kernel::Utils::gt(A.resolve(a), A.resolve(b)));
        TEST_ASSERT(!Kernel::Utils::ge(A.resolve(a), A.resolve(a)));
        A.getRootSet().removeRoot(&b);
        A.getRootSet().removeRoot(&a);
    }
    TEST_ASSERT(Elm_Kernel_Basics_round(2.5) == 3);
    TEST_ASSERT(Elm_Kernel_Basics_round(-2.5) == -2);
    TEST_ASSERT(Elm_Kernel_Basics_round(-0.5) == 0);
    TEST_ASSERT(Elm_Kernel_Basics_round(-1.5) == -1);
    TEST_ASSERT(Elm_Kernel_Basics_round(0.49999999999999994) == 0);
    TEST_ASSERT(Elm_Kernel_Basics_round(4503599627370495.5) == 4503599627370496);
    TEST_ASSERT(Elm_Kernel_Basics_round(-2.7) == -3);
    const double inf = std::numeric_limits<double>::infinity();
    const int64_t hi = std::numeric_limits<int64_t>::max();
    const int64_t lo = std::numeric_limits<int64_t>::min();
    TEST_ASSERT(Elm_Kernel_Basics_round(nan) == 0);
    TEST_ASSERT(Elm_Kernel_Basics_floor(nan) == 0);
    TEST_ASSERT(Elm_Kernel_Basics_ceiling(nan) == 0);
    TEST_ASSERT(Elm_Kernel_Basics_truncate(nan) == 0);
    TEST_ASSERT(Elm_Kernel_Basics_round(inf) == hi);
    TEST_ASSERT(Elm_Kernel_Basics_floor(-inf) == lo);
    TEST_ASSERT(Elm_Kernel_Basics_truncate(1e20) == hi);
    TEST_ASSERT(Elm_Kernel_Basics_truncate(-1e20) == lo);
    TEST_ASSERT(Elm_Kernel_Basics_truncate(3e10) == 30000000000LL);
    TEST_ASSERT(Elm_Kernel_Basics_truncate(-2.9) == -2);
}

void registerKernelExportsTests(Testing::TestSuite& suite) {
    suite.add(Testing::UnitTest("K19 Float compare, round and conversion kernels (total order, ties up, saturating)", test_float_kernels_semantics));
    suite.add(Testing::UnitTest("K14 kernel integer division is total (CGEN_084)", test_kernel_int_division_total));
    suite.add(Testing::UnitTest("K15 kernel shift count mod 64 (CGEN_085)", test_kernel_shift_count_mod_64));
    suite.add(Testing::UnitTest("K17 Char ordering at the kernel boundary (KERN_008)", test_char_ordering_kernels));
    suite.add(Testing::UnitTest("K18 Char and String case mapping (Unicode simple case mapping)", test_case_mapping_kernels));
    suite.add(Testing::UnitTest("K1 encoder size matches write", test_encoder_size_matches_write));
    suite.add(Testing::UnitTest("K2 encoder endianness bytes", test_encoder_endianness_bytes));
    suite.add(Testing::UnitTest("K3 encoder utf8 astral", test_encoder_utf8_astral));
    suite.add(Testing::UnitTest("K4 encoder embeds slice", test_encoder_embeds_slice));
    suite.add(Testing::UnitTest("K5 encode large routes large header", test_encode_large_routes_large_header));
    suite.add(Testing::UnitTest("K6 decoder read primitives", test_decoder_read_primitives));
    suite.add(Testing::UnitTest("K7 decoder read_bytes -> slice", test_decoder_read_bytes_slice));
    suite.add(Testing::UnitTest("K8 decoder read_string utf8", test_decoder_read_string_utf8));
    suite.add(Testing::UnitTest("K8b decoder read_string goldens", test_decoder_read_string_goldens));
    suite.add(Testing::UnitTest("K8d decoder read_string agrees with fused", test_decoder_read_string_agrees_with_fused));
    suite.add(Testing::UnitTest("K8c decoder read_string representation", test_decoder_read_string_representation));
    suite.add(Testing::UnitTest("K9 string length all forms", test_string_length_all_forms));
    suite.add(Testing::UnitTest("K10 string foldl/foldr astral code-point count", test_string_foldl_astral_count));
    suite.add(Testing::UnitTest("K16 Char is a 32-bit code point at the kernel ABI", test_char_code_point_kernels));
    suite.add(Testing::UnitTest("K12 elm_bytebuffer runtime flat+large", test_elm_bytebuffer_runtime_flat_large));
}

void registerKernelExportsCrasherTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite) {
    suite.add(Testing::TestCase("K11 elm_bytebuffer_len on slice [fail-now F3]", test_elm_bytebuffer_len_on_slice));
    suite.add(Testing::TestCase("K13 Bytes.width on slice [fail-now F3]", test_bytes_width_on_slice));
}
