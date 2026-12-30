// `Utf8::scan` tells whether a range of bytes is valid UTF-8, whether it is all ASCII, and, if it is valid, how many
// UTF-16 code units it decodes to. If it were wrong, malformed bytes could become a String, or a String could report
// the wrong length, and nothing need crash. These tests check `scan` and the two ASCII helpers beside it, `allAscii`
// and `widenAscii`.
//
// The tests work on plain byte vectors and use no Elm heap. `encodeCp` and `unitsFor` encode a code point and count its
// UTF-16 units without calling the code under test.
//
// What the tests check:
//
// - Valid sequences: a generated list of scalar values (code points that are not surrogates), once encoded, scans as
//   valid, with the expected unit count and ASCII flag.
// - `allAscii`: it agrees with a loop over the bytes. If they are all ASCII, `scan` also reports them valid and ASCII,
//   with one unit per byte.
// - `widenAscii`: each output unit equals its input byte, for bytes below 0x80.
// - Empty input: a null pointer with length 0 scans as valid ASCII with no units.
// - Malformed input: eleven fixed sequences are reported neither valid nor ASCII.
// - Boundaries: the first and last code point of each encoded length, except U+0000, and one mixed string give the
//   expected unit count and ASCII flag.
//
// RapidCheck scales generated numbers by its size parameter, and the test runner's default limit for that is 50. The
// bytes generated for `allAscii` are then all below 16, so a default run never tests that it returns false. The bytes
// for `widenAscii` are at most 64, and few if any generated code points lie above U+88000.
//
// Among what is not tested: an invalid sequence after a valid one, the unit count reported for invalid input, a bad
// continuation byte in a three- or four-byte sequence, and `elm_utf8_decode`, the decoder that calls `scan` to validate
// its input.

#include "Utf8Test.hpp"
#include "../../runtime/src/allocator/Utf8.hpp"
#include "TestHelpers.hpp"
#include <rapidcheck.h>
#include <vector>
#include <cstdint>

using namespace Elm;

// ---------------------------------------------------------------------------
// Reference helpers (independent of the code under test)
// ---------------------------------------------------------------------------

/// Appends the UTF-8 encoding of `cp` to `out`.
///
/// `cp` must be at most 0x10FFFF and not a surrogate, which is not checked.
static void encodeCp(uint32_t cp, std::vector<u8>& out) {
    if (cp < 0x80) {
        out.push_back(static_cast<u8>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<u8>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<u8>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<u8>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<u8>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<u8>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<u8>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<u8>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<u8>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<u8>(0x80 | (cp & 0x3F)));
    }
}

/// Returns how many UTF-16 code units encode the scalar value `cp`: two above U+FFFF, otherwise one.
static uint32_t unitsFor(uint32_t cp) { return cp >= 0x10000 ? 2u : 1u; }

/// Returns the result of `Utf8::scan` over all the bytes of `v`.
static Utf8::ScanResult scanVec(const std::vector<u8>& v) {
    return Utf8::scan(v.data(), v.size());
}

// ---------------------------------------------------------------------------
// Property tests
// ---------------------------------------------------------------------------

/// Checks that an encoded list of scalar values scans as valid, that its unit count is the sum of `unitsFor` over the
/// list, and that `ascii` is set exactly when every value is below 0x80.
///
/// The values are asked for from the whole code point range, less the surrogates. The list may be empty.
static void test_valid_sequences_scan_valid() {
    Testing::rcCheck("encoded scalar sequences scan valid with correct unit count", []() {
        auto cps = *rc::gen::container<std::vector<uint32_t>>(
            rc::gen::suchThat(
                rc::gen::inRange<uint32_t>(0, 0x110000),
                [](uint32_t cp) {
                    return cp <= 0x10FFFF && !(cp >= 0xD800 && cp <= 0xDFFF);
                }));

        std::vector<u8> bytes;
        uint32_t expectedUnits = 0;
        bool expectedAscii = true;
        for (uint32_t cp : cps) {
            encodeCp(cp, bytes);
            expectedUnits += unitsFor(cp);
            if (cp >= 0x80) expectedAscii = false;
        }

        Utf8::ScanResult r = scanVec(bytes);
        RC_ASSERT(r.valid);
        RC_ASSERT(r.utf16Units == expectedUnits);
        RC_ASSERT(r.ascii == expectedAscii);
        // Every code point outside ASCII takes more bytes than units, so the two counts are equal only for ASCII.
        RC_ASSERT(r.ascii == (r.utf16Units == bytes.size()));
    });
}

/// Checks that `allAscii` agrees with a loop that looks for a byte of 0x80 or more, and that `scan` reports a vector
/// with no such byte as valid ASCII with one unit per byte.
///
/// A generated byte can reach 0x80 only at a RapidCheck size of 94 or more. With the runner's default limit of 50,
/// every input is ASCII and only the answer true is tested.
static void test_all_ascii_predicate() {
    Testing::rcCheck("allAscii <=> every byte < 0x80", []() {
        auto bytes = *rc::gen::container<std::vector<u8>>(rc::gen::arbitrary<u8>());
        bool ref = true;
        for (u8 b : bytes) if (b & 0x80) { ref = false; break; }
        RC_ASSERT(Utf8::allAscii(bytes.data(), bytes.size()) == ref);

        if (ref) {
            Utf8::ScanResult r = scanVec(bytes);
            RC_ASSERT(r.valid);
            RC_ASSERT(r.ascii);
            RC_ASSERT(r.utf16Units == bytes.size());
        }
    });
}

/// Checks that `widenAscii` writes, for each byte, a unit of the same value.
///
/// The bytes are asked for from 0 to 127, so sign extension would not be noticed: it differs only from 0x80 upwards.
static void test_widen_ascii() {
    Testing::rcCheck("widenAscii zero-extends", []() {
        auto bytes = *rc::gen::container<std::vector<u8>>(
            rc::gen::inRange<u8>(0, 128));
        std::vector<u16> out(bytes.size());
        Utf8::widenAscii(bytes.data(), bytes.size(), out.data());
        for (size_t i = 0; i < bytes.size(); ++i) {
            RC_ASSERT(out[i] == static_cast<u16>(bytes[i]));
        }
    });
}

// ---------------------------------------------------------------------------
// Fixed inputs: empty, malformed and boundary cases
// ---------------------------------------------------------------------------

/// Checks that `scan` accepts a null pointer with length 0, and reports valid ASCII with no units.
static void test_empty_scans_valid_ascii() {
    Utf8::ScanResult r = Utf8::scan(nullptr, 0);
    TEST_ASSERT(r.valid);
    TEST_ASSERT(r.ascii);
    TEST_ASSERT(r.utf16Units == 0);
}

/// Asserts that `scan` reports `bytes` as neither valid nor ASCII. The unit count is not checked.
static void expectInvalid(std::initializer_list<u8> bytes) {
    std::vector<u8> v(bytes);
    Utf8::ScanResult r = scanVec(v);
    TEST_ASSERT(!r.valid);
    TEST_ASSERT(!r.ascii);
}

/// Asserts that `scan` reports `bytes` as valid, with `units` UTF-16 code units and the ASCII flag equal to `ascii`.
static void expectValidUnits(std::initializer_list<u8> bytes, uint32_t units,
                             bool ascii) {
    std::vector<u8> v(bytes);
    Utf8::ScanResult r = scanVec(v);
    TEST_ASSERT(r.valid);
    TEST_ASSERT(r.utf16Units == units);
    TEST_ASSERT(r.ascii == ascii);
}

/// Checks that `scan` rejects eleven malformed inputs. The fault is in the first sequence of each, so none tests a
/// fault after valid bytes.
static void test_invalid_vectors() {
    expectInvalid({0x80});                   // bare continuation byte
    expectInvalid({0xC2});                   // truncated 2-byte
    expectInvalid({0xE2, 0x82});             // truncated 3-byte
    expectInvalid({0xF0, 0x9F, 0x98});       // truncated 4-byte
    expectInvalid({0xC0, 0x80});             // overlong 2-byte form of U+0000
    expectInvalid({0xE0, 0x80, 0x80});       // overlong 3-byte form of U+0000
    expectInvalid({0xF0, 0x80, 0x80, 0x80}); // overlong 4-byte form of U+0000
    expectInvalid({0xED, 0xA0, 0x80});       // encoded surrogate U+D800
    expectInvalid({0xF4, 0x90, 0x80, 0x80}); // 0x110000, one past the last code point
    expectInvalid({0xF8, 0x88, 0x80, 0x80, 0x80}); // 0xF8 starts no valid sequence
    expectInvalid({0xC2, 0x00});             // second byte is not a continuation byte
}

/// Checks the unit count and ASCII flag at the first and last code point of each encoded length, except U+0000, and for
/// one string that mixes ASCII with a code point above U+FFFF.
static void test_boundary_code_points() {
    // U+007F, the last ASCII code point
    expectValidUnits({0x7F}, 1, true);
    // U+0080, the first two-byte code point
    expectValidUnits({0xC2, 0x80}, 1, false);
    // U+07FF, the last two-byte code point
    expectValidUnits({0xDF, 0xBF}, 1, false);
    // U+0800, the first three-byte code point
    expectValidUnits({0xE0, 0xA0, 0x80}, 1, false);
    // U+FFFF, the last three-byte code point, and the last that is one UTF-16 unit
    expectValidUnits({0xEF, 0xBF, 0xBF}, 1, false);
    // U+10000, the first four-byte code point, and the first that is two UTF-16 units
    expectValidUnits({0xF0, 0x90, 0x80, 0x80}, 2, false);
    // U+10FFFF, the last code point
    expectValidUnits({0xF4, 0x8F, 0xBF, 0xBF}, 2, false);
    // "A", U+1F600, "B": 1 + 2 + 1 units
    expectValidUnits({'A', 0xF0, 0x9F, 0x98, 0x80, 'B'}, 4, false);
}

/// Adds the six tests of this file to `suite`.
void registerUtf8Tests(Testing::TestSuite& suite) {
    suite.add(Testing::TestCase("Utf8::scan valid sequences count units",
                                test_valid_sequences_scan_valid));
    suite.add(Testing::TestCase("Utf8::allAscii matches per-byte predicate",
                                test_all_ascii_predicate));
    suite.add(Testing::TestCase("Utf8::widenAscii zero-extends", test_widen_ascii));
    suite.add(Testing::TestCase("Utf8::scan empty is valid ascii",
                                test_empty_scans_valid_ascii));
    suite.add(Testing::TestCase("Utf8::scan rejects invalid sequences",
                                test_invalid_vectors));
    suite.add(Testing::TestCase("Utf8::scan boundary code points",
                                test_boundary_code_points));
}
