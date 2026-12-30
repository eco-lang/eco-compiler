// `BytesOps` is a library of operations on Elm's `Bytes` that only tests call, so running Elm programs would not reveal
// a fault in one of them. These tests check most of its functions, mainly by round trips and against a C++ vector of
// the same bytes.
//
// Each test is a rapidcheck property. Every run of the property starts with `initAllocator`, which gives an empty
// heap with the region nursery. The configuration is the default one, except for the minor-collection settings that
// `ECO_TEST_MINOR_THREADS` changes if it is set to 0 or more. The input is normally a `std::vector<u8>` of random
// length, 0 included, that `fromVector` or `fromData` turns into a Bytes value. `alloc::resolveBytesOrNull` turns the
// result into the address that the operations take, which is null for the empty Bytes. Some properties return early,
// and so pass, for input that is too short, and a few have fixed input, so that every run is the same.
//
// The generators depend on rapidcheck's size parameter, which grows no larger than the test runner's `--max-size`, 50
// by default. At size s:
//
// - A vector or string has at most s elements.
//
// - A random byte has only about s percent of its 8 bits, the low ones, up to all 8 at size 100. At size 50 it is at
//   most 15.
//
// - `rc::gen::inRange` draws from about the first s percent of its range, up to all of it at size 100. At size 50 it
//   reaches only halfway.
//
// So a default run covers less than the generators' bounds suggest. The comments on the tests give those bounds.
//
// Apart from the three tests of a collection, no test roots anything. One that keeps an address or an `HPointer` across
// an allocation relies on allocations this small, in a new heap, not starting a collection.
//
// Where a test expects a decoder to give `Just`, it reads the result as a `Custom` and recognises `Just` by its
// constructor index, 0. If the decoder returned `Nothing` instead, the test would read through a null pointer rather
// than fail an assertion. Each test opens a `G1SyntheticHeapScope`, which turns off, in builds with heap validation,
// the check that no Int, Float or Char is boxed where it should be raw.
//
// The tests establish:
//
// - The empty Bytes has length 0, and nine ways to make it give an embedded constant.
// - `fromData` and `fromVector`, read back with `toVector`, keep the bytes, and `length` gives their number.
// - `getAt` gives the byte at an index in range, and -1 for three indexes outside it.
// - `slice` gives the bytes of a range within the value, and stops at the end for an end index beyond it.
// - Unsigned integers of 8, 16 and 32 bits, signed ones of 8 and 16 bits, and 32-bit and 64-bit floats survive
//   encoding and decoding, in both byte orders.
// - `append` joins two values, and gives the bytes of the other when one is empty.
// - `equal` accepts a value and itself, answers the same in both directions, and refuses two values whose first bytes
//   differ.
// - `hash` is the same for two values with the same bytes.
// - Base64 and hexadecimal survive a round trip, encode the empty Bytes as the empty String, and give `Nothing` for
//   the malformed input tried.
// - `toList` and `fromList` survive a round trip, and the empty Bytes gives the empty list.
// - Printable ASCII survives `encodeUtf8` and `decodeUtf8`.
// - A Bytes value, the result of `append` and a String from `toHex` keep their contents over one minor collection.
//
// Among what is not tested:
//
// - 32-bit signed integers, and decoding at an offset other than 0 or past the end.
// - The layout of encoded numbers. A round trip cannot tell one byte order from the other.
// - Negative slice bounds, and a start beyond the end.
// - That `equal` accepts two separate objects with the same bytes, or that `hash` differs for different bytes.
// - The text that `toBase64` and `toHex` produce, beyond the length of the latter.
// - Base64 with a character outside the alphabet or a misplaced `=`.
// - Text outside ASCII, and malformed UTF-8.
// - `concat` of a list that is not empty, and `fromString`.
// - Large values, whose bytes are in a separate body, unless `--max-size` is in the thousands. Nor, apart from
//   `toVector`, slices as input.
// - Major collections, and collections during an operation.

#include "BytesOpsTest.hpp"
#include "../../runtime/src/allocator/BytesOps.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "TestHelpers.hpp"
#include <rapidcheck.h>
#include <cstring>
#include <algorithm>
#include <cmath>

using namespace Elm;

// ============================================================================
// Empty Tests
// ============================================================================

/// Checks that `length` of `empty()` is 0. The input is fixed.
static void test_empty_has_zero_length() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("empty ByteBuffer has zero length", []() {
        initAllocator();

        HPointer buf = BytesOps::empty();
        void* obj = Elm::alloc::resolveBytesOrNull(buf);

        RC_ASSERT(BytesOps::length(obj) == 0);
    });
}

/// Checks that nine ways to make the empty Bytes each give an embedded constant. The input is fixed.
///
/// A Bytes object of length 0 must not be made. The nine are `empty`, `allocByteBuffer`, `allocByteBufferZero`,
/// `allocByteBufferBlank`, `fromVector`, `concat` of the empty list, `slice` with equal bounds, `makeByteBufferSlice`
/// of length 0 and `append` of two empty values. The test does not check that the constant is Empty rather than
/// another, and it leaves out `fromData`, `fromList` and the decoders. It also checks that `allocByteBufferBlank`
/// gives a null address and length 0, and that `equal` accepts two null addresses.
static void test_empty_bytes_is_constant() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("every empty-Bytes producer returns the embedded constant", []() {
        initAllocator();

        RC_ASSERT(alloc::isConstant(BytesOps::empty()));
        RC_ASSERT(alloc::isConstant(alloc::allocByteBuffer(nullptr, 0)));
        RC_ASSERT(alloc::isConstant(alloc::allocByteBufferZero(0)));
        alloc::BlankByteBuffer bb = alloc::allocByteBufferBlank(0);
        RC_ASSERT(alloc::isConstant(bb.hp));
        RC_ASSERT(bb.bytes == nullptr && bb.length == 0);
        RC_ASSERT(alloc::isConstant(BytesOps::fromVector({})));
        RC_ASSERT(alloc::isConstant(BytesOps::concat(alloc::listNil())));

        HPointer buf = BytesOps::fromVector({1, 2, 3, 4});
        RC_ASSERT(alloc::isConstant(BytesOps::slice(alloc::resolveBytesOrNull(buf), 2, 2)));
        RC_ASSERT(alloc::isConstant(alloc::makeByteBufferSlice(buf, 1, 0)));

        // `append` gets two null addresses here. It must not pass either to `wrap`.
        HPointer e = BytesOps::empty();
        RC_ASSERT(alloc::isConstant(BytesOps::append(alloc::resolveBytesOrNull(e),
                                                     alloc::resolveBytesOrNull(e))));
        RC_ASSERT(BytesOps::equal(alloc::resolveBytesOrNull(e), alloc::resolveBytesOrNull(e)));
    });
}

// ============================================================================
// fromData/toVector Tests
// ============================================================================

/// Checks that `toVector` gives back the random bytes that `fromData` was given.
static void test_fromData_preserves_bytes() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("fromData preserves all bytes", []() {
        initAllocator();

        std::vector<u8> data = *rc::gen::container<std::vector<u8>>(
            rc::gen::arbitrary<u8>()
        );

        HPointer buf = BytesOps::fromData(data.data(), data.size());
        void* obj = Elm::alloc::resolveBytesOrNull(buf);

        std::vector<u8> result = BytesOps::toVector(obj);

        RC_ASSERT(result == data);
    });
}

/// Checks that `toVector` gives back the random bytes that `fromVector` was given.
static void test_fromVector_preserves_bytes() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("fromVector preserves all bytes", []() {
        initAllocator();

        std::vector<u8> data = *rc::gen::container<std::vector<u8>>(
            rc::gen::arbitrary<u8>()
        );

        HPointer buf = BytesOps::fromVector(data);
        void* obj = Elm::alloc::resolveBytesOrNull(buf);

        std::vector<u8> result = BytesOps::toVector(obj);

        RC_ASSERT(result == data);
    });
}

// ============================================================================
// Length Tests
// ============================================================================

/// Checks that `length` is the number of random bytes that the value was made from.
static void test_length_matches_input() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("length matches input size", []() {
        initAllocator();

        std::vector<u8> data = *rc::gen::container<std::vector<u8>>(
            rc::gen::arbitrary<u8>()
        );

        HPointer buf = BytesOps::fromVector(data);
        void* obj = Elm::alloc::resolveBytesOrNull(buf);

        RC_ASSERT(BytesOps::length(obj) == static_cast<i64>(data.size()));
    });
}

// ============================================================================
// getAt Tests
// ============================================================================

/// Checks that `getAt` gives the byte at one random index within the value. Does nothing for empty data.
static void test_getAt_returns_correct_byte() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("getAt returns correct byte", []() {
        initAllocator();

        std::vector<u8> data = *rc::gen::container<std::vector<u8>>(
            rc::gen::arbitrary<u8>()
        );
        if (data.empty()) return;

        size_t idx = *rc::gen::inRange<size_t>(0, data.size());

        HPointer buf = BytesOps::fromVector(data);
        void* obj = Elm::alloc::resolveBytesOrNull(buf);

        i64 result = BytesOps::getAt(obj, static_cast<i64>(idx));

        RC_ASSERT(result == static_cast<i64>(data[idx]));
    });
}

/// Checks that `getAt` gives -1 at the length of the value, at 100 beyond it, and at -1. The data may be empty.
static void test_getAt_out_of_bounds_returns_minus_one() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("getAt out of bounds returns -1", []() {
        initAllocator();

        std::vector<u8> data = *rc::gen::container<std::vector<u8>>(
            rc::gen::arbitrary<u8>()
        );

        HPointer buf = BytesOps::fromVector(data);
        void* obj = Elm::alloc::resolveBytesOrNull(buf);

        RC_ASSERT(BytesOps::getAt(obj, static_cast<i64>(data.size())) == -1);
        RC_ASSERT(BytesOps::getAt(obj, static_cast<i64>(data.size()) + 100) == -1);
        RC_ASSERT(BytesOps::getAt(obj, -1) == -1);
    });
}

// ============================================================================
// Slice Tests
// ============================================================================

/// Checks that `slice` gives the bytes from `start` up to `end`, for a random `start` below the length and a random
/// `end` from `start` to the length.
///
/// The range may be empty. At a size of 50 or less it has at most 25 bytes, so the result is never a slice object,
/// which takes at least 32. The test does not check which kind of result it gets. Does nothing for fewer than 2 bytes.
static void test_slice_extracts_subbuffer() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("slice extracts correct subbuffer", []() {
        initAllocator();

        std::vector<u8> data = *rc::gen::container<std::vector<u8>>(
            rc::gen::arbitrary<u8>()
        );
        if (data.size() < 2) return;

        size_t start = *rc::gen::inRange<size_t>(0, data.size());
        size_t end = *rc::gen::inRange<size_t>(start, data.size() + 1);

        HPointer buf = BytesOps::fromVector(data);
        void* obj = Elm::alloc::resolveBytesOrNull(buf);

        HPointer result = BytesOps::slice(obj, static_cast<i64>(start), static_cast<i64>(end));
        void* resultObj = Elm::alloc::resolveBytesOrNull(result);

        std::vector<u8> actual = BytesOps::toVector(resultObj);
        std::vector<u8> expected(data.begin() + start, data.begin() + end);

        RC_ASSERT(actual == expected);
    });
}

/// Checks that `slice` from 0 to 10000 gives the whole value, which is right only while the data has at most 10000
/// bytes. Only the end is out of bounds. The start never is.
static void test_slice_clamps_to_bounds() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("slice clamps to bounds", []() {
        initAllocator();

        std::vector<u8> data = *rc::gen::container<std::vector<u8>>(
            rc::gen::arbitrary<u8>()
        );

        HPointer buf = BytesOps::fromVector(data);
        void* obj = Elm::alloc::resolveBytesOrNull(buf);

        HPointer result = BytesOps::slice(obj, 0, 10000);
        void* resultObj = Elm::alloc::resolveBytesOrNull(result);

        RC_ASSERT(BytesOps::toVector(resultObj) == data);
    });
}

// ============================================================================
// Integer Encoding/Decoding Tests
// ============================================================================

/// Checks that an integer from 0 to 255 survives encoding and decoding in 8 bits, for both values of `Endianness`.
static void test_encode_decode_unsigned_int_8() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("encode/decode unsigned 8-bit roundtrips", []() {
        initAllocator();

        u64 val = *rc::gen::inRange<u64>(0, 256);

        for (auto endian : {BytesOps::Endianness::LE, BytesOps::Endianness::BE}) {
            HPointer encoded = BytesOps::encodeUnsignedInt(val, BytesOps::Width::W8, endian);
            void* encObj = Elm::alloc::resolveBytesOrNull(encoded);

            HPointer decoded = BytesOps::decodeUnsignedInt(encObj, 0, BytesOps::Width::W8, endian);
            void* decObj = Elm::alloc::resolveBytesOrNull(decoded);

            Custom* custom = static_cast<Custom*>(decObj);
            RC_ASSERT(custom->ctor == 0);  // Just
            RC_ASSERT(custom->values[0].i == static_cast<i64>(val));
        }
    });
}

/// Checks that an integer from 0 to 65535 survives encoding and decoding in 16 bits, in each byte order.
static void test_encode_decode_unsigned_int_16() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("encode/decode unsigned 16-bit roundtrips", []() {
        initAllocator();

        u64 val = *rc::gen::inRange<u64>(0, 65536);

        for (auto endian : {BytesOps::Endianness::LE, BytesOps::Endianness::BE}) {
            HPointer encoded = BytesOps::encodeUnsignedInt(val, BytesOps::Width::W16, endian);
            void* encObj = Elm::alloc::resolveBytesOrNull(encoded);

            HPointer decoded = BytesOps::decodeUnsignedInt(encObj, 0, BytesOps::Width::W16, endian);
            void* decObj = Elm::alloc::resolveBytesOrNull(decoded);

            Custom* custom = static_cast<Custom*>(decObj);
            RC_ASSERT(custom->ctor == 0);
            RC_ASSERT(custom->values[0].i == static_cast<i64>(val));
        }
    });
}

/// Checks that an integer survives encoding and decoding in 32 bits, in each byte order. The upper bound of the range
/// is exclusive, so 0xFFFFFFFF itself is never tried.
static void test_encode_decode_unsigned_int_32() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("encode/decode unsigned 32-bit roundtrips", []() {
        initAllocator();

        u64 val = *rc::gen::inRange<u64>(0, 0xFFFFFFFFULL);

        for (auto endian : {BytesOps::Endianness::LE, BytesOps::Endianness::BE}) {
            HPointer encoded = BytesOps::encodeUnsignedInt(val, BytesOps::Width::W32, endian);
            void* encObj = Elm::alloc::resolveBytesOrNull(encoded);

            HPointer decoded = BytesOps::decodeUnsignedInt(encObj, 0, BytesOps::Width::W32, endian);
            void* decObj = Elm::alloc::resolveBytesOrNull(decoded);

            Custom* custom = static_cast<Custom*>(decObj);
            RC_ASSERT(custom->ctor == 0);
            RC_ASSERT(custom->values[0].i == static_cast<i64>(val));
        }
    });
}

/// Checks that an integer from -128 to 127 survives encoding and decoding in 8 bits, for both values of `Endianness`.
///
/// At a size of 50 or less, no value above 0 is generated, because the range is drawn from its lower end.
static void test_encode_decode_signed_int_8() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("encode/decode signed 8-bit roundtrips", []() {
        initAllocator();

        i64 val = *rc::gen::inRange<i64>(-128, 128);

        for (auto endian : {BytesOps::Endianness::LE, BytesOps::Endianness::BE}) {
            HPointer encoded = BytesOps::encodeSignedInt(val, BytesOps::Width::W8, endian);
            void* encObj = Elm::alloc::resolveBytesOrNull(encoded);

            HPointer decoded = BytesOps::decodeSignedInt(encObj, 0, BytesOps::Width::W8, endian);
            void* decObj = Elm::alloc::resolveBytesOrNull(decoded);

            Custom* custom = static_cast<Custom*>(decObj);
            RC_ASSERT(custom->ctor == 0);
            RC_ASSERT(custom->values[0].i == val);
        }
    });
}

/// Checks that an integer from -32768 to 32767 survives encoding and decoding in 16 bits, in each byte order.
///
/// At a size of 50 or less, no value above 0 is generated, because the range is drawn from its lower end.
static void test_encode_decode_signed_int_16() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("encode/decode signed 16-bit roundtrips", []() {
        initAllocator();

        i64 val = *rc::gen::inRange<i64>(-32768, 32768);

        for (auto endian : {BytesOps::Endianness::LE, BytesOps::Endianness::BE}) {
            HPointer encoded = BytesOps::encodeSignedInt(val, BytesOps::Width::W16, endian);
            void* encObj = Elm::alloc::resolveBytesOrNull(encoded);

            HPointer decoded = BytesOps::decodeSignedInt(encObj, 0, BytesOps::Width::W16, endian);
            void* decObj = Elm::alloc::resolveBytesOrNull(decoded);

            Custom* custom = static_cast<Custom*>(decObj);
            RC_ASSERT(custom->ctor == 0);
            RC_ASSERT(custom->values[0].i == val);
        }
    });
}

// ============================================================================
// Float Encoding/Decoding Tests
// ============================================================================

/// Checks that an integer from -1000 to 999 plus 0.5 survives encoding and decoding as a 32-bit float, in each byte
/// order, to within 0.001. No infinity, NaN or value that loses precision is tried.
static void test_encode_decode_float32() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("encode/decode float32 roundtrips", []() {
        initAllocator();

        // Each of these values is exact as a 32-bit float.
        i64 val_int = *rc::gen::inRange<i64>(-1000, 1000);
        f64 val = static_cast<f64>(val_int) + 0.5;

        for (auto endian : {BytesOps::Endianness::LE, BytesOps::Endianness::BE}) {
            HPointer encoded = BytesOps::encodeFloat32(val, endian);
            void* encObj = Elm::alloc::resolveBytesOrNull(encoded);

            HPointer decoded = BytesOps::decodeFloat32(encObj, 0, endian);
            void* decObj = Elm::alloc::resolveBytesOrNull(decoded);

            Custom* custom = static_cast<Custom*>(decObj);
            RC_ASSERT(custom->ctor == 0);  // Just
            RC_ASSERT(std::abs(custom->values[0].f - static_cast<float>(val)) < 1e-3);
        }
    });
}

/// Checks that an integer from -1000000 to 999999 plus 0.123456 survives encoding and decoding as a 64-bit float, in
/// each byte order, exactly. No infinity or NaN is tried.
static void test_encode_decode_float64() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("encode/decode float64 roundtrips", []() {
        initAllocator();

        i64 val_int = *rc::gen::inRange<i64>(-1000000, 1000000);
        f64 val = static_cast<f64>(val_int) + 0.123456;

        for (auto endian : {BytesOps::Endianness::LE, BytesOps::Endianness::BE}) {
            HPointer encoded = BytesOps::encodeFloat64(val, endian);
            void* encObj = Elm::alloc::resolveBytesOrNull(encoded);

            HPointer decoded = BytesOps::decodeFloat64(encObj, 0, endian);
            void* decObj = Elm::alloc::resolveBytesOrNull(decoded);

            Custom* custom = static_cast<Custom*>(decObj);
            RC_ASSERT(custom->ctor == 0);
            RC_ASSERT(custom->values[0].f == val);
        }
    });
}

// ============================================================================
// Append Tests
// ============================================================================

/// Checks that `append` of two random values gives the bytes of the first and then those of the second. Either may be
/// empty.
static void test_append_concatenates() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("append concatenates two buffers", []() {
        initAllocator();

        std::vector<u8> a = *rc::gen::container<std::vector<u8>>(
            rc::gen::arbitrary<u8>()
        );
        std::vector<u8> b = *rc::gen::container<std::vector<u8>>(
            rc::gen::arbitrary<u8>()
        );

        HPointer bufA = BytesOps::fromVector(a);
        HPointer bufB = BytesOps::fromVector(b);

        auto& alloc = Allocator::instance();
        HPointer result = BytesOps::append(Elm::alloc::resolveBytesOrNull(bufA), Elm::alloc::resolveBytesOrNull(bufB));

        std::vector<u8> expected = a;
        expected.insert(expected.end(), b.begin(), b.end());

        RC_ASSERT(BytesOps::toVector(Elm::alloc::resolveBytesOrNull(result)) == expected);
    });
}

/// Checks that `append` of the empty Bytes and a random value gives the bytes of that value. It does not check
/// whether the result is that value itself or a copy.
static void test_append_empty_left() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("append with empty left returns right", []() {
        initAllocator();

        std::vector<u8> data = *rc::gen::container<std::vector<u8>>(
            rc::gen::arbitrary<u8>()
        );

        HPointer empty = BytesOps::empty();
        HPointer buf = BytesOps::fromVector(data);

        auto& alloc = Allocator::instance();
        HPointer result = BytesOps::append(Elm::alloc::resolveBytesOrNull(empty), Elm::alloc::resolveBytesOrNull(buf));

        RC_ASSERT(BytesOps::toVector(Elm::alloc::resolveBytesOrNull(result)) == data);
    });
}

/// Checks that `append` of a random value and the empty Bytes gives the bytes of that value. It does not check
/// whether the result is that value itself or a copy.
static void test_append_empty_right() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("append with empty right returns left", []() {
        initAllocator();

        std::vector<u8> data = *rc::gen::container<std::vector<u8>>(
            rc::gen::arbitrary<u8>()
        );

        HPointer buf = BytesOps::fromVector(data);
        HPointer empty = BytesOps::empty();

        auto& alloc = Allocator::instance();
        HPointer result = BytesOps::append(Elm::alloc::resolveBytesOrNull(buf), Elm::alloc::resolveBytesOrNull(empty));

        RC_ASSERT(BytesOps::toVector(Elm::alloc::resolveBytesOrNull(result)) == data);
    });
}

// ============================================================================
// Equal Tests
// ============================================================================

/// Checks that `equal` accepts a random value and itself, given as the same address twice.
static void test_equal_reflexive() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("equal is reflexive", []() {
        initAllocator();

        std::vector<u8> data = *rc::gen::container<std::vector<u8>>(
            rc::gen::arbitrary<u8>()
        );

        HPointer buf = BytesOps::fromVector(data);
        void* obj = Elm::alloc::resolveBytesOrNull(buf);

        RC_ASSERT(BytesOps::equal(obj, obj) == true);
    });
}

/// Checks that `equal` gives the same answer in both directions for two values made from the same bytes. It does not
/// check that the answer is true.
static void test_equal_symmetric() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("equal is symmetric", []() {
        initAllocator();

        std::vector<u8> data = *rc::gen::container<std::vector<u8>>(
            rc::gen::arbitrary<u8>()
        );

        HPointer buf1 = BytesOps::fromVector(data);
        HPointer buf2 = BytesOps::fromVector(data);

        auto& alloc = Allocator::instance();
        bool eq1 = BytesOps::equal(Elm::alloc::resolveBytesOrNull(buf1), Elm::alloc::resolveBytesOrNull(buf2));
        bool eq2 = BytesOps::equal(Elm::alloc::resolveBytesOrNull(buf2), Elm::alloc::resolveBytesOrNull(buf1));

        RC_ASSERT(eq1 == eq2);
    });
}

/// Checks that `equal` refuses two values that differ only in the first byte, which is inverted in one of them. Does
/// nothing for empty data.
static void test_equal_detects_different() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("equal detects different buffers", []() {
        initAllocator();

        std::vector<u8> a = *rc::gen::container<std::vector<u8>>(
            rc::gen::arbitrary<u8>()
        );
        if (a.empty()) return;

        std::vector<u8> b = a;
        b[0] = ~b[0];

        HPointer bufA = BytesOps::fromVector(a);
        HPointer bufB = BytesOps::fromVector(b);

        auto& alloc = Allocator::instance();
        RC_ASSERT(BytesOps::equal(Elm::alloc::resolveBytesOrNull(bufA), Elm::alloc::resolveBytesOrNull(bufB)) == false);
    });
}

// ============================================================================
// Hash Tests
// ============================================================================

/// Checks that `hash` is the same for two values made from the same bytes.
static void test_hash_consistent() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("hash is consistent for same data", []() {
        initAllocator();

        std::vector<u8> data = *rc::gen::container<std::vector<u8>>(
            rc::gen::arbitrary<u8>()
        );

        HPointer buf1 = BytesOps::fromVector(data);
        HPointer buf2 = BytesOps::fromVector(data);

        auto& alloc = Allocator::instance();
        u32 h1 = BytesOps::hash(Elm::alloc::resolveBytesOrNull(buf1));
        u32 h2 = BytesOps::hash(Elm::alloc::resolveBytesOrNull(buf2));

        RC_ASSERT(h1 == h2);
    });
}

// ============================================================================
// Base64 Tests
// ============================================================================

/// Checks that `fromBase64` gives back, in a `Just`, the bytes that `toBase64` encoded. Does nothing for empty data.
static void test_base64_roundtrip() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("toBase64/fromBase64 roundtrips", []() {
        initAllocator();

        std::vector<u8> data = *rc::gen::container<std::vector<u8>>(
            rc::gen::arbitrary<u8>()
        );

        if (data.empty()) return;

        HPointer buf = BytesOps::fromVector(data);
        auto& alloc = Allocator::instance();

        HPointer b64 = BytesOps::toBase64(Elm::alloc::resolveBytesOrNull(buf));
        HPointer decoded = BytesOps::fromBase64(Elm::alloc::resolveBytesOrNull(b64));

        void* decodedObj = Elm::alloc::resolveBytesOrNull(decoded);
        Custom* custom = static_cast<Custom*>(decodedObj);
        RC_ASSERT(custom->ctor == 0);  // Just

        void* innerBuf = Elm::alloc::resolveBytesOrNull(custom->values[0].p);
        RC_ASSERT(BytesOps::toVector(innerBuf) == data);
    });
}

/// Checks that `toBase64` of the empty Bytes is the empty String constant. The input is fixed.
static void test_base64_empty() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("toBase64 of empty is empty string", []() {
        initAllocator();

        HPointer buf = BytesOps::empty();
        auto& alloc = Allocator::instance();

        HPointer b64 = BytesOps::toBase64(Elm::alloc::resolveBytesOrNull(buf));

        RC_ASSERT(alloc::isConstant(b64));
        RC_ASSERT(Elm::alloc::isEmptyString(b64));
    });
}

/// Checks that `fromBase64` gives `Nothing` for `"abc"`, whose length is not a multiple of 4. The input is fixed.
///
/// `Nothing` and the empty String are the same constant, so `isEmptyString` is the test for it.
static void test_base64_invalid_returns_nothing() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("fromBase64 with invalid input returns Nothing", []() {
        initAllocator();

        std::u16string invalid = u"abc";
        HPointer str = alloc::allocString(invalid);

        auto& alloc = Allocator::instance();
        HPointer result = BytesOps::fromBase64(Elm::alloc::resolveBytesOrNull(str));

        RC_ASSERT(alloc::isConstant(result));
        RC_ASSERT(Elm::alloc::isEmptyString(result));
    });
}

// ============================================================================
// Hex Tests
// ============================================================================

/// Checks that `fromHex` gives back, in a `Just`, the bytes that `toHex` encoded. Does nothing for empty data.
static void test_hex_roundtrip() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("toHex/fromHex roundtrips", []() {
        initAllocator();

        std::vector<u8> data = *rc::gen::container<std::vector<u8>>(
            rc::gen::arbitrary<u8>()
        );

        if (data.empty()) return;

        HPointer buf = BytesOps::fromVector(data);
        auto& alloc = Allocator::instance();

        HPointer hex = BytesOps::toHex(Elm::alloc::resolveBytesOrNull(buf));
        HPointer decoded = BytesOps::fromHex(Elm::alloc::resolveBytesOrNull(hex));

        void* decodedObj = Elm::alloc::resolveBytesOrNull(decoded);
        Custom* custom = static_cast<Custom*>(decodedObj);
        RC_ASSERT(custom->ctor == 0);  // Just

        void* innerBuf = Elm::alloc::resolveBytesOrNull(custom->values[0].p);
        RC_ASSERT(BytesOps::toVector(innerBuf) == data);
    });
}

/// Checks that `toHex` of the empty Bytes is the empty String constant. The input is fixed.
static void test_hex_empty() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("toHex of empty is empty string", []() {
        initAllocator();

        HPointer buf = BytesOps::empty();
        auto& alloc = Allocator::instance();

        HPointer hex = BytesOps::toHex(Elm::alloc::resolveBytesOrNull(buf));

        RC_ASSERT(alloc::isConstant(hex));
        RC_ASSERT(Elm::alloc::isEmptyString(hex));
    });
}

/// Checks that the String from `toHex` has two units for each byte. Does nothing for empty data.
static void test_hex_length_is_double() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("toHex length is double input length", []() {
        initAllocator();

        std::vector<u8> data = *rc::gen::container<std::vector<u8>>(
            rc::gen::arbitrary<u8>()
        );

        if (data.empty()) return;

        HPointer buf = BytesOps::fromVector(data);
        auto& alloc = Allocator::instance();

        HPointer hex = BytesOps::toHex(Elm::alloc::resolveBytesOrNull(buf));
        ElmString* str = static_cast<ElmString*>(Elm::alloc::resolveBytesOrNull(hex));

        RC_ASSERT(str->header.size == data.size() * 2);
    });
}

/// Checks that `fromHex` gives `Nothing` for `"abcg"`, whose last unit is not a hexadecimal digit. The input is fixed.
///
/// `Nothing` and the empty String are the same constant, so `isEmptyString` is the test for it.
static void test_hex_invalid_returns_nothing() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("fromHex with invalid input returns Nothing", []() {
        initAllocator();

        std::u16string invalid = u"abcg";
        HPointer str = alloc::allocString(invalid);

        auto& alloc = Allocator::instance();
        HPointer result = BytesOps::fromHex(Elm::alloc::resolveBytesOrNull(str));

        RC_ASSERT(alloc::isConstant(result));
        RC_ASSERT(Elm::alloc::isEmptyString(result));
    });
}

/// Checks that `fromHex` gives `Nothing` for `"abc"`, which has an odd number of digits. The input is fixed.
///
/// `Nothing` and the empty String are the same constant, so `isEmptyString` is the test for it.
static void test_hex_odd_length_returns_nothing() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("fromHex with odd length returns Nothing", []() {
        initAllocator();

        std::u16string invalid = u"abc";
        HPointer str = alloc::allocString(invalid);

        auto& alloc = Allocator::instance();
        HPointer result = BytesOps::fromHex(Elm::alloc::resolveBytesOrNull(str));

        RC_ASSERT(alloc::isConstant(result));
        RC_ASSERT(Elm::alloc::isEmptyString(result));
    });
}

// ============================================================================
// toList/fromList Tests
// ============================================================================

/// Checks that `fromList` gives back the bytes that `toList` made into a list. The list itself is not examined.
static void test_toList_fromList_roundtrip() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("toList/fromList roundtrips", []() {
        initAllocator();

        std::vector<u8> data = *rc::gen::container<std::vector<u8>>(
            rc::gen::arbitrary<u8>()
        );

        HPointer buf = BytesOps::fromVector(data);
        auto& alloc = Allocator::instance();

        HPointer list = BytesOps::toList(Elm::alloc::resolveBytesOrNull(buf));
        HPointer buf2 = BytesOps::fromList(list);

        RC_ASSERT(BytesOps::toVector(Elm::alloc::resolveBytesOrNull(buf2)) == data);
    });
}

/// Checks that `toList` of the empty Bytes is the empty list. The input is fixed.
static void test_toList_empty() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("toList of empty is empty list", []() {
        initAllocator();

        HPointer buf = BytesOps::empty();
        auto& alloc = Allocator::instance();

        HPointer list = BytesOps::toList(Elm::alloc::resolveBytesOrNull(buf));

        RC_ASSERT(alloc::isNil(list));
    });
}

// ============================================================================
// UTF-8 Encoding/Decoding Tests
// ============================================================================

/// Checks that `decodeUtf8` gives back, in a `Just`, the text that `encodeUtf8` encoded, for characters from 32 to 126.
///
/// At a size of 50 or less, the characters stop at 79, `O`, so no lowercase letter is generated. Does nothing for an
/// empty string.
static void test_utf8_roundtrip_ascii() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("encodeUtf8/decodeUtf8 roundtrips ASCII", []() {
        initAllocator();

        std::string ascii = *rc::gen::container<std::string>(
            rc::gen::inRange<char>(32, 127)
        );

        if (ascii.empty()) return;

        std::u16string u16(ascii.begin(), ascii.end());
        HPointer str = alloc::allocString(u16);
        auto& alloc = Allocator::instance();

        HPointer utf8 = BytesOps::encodeUtf8(Elm::alloc::resolveBytesOrNull(str));
        HPointer decoded = BytesOps::decodeUtf8(Elm::alloc::resolveBytesOrNull(utf8));

        void* decodedObj = Elm::alloc::resolveBytesOrNull(decoded);
        Custom* custom = static_cast<Custom*>(decodedObj);
        RC_ASSERT(custom->ctor == 0);  // Just

        ElmString* result = static_cast<ElmString*>(Elm::alloc::resolveBytesOrNull(custom->values[0].p));
        std::u16string resultStr(reinterpret_cast<const char16_t*>(result->chars), result->header.size);

        RC_ASSERT(resultStr == u16);
    });
}

// ============================================================================
// GC Survival Tests
// ============================================================================

/// Checks that a rooted Bytes value made by `fromVector` keeps its bytes over one minor collection. Empty data gives a
/// constant, which has nothing to move.
static void test_bytebuffer_survives_gc() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("ByteBuffer survives GC", []() {
        auto& alloc = initAllocator();

        std::vector<u8> data = *rc::gen::container<std::vector<u8>>(
            rc::gen::arbitrary<u8>()
        );

        HPointer buf = BytesOps::fromVector(data);

        alloc.getRootSet().addRoot(&buf);

        alloc.minorGC();

        RC_ASSERT(BytesOps::toVector(Elm::alloc::resolveBytesOrNull(buf)) == data);

        alloc.getRootSet().removeRoot(&buf);
    });
}

/// Checks that the rooted result of `append` keeps its bytes over one minor collection. The two inputs are not
/// rooted. If one of them is empty, the result is the other itself.
static void test_appended_buffer_survives_gc() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("appended ByteBuffer survives GC", []() {
        auto& alloc = initAllocator();

        std::vector<u8> a = *rc::gen::container<std::vector<u8>>(
            rc::gen::arbitrary<u8>()
        );
        std::vector<u8> b = *rc::gen::container<std::vector<u8>>(
            rc::gen::arbitrary<u8>()
        );

        HPointer bufA = BytesOps::fromVector(a);
        HPointer bufB = BytesOps::fromVector(b);

        HPointer combined = BytesOps::append(Elm::alloc::resolveBytesOrNull(bufA), Elm::alloc::resolveBytesOrNull(bufB));

        alloc.getRootSet().addRoot(&combined);

        alloc.minorGC();

        std::vector<u8> expected = a;
        expected.insert(expected.end(), b.begin(), b.end());

        RC_ASSERT(BytesOps::toVector(Elm::alloc::resolveBytesOrNull(combined)) == expected);

        alloc.getRootSet().removeRoot(&combined);
    });
}

/// Checks that a rooted String from `toHex` still decodes to the original bytes after one minor collection. The value
/// that is kept is a String, not Bytes. Does nothing for empty data.
static void test_encoded_buffer_survives_gc() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("encoded ByteBuffer survives GC", []() {
        auto& alloc = initAllocator();

        std::vector<u8> data = *rc::gen::container<std::vector<u8>>(
            rc::gen::arbitrary<u8>()
        );

        if (data.empty()) return;

        HPointer buf = BytesOps::fromVector(data);

        HPointer hex = BytesOps::toHex(Elm::alloc::resolveBytesOrNull(buf));

        alloc.getRootSet().addRoot(&hex);

        alloc.minorGC();

        HPointer decoded = BytesOps::fromHex(Elm::alloc::resolveBytesOrNull(hex));
        void* decodedObj = Elm::alloc::resolveBytesOrNull(decoded);
        Custom* custom = static_cast<Custom*>(decodedObj);
        RC_ASSERT(custom->ctor == 0);

        void* innerBuf = Elm::alloc::resolveBytesOrNull(custom->values[0].p);
        RC_ASSERT(BytesOps::toVector(innerBuf) == data);

        alloc.getRootSet().removeRoot(&hex);
    });
}

// ============================================================================
// Test Registration
// ============================================================================

/// Adds the tests in this file to `suite`.
void registerBytesOpsTests(Testing::TestSuite& suite) {
    // Empty tests
    suite.add(Testing::TestCase("BytesOps::empty has zero length", test_empty_has_zero_length));
    suite.add(Testing::TestCase("BytesOps: empty Bytes is the embedded constant (HEAP_071)", test_empty_bytes_is_constant));

    // fromData/toVector tests
    suite.add(Testing::TestCase("BytesOps::fromData preserves bytes", test_fromData_preserves_bytes));
    suite.add(Testing::TestCase("BytesOps::fromVector preserves bytes", test_fromVector_preserves_bytes));

    // Length tests
    suite.add(Testing::TestCase("BytesOps::length matches input", test_length_matches_input));

    // getAt tests
    suite.add(Testing::TestCase("BytesOps::getAt returns correct byte", test_getAt_returns_correct_byte));
    suite.add(Testing::TestCase("BytesOps::getAt out of bounds", test_getAt_out_of_bounds_returns_minus_one));

    // Slice tests
    suite.add(Testing::TestCase("BytesOps::slice extracts subbuffer", test_slice_extracts_subbuffer));
    suite.add(Testing::TestCase("BytesOps::slice clamps to bounds", test_slice_clamps_to_bounds));

    // Integer encoding tests
    suite.add(Testing::TestCase("BytesOps: encode/decode unsigned 8-bit", test_encode_decode_unsigned_int_8));
    suite.add(Testing::TestCase("BytesOps: encode/decode unsigned 16-bit", test_encode_decode_unsigned_int_16));
    suite.add(Testing::TestCase("BytesOps: encode/decode unsigned 32-bit", test_encode_decode_unsigned_int_32));
    suite.add(Testing::TestCase("BytesOps: encode/decode signed 8-bit", test_encode_decode_signed_int_8));
    suite.add(Testing::TestCase("BytesOps: encode/decode signed 16-bit", test_encode_decode_signed_int_16));

    // Float encoding tests
    suite.add(Testing::TestCase("BytesOps: encode/decode float32", test_encode_decode_float32));
    suite.add(Testing::TestCase("BytesOps: encode/decode float64", test_encode_decode_float64));

    // Append tests
    suite.add(Testing::TestCase("BytesOps::append concatenates", test_append_concatenates));
    suite.add(Testing::TestCase("BytesOps::append with empty left", test_append_empty_left));
    suite.add(Testing::TestCase("BytesOps::append with empty right", test_append_empty_right));

    // Equal tests
    suite.add(Testing::TestCase("BytesOps::equal is reflexive", test_equal_reflexive));
    suite.add(Testing::TestCase("BytesOps::equal is symmetric", test_equal_symmetric));
    suite.add(Testing::TestCase("BytesOps::equal detects different", test_equal_detects_different));

    // Hash tests
    suite.add(Testing::TestCase("BytesOps::hash is consistent", test_hash_consistent));

    // Base64 tests
    suite.add(Testing::TestCase("BytesOps: Base64 roundtrip", test_base64_roundtrip));
    suite.add(Testing::TestCase("BytesOps: Base64 empty", test_base64_empty));
    suite.add(Testing::TestCase("BytesOps: Base64 invalid returns Nothing", test_base64_invalid_returns_nothing));

    // Hex tests
    suite.add(Testing::TestCase("BytesOps: hex roundtrip", test_hex_roundtrip));
    suite.add(Testing::TestCase("BytesOps: hex empty", test_hex_empty));
    suite.add(Testing::TestCase("BytesOps: hex length is double", test_hex_length_is_double));
    suite.add(Testing::TestCase("BytesOps: hex invalid returns Nothing", test_hex_invalid_returns_nothing));
    suite.add(Testing::TestCase("BytesOps: hex odd length returns Nothing", test_hex_odd_length_returns_nothing));

    // toList/fromList tests
    suite.add(Testing::TestCase("BytesOps: toList/fromList roundtrip", test_toList_fromList_roundtrip));
    suite.add(Testing::TestCase("BytesOps: toList empty", test_toList_empty));

    // UTF-8 tests
    suite.add(Testing::TestCase("BytesOps: UTF-8 roundtrip ASCII", test_utf8_roundtrip_ascii));

    // GC tests
    suite.add(Testing::TestCase("BytesOps: ByteBuffer survives GC", test_bytebuffer_survives_gc));
    suite.add(Testing::TestCase("BytesOps: appended buffer survives GC", test_appended_buffer_survives_gc));
    suite.add(Testing::TestCase("BytesOps: encoded buffer survives GC", test_encoded_buffer_survives_gc));
}
