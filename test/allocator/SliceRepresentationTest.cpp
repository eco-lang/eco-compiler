// A Bytes value and a String each have several heap forms, and an operation or a collector that handles only the
// simplest of them returns wrong contents or corrupts the heap. Most of these tests use the other forms; those of
// encoding, decoding and hashing use only the simplest.
//
// The simplest form is a *leaf*, one object that holds the bytes, or the text as UTF-16 units, itself. The others
// here are:
//
// - a *slice*, an object that names a range of another value, its *base*, by an offset and a length;
// - a *large* value, a header object whose contents are in a separate body, which `alloc::allocString` and
//   `BytesOps::fromVector` make once a leaf would reach the large-object threshold, 8 KiB by default;
// - a *rope*, Strings only, which joins two other Strings.
//
// Each test starts with a fresh heap from `initAllocator`, in the default configuration unless the variable
// `ECO_TEST_MINOR_THREADS` changes it, and builds its own values: byte buffers of 64 bytes, in most of which byte
// `i` is `i`, large buffers of 9,000 or 10,000 bytes, UTF-16 Strings, and a few short values. A 64-byte buffer is
// sliced from byte 10 up to but not including byte 50.
//
// What the tests check:
//
// - Byte slices: the tag and length of a slice; that a slice of a slice refers to the leaf; reads through the offset,
//   and -1 for a read just past the end; and that `getObjectSize` gives the size of the whole slice object.
// - Large buffers: the tag, length and contents, a slice of one, and joining two.
// - Collection of the other forms: a rope, a String slice, a large String and a large buffer after one minor
//   collection and a mark-and-sweep.
// - Encoding and decoding: a two-byte and a three-byte UTF-8 sequence, 32-bit integers in both byte orders, and
//   whether decoding an unsigned integer gives `Nothing` inside and past the end of a buffer.
// - Hashing: two buffers that differ in one byte hash differently.
// - Strings: the length and one or two characters of a leaf, a large String, a slice and a rope, the text of the leaf
//   and the rope, and only the length of the text of the other two; and comparison of leaves with each other and with
//   a slice.
// - Collection of byte slices: a slice after a minor collection, alone and with another live buffer, and after enough
//   minor collections to promote it followed by a mark-and-sweep.
//
// The last group guards against one fault. If the collector took a byte slice to be only as big as its header, 8 bytes
// and not 24, it would copy neither the base nor the offset, and a walk from object to object would lose its place.
// That can abort the process, so these cases are registered in a suite that runs each in a process of its own. They,
// and the `getObjectSize` test, are expected to pass, although their names say `[fail-now F1]`.
//
// Among what is not tested: the UTF-8 String forms; the value inside a decoded `Just`; surrogate pairs; equality of
// two distinct buffers; and promotion to the old generation of a rope, a String slice or a large value.

#include "SliceRepresentationTest.hpp"
#include "../../runtime/src/allocator/AllocatorCommon.hpp"
#include "../../runtime/src/allocator/Heap.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../runtime/src/allocator/BytesOps.hpp"
#include "../../runtime/src/allocator/StringOps.hpp"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "TestHelpers.hpp"
#include "../TestSuite.hpp"
#include <string>
#include <vector>

using namespace Elm;

namespace {

/// Returns whether `a` and `b` are the same word, bit for bit. `Nothing` is an embedded constant, so comparing with it
/// tells `Nothing` from a `Just`.
static bool sameHP(HPointer a, HPointer b) {
    return HPtr::fromHPointer(a).toBits() == HPtr::fromHPointer(b).toBits();
}

// ---------------------------------------------------------------------------
// Byte slices and large buffers
// ---------------------------------------------------------------------------

/// Checks that a 40-byte range of a leaf is a slice object of length 40. A range of fewer than
/// `alloc::MAKE_BYTEBUFFER_SLICE_MIN_LEN` bytes would be copied instead.
static void test_bytebuffer_slice_tag() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator();
    std::vector<u8> data(64);
    for (size_t i = 0; i < data.size(); ++i) data[i] = static_cast<u8>(i);
    HPointer buf = BytesOps::fromVector(data);
    HPointer sliceHP = BytesOps::slice(alloc.resolve(buf), 10, 50);
    void* sliceObj = alloc.resolve(sliceHP);
    TEST_ASSERT(alloc::getTag(sliceObj) == Tag_ByteBufferSlice);
    TEST_ASSERT(BytesOps::length(sliceObj) == 40);
}

/// Checks that a slice of a slice has the right bytes, refers to the leaf and not to the first slice, and has the sum
/// of the two offsets.
static void test_bytebuffer_slice_of_slice_collapses() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator();
    std::vector<u8> data(64);
    for (size_t i = 0; i < data.size(); ++i) data[i] = static_cast<u8>(i);
    HPointer buf = BytesOps::fromVector(data);
    HPointer sliceHP = BytesOps::slice(alloc.resolve(buf), 10, 50);
    HPointer slice2HP = BytesOps::slice(alloc.resolve(sliceHP), 2, 38);  // Bytes 12 to 47 of `buf`.
    void* s2 = alloc.resolve(slice2HP);
    TEST_ASSERT(alloc::getTag(s2) == Tag_ByteBufferSlice);
    std::vector<u8> want;
    for (int i = 12; i < 48; ++i) want.push_back(static_cast<u8>(i));
    TEST_ASSERT(BytesOps::toVector(s2) == want);
    ElmByteBufferSlice* slc = static_cast<ElmByteBufferSlice*>(s2);
    TEST_ASSERT(alloc::getTag(alloc.resolve(slc->base)) == Tag_ByteBuffer);
    TEST_ASSERT(slc->offset == 12);
}

/// Checks that `getAt` and `toVector` read the bytes of a slice from its offset on, and that `getAt` gives -1 for the
/// index just past the end of the slice, although the leaf has a byte there.
static void test_bytebuffer_slice_reads_through_offset() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator();
    std::vector<u8> data(64);
    for (size_t i = 0; i < data.size(); ++i) data[i] = static_cast<u8>(i);
    HPointer buf = BytesOps::fromVector(data);
    void* sliceObj = alloc.resolve(BytesOps::slice(alloc.resolve(buf), 10, 50));
    for (int i = 0; i < 40; ++i) {
        TEST_ASSERT(BytesOps::getAt(sliceObj, i) == 10 + i);
    }
    TEST_ASSERT(BytesOps::getAt(sliceObj, 40) == -1);
    std::vector<u8> want;
    for (int i = 10; i < 50; ++i) want.push_back(static_cast<u8>(i));
    TEST_ASSERT(BytesOps::toVector(sliceObj) == want);
}

/// Checks the tag, length, one byte and the whole contents of a large buffer, and the tag, length and first byte of a
/// slice of it. `equal` is given the same buffer twice, so only its answer for identical arguments is checked.
static void test_large_bytebuffer_ops() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator();
    std::vector<u8> data(10000);
    for (size_t i = 0; i < data.size(); ++i) data[i] = static_cast<u8>(i & 0xFF);
    HPointer buf = BytesOps::fromVector(data);
    void* bufObj = alloc.resolve(buf);
    TEST_ASSERT(alloc::getTag(bufObj) == Tag_LargeByteHeader);
    TEST_ASSERT(BytesOps::length(bufObj) == 10000);
    TEST_ASSERT(BytesOps::getAt(bufObj, 5000) == (5000 & 0xFF));
    TEST_ASSERT(BytesOps::toVector(bufObj) == data);
    TEST_ASSERT(BytesOps::equal(bufObj, bufObj));
    HPointer sliceHP = BytesOps::slice(alloc.resolve(buf), 100, 5000);
    void* sliceObj = alloc.resolve(sliceHP);
    TEST_ASSERT(alloc::getTag(sliceObj) == Tag_ByteBufferSlice);
    TEST_ASSERT(BytesOps::length(sliceObj) == 4900);
    TEST_ASSERT(BytesOps::getAt(sliceObj, 0) == (100 & 0xFF));
}

/// Checks the length of two large buffers joined, and the first and last byte of each part. The other bytes and the
/// form of the result are not checked.
static void test_large_bytebuffer_append() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator();
    HPointer ha = BytesOps::fromVector(std::vector<u8>(9000, 0xAA));
    HPointer hb = BytesOps::fromVector(std::vector<u8>(9000, 0xBB));
    alloc.getRootSet().addRoot(&ha);
    alloc.getRootSet().addRoot(&hb);
    HPointer hr = BytesOps::append(alloc.resolve(ha), alloc.resolve(hb));
    void* r = alloc.resolve(hr);
    TEST_ASSERT(BytesOps::length(r) == 18000);
    TEST_ASSERT(BytesOps::getAt(r, 0) == 0xAA);
    TEST_ASSERT(BytesOps::getAt(r, 8999) == 0xAA);
    TEST_ASSERT(BytesOps::getAt(r, 9000) == 0xBB);
    TEST_ASSERT(BytesOps::getAt(r, 17999) == 0xBB);
    alloc.getRootSet().removeRoot(&hb);
    alloc.getRootSet().removeRoot(&ha);
}

/// Checks that `getObjectSize` gives the size of the whole slice object, not only that of its header, which it gives
/// for a tag that it has no case for.
static void test_getObjectSize_bytebuffer_slice() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator();
    HPointer buf = BytesOps::fromVector(std::vector<u8>(64, 7));
    void* sliceObj = alloc.resolve(BytesOps::slice(alloc.resolve(buf), 10, 50));
    TEST_ASSERT(alloc::getTag(sliceObj) == Tag_ByteBufferSlice);
    TEST_ASSERT(getObjectSize(sliceObj) == sizeof(ElmByteBufferSlice));
}

// ---------------------------------------------------------------------------
// Collection of ropes, String slices and large values
// ---------------------------------------------------------------------------

/// Checks that a rope of 2,000 `a` and 2,000 `b` has the right length and text length after a minor collection and a
/// mark-and-sweep, and the right character at both ends and on both sides of the join.
static void test_string_rope_survives_gc() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator();
    HPointer left = alloc::allocString(std::u16string(2000, u'a'));
    HPointer right = alloc::allocString(std::u16string(2000, u'b'));
    alloc.getRootSet().addRoot(&left);
    alloc.getRootSet().addRoot(&right);
    HPointer rope = StringOps::makeRope(left, right);
    alloc.getRootSet().addRoot(&rope);
    TEST_ASSERT(alloc::getTag(alloc.resolve(rope)) == Tag_StringRope);
    alloc.minorGC();
    runMarkAndSweep(alloc);
    void* r = alloc.resolve(rope);
    TEST_ASSERT(StringOps::length(r) == 4000);
    std::string s = StringOps::toStdString(r);
    TEST_ASSERT(s.size() == 4000 && s.front() == 'a' && s[1999] == 'a' &&
                s[2000] == 'b' && s.back() == 'b');
    alloc.getRootSet().removeRoot(&rope);
    alloc.getRootSet().removeRoot(&right);
    alloc.getRootSet().removeRoot(&left);
}

/// Checks the length, and the first and last character, of a slice of a large String after a minor collection and a
/// mark-and-sweep. Every character of the base is the same, so a wrong offset that keeps the range inside the base
/// would not show.
static void test_string_slice_survives_gc() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator();
    HPointer base = alloc::allocString(std::u16string(6000, u'z'));
    alloc.getRootSet().addRoot(&base);
    HPointer sliceHP = StringOps::slice(alloc.resolve(base), 1000, 4000);
    alloc.getRootSet().addRoot(&sliceHP);
    TEST_ASSERT(alloc::getTag(alloc.resolve(sliceHP)) == Tag_StringSlice);
    alloc.minorGC();
    runMarkAndSweep(alloc);
    void* sl = alloc.resolve(sliceHP);
    TEST_ASSERT(StringOps::length(sl) == 3000);
    std::string s = StringOps::toStdString(sl);
    TEST_ASSERT(s.size() == 3000 && s.front() == 'z' && s.back() == 'z');
    alloc.getRootSet().removeRoot(&sliceHP);
    alloc.getRootSet().removeRoot(&base);
}

/// Checks a large String and a large buffer after a minor collection and a mark-and-sweep: the length of both, the
/// length of the String's text, and the last byte of the buffer. The characters of the String are not checked.
static void test_large_headers_survive_gc() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator();
    HPointer bigStr = alloc::allocString(std::u16string(6000, u's'));
    HPointer bigBuf = BytesOps::fromVector(std::vector<u8>(10000, 0xCC));
    alloc.getRootSet().addRoot(&bigStr);
    alloc.getRootSet().addRoot(&bigBuf);
    TEST_ASSERT(alloc::getTag(alloc.resolve(bigStr)) == Tag_LargeStringHeader);
    TEST_ASSERT(alloc::getTag(alloc.resolve(bigBuf)) == Tag_LargeByteHeader);
    alloc.minorGC();
    runMarkAndSweep(alloc);
    TEST_ASSERT(StringOps::length(alloc.resolve(bigStr)) == 6000);
    TEST_ASSERT(StringOps::toStdString(alloc.resolve(bigStr)).size() == 6000);
    TEST_ASSERT(BytesOps::length(alloc.resolve(bigBuf)) == 10000);
    TEST_ASSERT(BytesOps::getAt(alloc.resolve(bigBuf), 9999) == 0xCC);
    alloc.getRootSet().removeRoot(&bigBuf);
    alloc.getRootSet().removeRoot(&bigStr);
}

// ---------------------------------------------------------------------------
// Encoding, decoding and hashing of Bytes
// ---------------------------------------------------------------------------

/// Checks the bytes that `encodeUtf8` gives for a String of one code point that takes two bytes and one that takes
/// three.
static void test_encode_utf8_multibyte() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator();
    std::u16string s16;
    s16.push_back(0x00E9);  // é -> C3 A9
    s16.push_back(0x20AC);  // € -> E2 82 AC
    HPointer str = alloc::allocString(s16);
    HPointer bb = BytesOps::encodeUtf8(alloc.resolve(str));
    std::vector<u8> got = BytesOps::toVector(alloc.resolve(bb));
    std::vector<u8> want = {0xC3, 0xA9, 0xE2, 0x82, 0xAC};
    TEST_ASSERT(got == want);
}

/// Checks the bytes of an unsigned 32-bit integer encoded in both byte orders, and of -2 encoded as a signed one with
/// the least significant byte first.
static void test_encode_int32_endianness() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator();
    using BytesOps::Width;
    using BytesOps::Endianness;
    HPointer be = BytesOps::encodeUnsignedInt(0x01020304u, Width::W32, Endianness::BE);
    TEST_ASSERT(BytesOps::toVector(alloc.resolve(be)) ==
                (std::vector<u8>{0x01, 0x02, 0x03, 0x04}));
    HPointer le = BytesOps::encodeUnsignedInt(0x01020304u, Width::W32, Endianness::LE);
    TEST_ASSERT(BytesOps::toVector(alloc.resolve(le)) ==
                (std::vector<u8>{0x04, 0x03, 0x02, 0x01}));
    HPointer sgn = BytesOps::encodeSignedInt(-2, Width::W32, Endianness::LE);  // 0xFFFFFFFE
    TEST_ASSERT(BytesOps::toVector(alloc.resolve(sgn)) ==
                (std::vector<u8>{0xFE, 0xFF, 0xFF, 0xFF}));
}

/// Checks that `decodeUnsignedInt` gives something other than `Nothing` for one and two bytes that lie in the buffer,
/// and `Nothing` for one byte that starts at its end and for two of which only the first is in it. The decoded values
/// are not checked. `getAt` is checked at one index.
static void test_decode_nonzero_offset_and_bounds() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator();
    using BytesOps::Width;
    using BytesOps::Endianness;
    HPointer buf = BytesOps::fromVector({10, 20, 30, 40, 50});
    void* b = alloc.resolve(buf);
    TEST_ASSERT(BytesOps::getAt(b, 2) == 30);
    HPointer nothing = alloc::nothing();
    TEST_ASSERT(!sameHP(BytesOps::decodeUnsignedInt(b, 2, Width::W8, Endianness::BE), nothing));
    TEST_ASSERT(!sameHP(BytesOps::decodeUnsignedInt(b, 3, Width::W16, Endianness::BE), nothing));
    TEST_ASSERT(sameHP(BytesOps::decodeUnsignedInt(b, 5, Width::W8, Endianness::BE), nothing));
    TEST_ASSERT(sameHP(BytesOps::decodeUnsignedInt(b, 4, Width::W16, Endianness::BE), nothing));
}

/// Checks that two buffers that differ only in the last byte have different hashes, and that hashing one buffer twice
/// gives the same hash.
static void test_hash_distinguishes_buffers() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator();
    HPointer a = BytesOps::fromVector({1, 2, 3});
    HPointer b = BytesOps::fromVector({1, 2, 4});
    TEST_ASSERT(BytesOps::hash(alloc.resolve(a)) != BytesOps::hash(alloc.resolve(b)));
    TEST_ASSERT(BytesOps::hash(alloc.resolve(a)) == BytesOps::hash(alloc.resolve(a)));
}

// ---------------------------------------------------------------------------
// Operations on the String forms
// ---------------------------------------------------------------------------

/// Checks the length, the first and last character and the text length of a large String, and the length and text
/// length of a slice of it.
static void test_large_string_header_ops() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator();
    HPointer str = alloc::allocString(std::u16string(5000, u'a'));
    void* s = alloc.resolve(str);
    TEST_ASSERT(alloc::getTag(s) == Tag_LargeStringHeader);
    TEST_ASSERT(StringOps::length(s) == 5000);
    TEST_ASSERT(StringOps::charAt(s, 0) == u'a');
    TEST_ASSERT(StringOps::charAt(s, 4999) == u'a');
    TEST_ASSERT(StringOps::toStdString(s).size() == 5000);
    void* sl = alloc.resolve(StringOps::slice(alloc.resolve(str), 1000, 4000));
    TEST_ASSERT(StringOps::length(sl) == 3000);
    TEST_ASSERT(StringOps::toStdString(sl).size() == 3000);
}

/// Checks that a leaf and a slice with the same 200 characters are equal and compare as 0, and that two leaves that
/// differ in the last character are unequal and are ordered by it, whichever comes first. A slice is not compared
/// with a String that differs from it.
static void test_string_compare_across_representations() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator();
    HPointer flat200 = alloc::allocString(std::u16string(200, u'a'));
    HPointer base = alloc::allocString(std::u16string(500, u'a'));
    std::u16string diffS(200, u'a');
    diffS[199] = u'b';
    HPointer flatDiff = alloc::allocString(diffS);
    HPointer slice200 = StringOps::slice(alloc.resolve(base), 100, 300);
    void* f = alloc.resolve(flat200);
    void* sl = alloc.resolve(slice200);
    void* d = alloc.resolve(flatDiff);
    TEST_ASSERT(alloc::getTag(sl) == Tag_StringSlice);
    TEST_ASSERT(StringOps::equal(f, sl) == true);
    TEST_ASSERT(StringOps::compare(f, sl) == 0);
    TEST_ASSERT(StringOps::compare(f, d) < 0);
    TEST_ASSERT(StringOps::compare(d, f) > 0);
    TEST_ASSERT(StringOps::equal(f, d) == false);
}

/// Checks the tag, the length and one character of a leaf, a large String, a slice of that large String, and a rope,
/// and the whole text of the leaf and the rope.
static void test_string_op_matrix() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator();
    void* f = alloc.resolve(alloc::allocString(std::u16string(u"hello world")));
    TEST_ASSERT(alloc::getTag(f) == Tag_String);
    TEST_ASSERT(StringOps::length(f) == 11);
    TEST_ASSERT(StringOps::toStdString(f) == "hello world");
    TEST_ASSERT(StringOps::charAt(f, 0) == u'h');
    HPointer large = alloc::allocString(std::u16string(5000, u'L'));
    void* l = alloc.resolve(large);
    TEST_ASSERT(alloc::getTag(l) == Tag_LargeStringHeader);
    TEST_ASSERT(StringOps::length(l) == 5000);
    TEST_ASSERT(StringOps::charAt(l, 4999) == u'L');
    void* s = alloc.resolve(StringOps::slice(alloc.resolve(large), 100, 3100));
    TEST_ASSERT(alloc::getTag(s) == Tag_StringSlice);
    TEST_ASSERT(StringOps::length(s) == 3000);
    TEST_ASSERT(StringOps::charAt(s, 0) == u'L');
    HPointer L2 = alloc::allocString(std::u16string(u"foo"));
    HPointer R2 = alloc::allocString(std::u16string(u"bar"));
    alloc.getRootSet().addRoot(&L2);
    alloc.getRootSet().addRoot(&R2);
    void* r = alloc.resolve(StringOps::makeRope(L2, R2));
    TEST_ASSERT(alloc::getTag(r) == Tag_StringRope);
    TEST_ASSERT(StringOps::length(r) == 6);
    TEST_ASSERT(StringOps::toStdString(r) == "foobar");
    TEST_ASSERT(StringOps::charAt(r, 3) == u'b');
    alloc.getRootSet().removeRoot(&R2);
    alloc.getRootSet().removeRoot(&L2);
}

// ---------------------------------------------------------------------------
// Collection of byte slices
//
// These tests compare the `offset` field before they read any byte through the slice. So if a collection damages the
// slice without aborting, a wrong offset fails the test before the test itself follows the base.
// ---------------------------------------------------------------------------

/// Checks that a byte slice still has its tag, offset and bytes after a minor collection.
static void test_bytebuffer_slice_survives_minor_gc() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator();
    std::vector<u8> data(64);
    for (size_t i = 0; i < data.size(); ++i) data[i] = static_cast<u8>(i);
    HPointer buf = BytesOps::fromVector(data);
    alloc.getRootSet().addRoot(&buf);
    HPointer sliceHP = BytesOps::slice(alloc.resolve(buf), 10, 50);
    alloc.getRootSet().addRoot(&sliceHP);
    TEST_ASSERT(alloc::getTag(alloc.resolve(sliceHP)) == Tag_ByteBufferSlice);
    alloc.minorGC();
    void* s1 = alloc.resolve(sliceHP);
    TEST_ASSERT(alloc::getTag(s1) == Tag_ByteBufferSlice);
    ElmByteBufferSlice* slc = static_cast<ElmByteBufferSlice*>(s1);
    TEST_ASSERT(slc->offset == 10);
    TEST_ASSERT(BytesOps::toVector(s1) ==
                std::vector<u8>(data.begin() + 10, data.begin() + 50));
    alloc.getRootSet().removeRoot(&sliceHP);
    alloc.getRootSet().removeRoot(&buf);
}

/// Checks that a minor collection keeps the offset of a byte slice and the bytes of another live buffer.
///
/// If the collector took the slice to be smaller than it is, the copy of another object could lie over the fields of
/// the slice's copy. The roots are visited in no fixed order, so the test does not control which object follows the
/// slice. The bytes of the slice are not checked.
static void test_bytebuffer_slice_scan_stride() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator();
    std::vector<u8> data(64);
    for (size_t i = 0; i < data.size(); ++i) data[i] = static_cast<u8>(i);
    HPointer buf = BytesOps::fromVector(data);
    alloc.getRootSet().addRoot(&buf);
    HPointer sliceHP = BytesOps::slice(alloc.resolve(buf), 10, 50);
    alloc.getRootSet().addRoot(&sliceHP);
    HPointer neighbour = BytesOps::fromVector(std::vector<u8>{0xDE, 0xAD, 0xBE, 0xEF});
    alloc.getRootSet().addRoot(&neighbour);
    alloc.minorGC();
    ElmByteBufferSlice* slc = static_cast<ElmByteBufferSlice*>(alloc.resolve(sliceHP));
    TEST_ASSERT(slc->offset == 10);
    TEST_ASSERT(BytesOps::toVector(alloc.resolve(neighbour)) ==
                (std::vector<u8>{0xDE, 0xAD, 0xBE, 0xEF}));
    alloc.getRootSet().removeRoot(&neighbour);
    alloc.getRootSet().removeRoot(&sliceHP);
    alloc.getRootSet().removeRoot(&buf);
}

/// Checks that a byte slice still has its tag, offset and bytes after the minor collections that promote it to the old
/// generation, and a mark-and-sweep. Nothing checks that it was promoted.
static void test_bytebuffer_slice_survives_promotion() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator();
    std::vector<u8> data(64);
    for (size_t i = 0; i < data.size(); ++i) data[i] = static_cast<u8>(i);
    HPointer buf = BytesOps::fromVector(data);
    alloc.getRootSet().addRoot(&buf);
    HPointer sliceHP = BytesOps::slice(alloc.resolve(buf), 10, 50);
    alloc.getRootSet().addRoot(&sliceHP);
    promoteToOldGen(alloc);
    runMarkAndSweep(alloc);
    void* s1 = alloc.resolve(sliceHP);
    TEST_ASSERT(alloc::getTag(s1) == Tag_ByteBufferSlice);
    ElmByteBufferSlice* slc = static_cast<ElmByteBufferSlice*>(s1);
    TEST_ASSERT(slc->offset == 10);
    TEST_ASSERT(BytesOps::toVector(s1) ==
                std::vector<u8>(data.begin() + 10, data.begin() + 50));
    alloc.getRootSet().removeRoot(&sliceHP);
    alloc.getRootSet().removeRoot(&buf);
}

}  // namespace

void registerSliceRepresentationTests(Testing::TestSuite& suite) {
    suite.add(Testing::UnitTest("U4 byte slice has Tag_ByteBufferSlice", test_bytebuffer_slice_tag));
    suite.add(Testing::UnitTest("U5 byte slice-of-slice collapses", test_bytebuffer_slice_of_slice_collapses));
    suite.add(Testing::UnitTest("U7 byte slice reads through offset", test_bytebuffer_slice_reads_through_offset));
    suite.add(Testing::UnitTest("U9 large byte buffer ops", test_large_bytebuffer_ops));
    suite.add(Testing::UnitTest("U10 large byte buffer append", test_large_bytebuffer_append));
    suite.add(Testing::UnitTest("U11 getObjectSize(byte slice)==24 [fail-now F1]", test_getObjectSize_bytebuffer_slice));
    suite.add(Testing::UnitTest("U13 string rope survives GC", test_string_rope_survives_gc));
    suite.add(Testing::UnitTest("U14 string slice survives GC", test_string_slice_survives_gc));
    suite.add(Testing::UnitTest("U16 large headers survive GC", test_large_headers_survive_gc));
    suite.add(Testing::UnitTest("U17 encodeUtf8 multibyte", test_encode_utf8_multibyte));
    suite.add(Testing::UnitTest("U18 encode int32 endianness", test_encode_int32_endianness));
    suite.add(Testing::UnitTest("U20 decode nonzero offset + bounds", test_decode_nonzero_offset_and_bounds));
    suite.add(Testing::UnitTest("U21 hash distinguishes buffers", test_hash_distinguishes_buffers));
    suite.add(Testing::UnitTest("U22 large string header ops", test_large_string_header_ops));
    suite.add(Testing::UnitTest("U23 string compare across representations", test_string_compare_across_representations));
    suite.add(Testing::UnitTest("U24 string op matrix", test_string_op_matrix));
}

void registerSliceCrasherTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite) {
    suite.add(Testing::TestCase("U6 byte slice survives minor GC [fail-now F1]", test_bytebuffer_slice_survives_minor_gc));
    suite.add(Testing::TestCase("U15 byte slice scan stride [fail-now F1]", test_bytebuffer_slice_scan_stride));
    suite.add(Testing::TestCase("U25 byte slice survives promotion [fail-now F1]", test_bytebuffer_slice_survives_promotion));
}
