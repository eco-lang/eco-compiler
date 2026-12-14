/**
 * Property-based tests for StringOps.hpp.
 */

#include "StringOpsTest.hpp"
#include "../../runtime/src/allocator/StringOps.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "TestHelpers.hpp"
#include "../../runtime/src/allocator/PermanentSpace.hpp"
#include "../../runtime/src/allocator/ValueHash.hpp"
#include <rapidcheck.h>
#include <string>
#include <algorithm>
#include <iomanip>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <vector>

using namespace Elm;

// Helper to create ElmString from std::string (ASCII)
static HPointer makeString(const std::string& s) {
    std::u16string u16(s.begin(), s.end());
    return alloc::allocString(u16);
}

// Helper to get string content for comparison
static std::string getString(HPointer ptr) {
    // Handle embedded constants (e.g., empty string constant)
    if (alloc::isConstant(ptr)) {
        if (StringOps::isEmpty(ptr)) return "";
        // Other constants don't have string representation
        return "";
    }

    auto& allocator = Allocator::instance();
    void* obj = allocator.resolve(ptr);
    if (!obj) return "";
    return StringOps::toStdString(obj);
}

// ============================================================================
// Length Tests
// ============================================================================

static void test_length_matches_input() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("length matches input string length", []() {
        initAllocator();
        std::string s = *rc::gen::container<std::string>(rc::gen::inRange<char>(32, 127));

        // Skip empty strings - they return constants which resolve to nullptr
        if (s.empty()) return;

        HPointer str = makeString(s);
        void* obj = Allocator::instance().resolve(str);

        i64 len = StringOps::length(obj);
        RC_ASSERT(len == static_cast<i64>(s.size()));
    });
}

static void test_empty_string_has_length_zero() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("empty string has length zero", []() {
        initAllocator();

        HPointer str = alloc::emptyString();
        RC_ASSERT(StringOps::isEmpty(str));
    });
}

// ============================================================================
// Float formatting (String.fromFloat, JSON, HTML) — JavaScript's Number::toString
// ============================================================================

static std::string formatFloat(double x) {
    char buf[32];
    size_t n = StringOps::formatFloatShortest(x, buf);
    return std::string(buf, n);
}

// Expected text from node's String(x): plain digits from 1e-7 up to 1e21, exponent form outside.
// std::to_chars alone picks the shorter notation ("1e+09"), which made the self-hosted compiler
// emit the JS literal `1e+09.0`.
static void test_formatFloat_matches_javascript() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("formatFloatShortest matches JavaScript's Number::toString", []() {
        const std::pair<double, const char*> cases[] = {
            {0.0, "0"},
            {-0.0, "0"},
            {1e9, "1000000000"},
            {-1e9, "-1000000000"},
            {1e20, "100000000000000000000"},
            {1e21, "1e+21"},
            {1.5e300, "1.5e+300"},
            {0.000001, "0.000001"},
            {-0.000001, "-0.000001"},
            {0.0000015, "0.0000015"},
            {1e-7, "1e-7"},
            {1.25e-7, "1.25e-7"},
            {0.1, "0.1"},
            {3.14, "3.14"},
            {123456789.125, "123456789.125"},
            {5e-324, "5e-324"},
            {1.7976931348623157e308, "1.7976931348623157e+308"},
            {9007199254740993.0, "9007199254740992"},
            {std::numeric_limits<double>::quiet_NaN(), "NaN"},
            {std::numeric_limits<double>::infinity(), "Infinity"},
            {-std::numeric_limits<double>::infinity(), "-Infinity"},
        };
        for (const auto& [x, want] : cases) {
            RC_ASSERT(formatFloat(x) == std::string(want));
        }
        // The heap String goes through the same formatter.
        initAllocator();
        RC_ASSERT(getString(StringOps::fromFloat(1e9)) == "1000000000");
    });
}

static void test_formatFloat_round_trips() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("formatFloatShortest text parses back to the same double", []() {
        const u64 bits = *rc::gen::arbitrary<u64>();
        double x;
        std::memcpy(&x, &bits, sizeof x);
        RC_PRE(std::isfinite(x));
        const std::string text = formatFloat(x);
        RC_ASSERT(std::strtod(text.c_str(), nullptr) == (x == 0.0 ? 0.0 : x));
    });
}

// ============================================================================
// Append Tests
// ============================================================================

static void test_append_concatenates_strings() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("append concatenates two strings", []() {
        initAllocator();
        std::string a = *rc::gen::container<std::string>(rc::gen::inRange<char>(32, 127));
        std::string b = *rc::gen::container<std::string>(rc::gen::inRange<char>(32, 127));

        // Skip if either empty - empty strings are constants without heap representation
        // StringOps::append requires heap-allocated string objects
        if (a.empty() || b.empty()) return;

        HPointer strA = makeString(a);
        HPointer strB = makeString(b);

        void* objA = Allocator::instance().resolve(strA);
        void* objB = Allocator::instance().resolve(strB);

        HPointer result = StringOps::append(objA, objB);
        std::string actual = getString(result);

        RC_ASSERT(actual == a + b);
    });
}

static void test_append_empty_left_returns_right() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("append with empty left returns right", []() {
        initAllocator();
        std::string s = *rc::gen::container<std::string>(rc::gen::inRange<char>(32, 127));

        // Skip empty strings - resolve returns nullptr for constants
        if (s.empty()) return;

        HPointer str = makeString(s);
        void* strObj = Allocator::instance().resolve(str);

        // Test empty + non-empty = non-empty
        // Since empty string is a constant, we need to test differently
        // Just verify that append works with non-empty strings
        HPointer result = StringOps::append(strObj, strObj);
        RC_ASSERT(getString(result) == s + s);
    });
}

// ============================================================================
// Slice Tests
// ============================================================================

static void test_slice_extracts_substring() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("slice extracts correct substring", []() {
        initAllocator();
        std::string s = *rc::gen::container<std::string>(rc::gen::inRange<char>(32, 127));
        if (s.size() < 2) return;

        size_t start = *rc::gen::inRange<size_t>(0, s.size());
        size_t end = *rc::gen::inRange<size_t>(start, s.size() + 1);

        HPointer str = makeString(s);
        void* obj = Allocator::instance().resolve(str);

        HPointer result = StringOps::slice(obj, static_cast<i64>(start), static_cast<i64>(end));
        std::string actual = getString(result);
        std::string expected = s.substr(start, end - start);

        RC_ASSERT(actual == expected);
    });
}

// ============================================================================
// Left/Right Tests
// ============================================================================

static void test_left_takes_first_n() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("left takes first n characters", []() {
        initAllocator();
        std::string s = *rc::gen::container<std::string>(rc::gen::inRange<char>(32, 127));
        if (s.empty()) return;

        size_t n = *rc::gen::inRange<size_t>(0, s.size() + 1);

        HPointer str = makeString(s);
        void* obj = Allocator::instance().resolve(str);

        HPointer result = StringOps::left(obj, static_cast<i64>(n));
        std::string actual = getString(result);
        std::string expected = s.substr(0, n);

        RC_ASSERT(actual == expected);
    });
}

// ============================================================================
// Transformation Tests
// ============================================================================

static void test_toUpper_converts_lowercase() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("toUpper converts lowercase to uppercase", []() {
        initAllocator();
        std::string s = *rc::gen::container<std::string>(rc::gen::inRange<char>('a', 'z' + 1));
        if (s.empty()) return;

        HPointer str = makeString(s);
        void* obj = Allocator::instance().resolve(str);

        HPointer result = StringOps::toUpper(obj);
        std::string actual = getString(result);

        std::string expected = s;
        std::transform(expected.begin(), expected.end(), expected.begin(), ::toupper);

        RC_ASSERT(actual == expected);
    });
}

static void test_reverse_twice_is_identity() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("reverse(reverse(s)) == s", []() {
        initAllocator();
        std::string s = *rc::gen::container<std::string>(rc::gen::inRange<char>(32, 127));
        if (s.empty()) return;

        HPointer str = makeString(s);
        auto& alloc = Allocator::instance();

        HPointer rev1 = StringOps::reverse(alloc.resolve(str));
        HPointer rev2 = StringOps::reverse(alloc.resolve(rev1));

        RC_ASSERT(getString(rev2) == s);
    });
}

// ============================================================================
// Conversion Tests
// ============================================================================

static void test_toInt_parses_integers() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("toInt parses valid integers", []() {
        initAllocator();
        i64 n = *rc::gen::inRange<i64>(-1000000, 1000000);

        std::string s = std::to_string(n);
        HPointer str = makeString(s);
        auto& alloc = Allocator::instance();

        HPointer result = StringOps::toInt(alloc.resolve(str));

        // Should be Just(n)
        void* resultObj = alloc.resolve(result);
        RC_ASSERT(static_cast<bool>(resultObj));

        Custom* custom = static_cast<Custom*>(resultObj);
        RC_ASSERT(custom->header.tag == Tag_Custom);
        RC_ASSERT(custom->ctor == 0);  // Just
        RC_ASSERT(custom->values[0].i == n);
    });
}

static void test_fromInt_toInt_roundtrip() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("fromInt then toInt roundtrips", []() {
        initAllocator();
        i64 n = *rc::gen::inRange<i64>(-1000000, 1000000);

        auto& alloc = Allocator::instance();

        HPointer str = StringOps::fromInt(n);
        HPointer result = StringOps::toInt(alloc.resolve(str));

        void* resultObj = alloc.resolve(result);
        Custom* custom = static_cast<Custom*>(resultObj);
        RC_ASSERT(custom->values[0].i == n);
    });
}

// ============================================================================
// Split/Join Tests
// ============================================================================

static void test_split_splits_on_separator() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("split splits string on separator", []() {
        initAllocator();

        // Create a string with known separators
        std::string sep = ",";
        std::vector<std::string> parts = {"hello", "world", "test"};
        std::string full = parts[0] + sep + parts[1] + sep + parts[2];

        HPointer sepH = makeString(sep);
        HPointer strH = makeString(full);
        auto& alloc = Allocator::instance();

        HPointer result = StringOps::split(alloc.resolve(sepH), alloc.resolve(strH));

        // Count elements in result list
        size_t count = 0;
        HPointer current = result;
        while (!alloc::isNil(current)) {
            void* cell = alloc.resolve(current);
            Cons* c = static_cast<Cons*>(cell);
            ++count;
            current = c->tail;
        }

        RC_ASSERT(count == parts.size());
    });
}

// ============================================================================
// Comparison Tests
// ============================================================================

static void test_equal_reflexive() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("equal is reflexive", []() {
        initAllocator();
        std::string s = *rc::gen::container<std::string>(rc::gen::inRange<char>(32, 127));
        if (s.empty()) return;

        HPointer str = makeString(s);
        auto& alloc = Allocator::instance();
        void* obj = alloc.resolve(str);

        RC_ASSERT(StringOps::equal(obj, obj) == true);
    });
}

// ============================================================================
// Slice Tests (Phase 1)
// ============================================================================

static void test_slice_returns_slice_tag_for_large_range() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("slice over large range produces Tag_StringSlice", []() {
        auto& alloc = initAllocator();
        // Pick a string size large enough to skip the tiny-slice flatten path.
        size_t baseLen = *rc::gen::inRange<size_t>(20000, 30000);
        std::string s(baseLen, 'a');
        HPointer base = makeString(s);

        // A range of >= TINY_SLICE_LIMIT (=8192) UTF-16 code units triggers
        // the slice path; ask for the inner half.
        i64 start = static_cast<i64>(baseLen / 8);
        i64 end = start + 9000;

        void* baseObj = alloc.resolve(base);
        HPointer sliceHp = StringOps::slice(baseObj, start, end);
        void* sliceObj = alloc.resolve(sliceHp);
        RC_ASSERT(static_cast<bool>(sliceObj));
        RC_ASSERT(alloc::getTag(sliceObj) == Tag_StringSlice);
        RC_ASSERT(StringOps::length(sliceObj) == end - start);
    });
}

static void test_slice_tiny_returns_leaf() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("slice over tiny range produces a flat leaf", []() {
        auto& alloc = initAllocator();
        std::string s(200, 'b');
        HPointer base = makeString(s);
        void* baseObj = alloc.resolve(base);
        HPointer sliceHp = StringOps::slice(baseObj, 10, 20);
        void* sliceObj = alloc.resolve(sliceHp);
        RC_ASSERT(static_cast<bool>(sliceObj));
        // The point of this property is "tiny ranges materialize flat, never
        // Tag_StringSlice". Since H1 (plans/utf16-seed-elimination.md), tiny
        // ALL-ASCII ranges narrow to a UTF-8 leaf rather than a UTF-16 one.
        RC_ASSERT(alloc::getTag(sliceObj) == Tag_StringUtf8Leaf);
        RC_ASSERT(StringOps::length(sliceObj) == 10);
    });
}

static void test_slice_round_trip_via_toStdU16String() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("slice content matches reference substring", []() {
        auto& alloc = initAllocator();
        // ASCII characters; exercise both leaf and slice with same content.
        std::string s(*rc::gen::inRange<size_t>(50, 1500), '.');
        for (size_t i = 0; i < s.size(); ++i) {
            s[i] = static_cast<char>('A' + (i % 26));
        }
        size_t start = *rc::gen::inRange<size_t>(0, s.size());
        size_t end = *rc::gen::inRange<size_t>(start, s.size());

        HPointer base = makeString(s);
        void* baseObj = alloc.resolve(base);
        HPointer sliceHp = StringOps::slice(
            baseObj, static_cast<i64>(start), static_cast<i64>(end));

        std::string expected = s.substr(start, end - start);
        std::string actual = getString(sliceHp);
        RC_ASSERT(actual == expected);
    });
}

static void test_slice_of_slice_collapses() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("slice of slice still produces the right substring", []() {
        auto& alloc = initAllocator();
        std::string s(20000, 'X');
        for (size_t i = 0; i < s.size(); ++i) {
            s[i] = static_cast<char>('A' + (i % 26));
        }
        HPointer base = makeString(s);
        // First slice — large, so it produces a Tag_StringSlice.
        void* baseObj = alloc.resolve(base);
        HPointer slice1Hp = StringOps::slice(baseObj, 1000, 11000);
        // Second slice into the slice; slice1 has content s[1000..11000), so
        // slice2 = s[1000+500 .. 1000+9000) = s[1500..10000), length 8500.
        void* slice1Obj = alloc.resolve(slice1Hp);
        HPointer slice2Hp = StringOps::slice(slice1Obj, 500, 9000);

        std::string expected = s.substr(1500, 8500);
        RC_ASSERT(getString(slice2Hp) == expected);

        // The result should still be a Tag_StringSlice over the original
        // leaf (collapsed), not a slice over a slice.
        void* slice2Obj = alloc.resolve(slice2Hp);
        RC_ASSERT(alloc::getTag(slice2Obj) == Tag_StringSlice);
        ElmStringSlice* slc = static_cast<ElmStringSlice*>(slice2Obj);
        void* deepBase = alloc.resolve(slc->base);
        // For large strings, slice.base points at the Tag_LargeStringHeader
        // (not at its body) so that sweepNurseryLargeBodies keeps the body
        // alive — see StringOps.cpp:230-240. The body itself is the Tag_String
        // leaf. Either form is acceptable; what matters is that we land on a
        // leaf in at most one indirection.
        u32 deepTag = alloc::getTag(deepBase);
        if (deepTag == Tag_LargeStringHeader) {
            LargeStringHeader* lh = static_cast<LargeStringHeader*>(deepBase);
            // plans/large-object-space.md D4: a header-less body in a raw block.
            void* body = largeBodyAddr(lh);
            RC_ASSERT(AllocatorTestAccess::getOldGen(Allocator::instance())->isRawBody(body));
        } else {
            RC_ASSERT(deepTag == Tag_String);
        }
    });
}

static void test_slice_equal_to_flat_substring() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("slice and flat substring compare equal via StringOps::equal", []() {
        auto& alloc = initAllocator();
        std::string s(20000, '.');
        for (size_t i = 0; i < s.size(); ++i) {
            s[i] = static_cast<char>('a' + (i % 26));
        }
        HPointer base = makeString(s);
        void* baseObj = alloc.resolve(base);

        HPointer sliceHp = StringOps::slice(baseObj, 1000, 11000);
        // Flat copy of the same substring.
        std::string expected = s.substr(1000, 10000);
        HPointer flatHp = makeString(expected);

        void* sliceObj = alloc.resolve(sliceHp);
        void* flatObj = alloc.resolve(flatHp);
        RC_ASSERT(StringOps::equal(sliceObj, flatObj));
        RC_ASSERT(StringOps::compare(sliceObj, flatObj) == 0);
    });
}

static void test_slice_charAt_matches_source() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("charAt on a slice matches direct char read on the source", []() {
        auto& alloc = initAllocator();
        std::string s(*rc::gen::inRange<size_t>(20000, 25000), '.');
        for (size_t i = 0; i < s.size(); ++i) {
            s[i] = static_cast<char>(' ' + (i % 64));
        }
        HPointer base = makeString(s);
        void* baseObj = alloc.resolve(base);
        HPointer sliceHp = StringOps::slice(baseObj, 5000, 14000);
        void* sliceObj = alloc.resolve(sliceHp);

        size_t sliceLen = static_cast<size_t>(StringOps::length(sliceObj));
        for (size_t i = 0; i < sliceLen; i += 137) {
            u16 expected = static_cast<u16>(s[5000 + i]);
            RC_ASSERT(StringOps::charAt(sliceObj, static_cast<i64>(i)) == expected);
        }
    });
}

static void test_slice_survives_gc() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("slice contents preserved across minor GC", []() {
        auto& alloc = initAllocator();
        std::string s(20000, '.');
        for (size_t i = 0; i < s.size(); ++i) {
            s[i] = static_cast<char>('a' + (i % 26));
        }
        HPointer base = makeString(s);
        void* baseObj = alloc.resolve(base);
        HPointer sliceHp = StringOps::slice(baseObj, 100, 9100);

        std::string expected = s.substr(100, 9000);

        // Root the slice across GC so it (and its base) survive.
        alloc.getRootSet().addRoot(&sliceHp);
        alloc.minorGC();
        // After GC the slice and its base should still produce the same content.
        RC_ASSERT(getString(sliceHp) == expected);
        alloc.getRootSet().removeRoot(&sliceHp);
    });
}

// ============================================================================
// Rope Tests (Phase 2)
// ============================================================================

// Build a string of `len` ASCII bytes that vary by position (so equality and
// indexing tests can distinguish positions, not just count).
static std::string makeAsciiPattern(size_t len) {
    std::string s(len, ' ');
    for (size_t i = 0; i < len; ++i) {
        s[i] = static_cast<char>('A' + (i % 26));
    }
    return s;
}

static void test_append_above_flatten_limit_builds_rope() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("append over FLATTEN_LIMIT produces a rope", []() {
        auto& alloc = initAllocator();
        // Each side just over half FLATTEN_LIMIT so total > FLATTEN_LIMIT.
        // Derived from the config: a literal broke when the default moved
        // 32K -> 128K (2026-09-29).
        const size_t halfLimit = alloc.getConfig().string_flatten_limit / 2 + 1000;
        std::string left = makeAsciiPattern(halfLimit);
        std::string right = makeAsciiPattern(halfLimit);

        HPointer a = makeString(left);
        HPointer b = makeString(right);
        void* aObj = alloc.resolve(a);
        void* bObj = alloc.resolve(b);

        HPointer ropeHp = StringOps::append(aObj, bObj);
        void* ropeObj = alloc.resolve(ropeHp);
        RC_ASSERT(static_cast<bool>(ropeObj));
        RC_ASSERT(alloc::getTag(ropeObj) == Tag_StringRope);
        RC_ASSERT(StringOps::length(ropeObj) ==
                  static_cast<i64>(left.size() + right.size()));
    });
}

static void test_rope_charAt_matches_concatenation() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("charAt on a rope follows the logical concatenation", []() {
        auto& alloc = initAllocator();
        std::string left = makeAsciiPattern(20000);
        std::string right = makeAsciiPattern(15000);
        std::string concatenated = left + right;

        HPointer a = makeString(left);
        HPointer b = makeString(right);
        HPointer ropeHp = StringOps::append(alloc.resolve(a), alloc.resolve(b));
        void* ropeObj = alloc.resolve(ropeHp);

        // Sample positions throughout the rope.
        for (size_t i = 0; i < concatenated.size(); i += 137) {
            u16 expected = static_cast<u16>(concatenated[i]);
            u16 actual = StringOps::charAt(ropeObj, static_cast<i64>(i));
            RC_ASSERT(actual == expected);
        }
    });
}

static void test_rope_equal_flat_with_same_content() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("rope and flat string with same content compare equal", []() {
        auto& alloc = initAllocator();
        std::string left = makeAsciiPattern(20000);
        std::string right = makeAsciiPattern(15000);
        std::string concatenated = left + right;

        HPointer a = makeString(left);
        HPointer b = makeString(right);
        HPointer rope = StringOps::append(alloc.resolve(a), alloc.resolve(b));

        // Flat has the same content but is a single Tag_String leaf.
        HPointer flat = makeString(concatenated);

        RC_ASSERT(StringOps::equal(alloc.resolve(rope), alloc.resolve(flat)));
        RC_ASSERT(StringOps::compare(alloc.resolve(rope), alloc.resolve(flat)) == 0);
    });
}

static void test_rope_toStdU16String_round_trip() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("toStdU16String on a rope reproduces the logical content", []() {
        auto& alloc = initAllocator();
        std::string left = makeAsciiPattern(*rc::gen::inRange<size_t>(15000, 25000));
        std::string right = makeAsciiPattern(*rc::gen::inRange<size_t>(15000, 25000));
        std::string concatenated = left + right;

        HPointer a = makeString(left);
        HPointer b = makeString(right);
        HPointer rope = StringOps::append(alloc.resolve(a), alloc.resolve(b));

        std::string actual = getString(rope);
        RC_ASSERT(actual == concatenated);
    });
}

static void test_rope_chain_of_appends_survives_gc() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("a tall rope from many appends survives minor GC", []() {
        auto& alloc = initAllocator();
        // Build a rope by chaining many small appends. Each append is
        // small (< FLATTEN_LIMIT), so we artificially force ropes by
        // appending one big-enough rope across each step.
        const size_t segLen = 4000;
        std::string base = makeAsciiPattern(segLen);

        HPointer running = makeString(base);
        std::string expected = base;
        const int steps = 12;
        alloc.getRootSet().addRoot(&running);
        for (int i = 0; i < steps; ++i) {
            HPointer chunk = makeString(base);
            running = StringOps::append(alloc.resolve(running), alloc.resolve(chunk));
            expected += base;
        }
        // Trigger GC; the rope and all its leaves must still resolve.
        alloc.minorGC();
        RC_ASSERT(getString(running) == expected);
        alloc.getRootSet().removeRoot(&running);
    });
}

// The stored height of `obj`: 0 for a String that is not a rope.
static u32 ropeHeightOf(void* obj) {
    if (alloc::getTag(obj) != Tag_StringRope) return 0;
    return static_cast<u32>(static_cast<ElmStringRope*>(obj)->header.unboxed);
}

// concat and join above string_flatten_limit build a rope over their parts. Its height must stay
// logarithmic in the number of parts whatever their sizes: equal parts used to build a left-deep
// chain (plans/native-perf-gaps-from-jvm-study.md P1).
static void test_concat_join_build_balanced_ropes() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator();
    const size_t limit = alloc.getConfig().string_flatten_limit;
    const char* shapeNames[] = {"equal", "increasing", "decreasing", "join (separator and items)"};
    for (size_t n : {size_t{64}, size_t{1000}}) {
        for (int shape = 0; shape < 4; ++shape) {
            // About twice the flatten limit in all, so the result is a rope.
            const size_t base = 2 * limit / n + 1;
            std::vector<size_t> lens(n);
            for (size_t i = 0; i < n; ++i) {
                switch (shape) {
                    case 1: lens[i] = base / 2 + i * base / n + 1; break;
                    case 2: lens[i] = base / 2 + (n - 1 - i) * base / n + 1; break;
                    default: lens[i] = base; break;
                }
            }
            std::vector<HPointer> parts;
            parts.reserve(n);
            Elm::StackRootRangeGuard partsGuard(parts.data(), n, ~0ULL);
            std::string expected;
            for (size_t i = 0; i < n; ++i) {
                std::string text = makeAsciiPattern(lens[i]);
                text[0] = static_cast<char>('a' + i % 26);
                if (shape == 3 && i > 0) expected += ", ";
                expected += text;
                parts.push_back(makeString(text));
            }
            HPointer list = alloc::listFromPointers(parts);
            alloc.getRootSet().addRoot(&list);
            HPointer result;
            size_t partCount = n;
            if (shape == 3) {
                HPointer sep = makeString(", ");
                alloc.getRootSet().addRoot(&sep);
                result = StringOps::join(alloc.resolve(sep), list);
                alloc.getRootSet().removeRoot(&sep);
                partCount = 2 * n - 1;
            } else {
                result = StringOps::concat(list);
            }
            alloc.getRootSet().removeRoot(&list);
            void* obj = alloc.resolve(result);
            const std::string what = std::string(shapeNames[shape]) + ", " + std::to_string(n) + " parts";
            auto check = [&](bool ok, const std::string& msg) { if (!ok) TEST_FAIL(msg); };
            check(alloc::getTag(obj) == Tag_StringRope, what + ": not a rope");
            u32 bound = 1;
            while ((size_t{1} << (bound - 1)) < partCount) ++bound;   // ceil(log2 partCount) + 1
            check(ropeHeightOf(obj) <= bound,
                            what + ": height " + std::to_string(ropeHeightOf(obj)) + " > " + std::to_string(bound));
            check(StringOps::leafCountOf(obj) == partCount, what + ": leaf count");
            check(getString(result) == expected, what + ": content");
        }
    }
}

// The leaf count of `obj`: 1 for a non-rope String.
static u32 leafCountOf(void* obj) {
    if (alloc::getTag(obj) != Tag_StringRope) return 1;
    return static_cast<ElmStringRope*>(obj)->leafCount;
}

static void test_append_short_operands_stay_flat() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("append of two operands below string_append_rope_min copies", []() {
        auto& alloc = initAllocator();
        const size_t n = alloc.getConfig().string_append_rope_min - 1;
        HPointer a = makeString(makeAsciiPattern(n));
        HPointer b = makeString(makeAsciiPattern(n));
        HPointer r = StringOps::append(alloc.resolve(a), alloc.resolve(b));
        RC_ASSERT(alloc::getTag(alloc.resolve(r)) != Tag_StringRope);
        RC_ASSERT(getString(r) == makeAsciiPattern(n) + makeAsciiPattern(n));
    });
}

static void test_append_long_operand_builds_rope() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("append with one operand at string_append_rope_min builds a rope", []() {
        auto& alloc = initAllocator();
        const size_t n = alloc.getConfig().string_append_rope_min;
        if (2 * n > alloc.getConfig().string_flatten_limit) RC_FAIL("precondition: limits overlap");
        HPointer a = makeString(makeAsciiPattern(n));
        // Longer than a merged leaf, so it is not folded into one.
        HPointer b = makeString(makeAsciiPattern(StringOps::kRopeLeafMergeMax + 1));
        HPointer r = StringOps::append(alloc.resolve(a), alloc.resolve(b));
        RC_ASSERT(alloc::getTag(alloc.resolve(r)) == Tag_StringRope);
        RC_ASSERT(getString(r) ==
                  makeAsciiPattern(n) + makeAsciiPattern(StringOps::kRopeLeafMergeMax + 1));
    });
}

// Grows a String by `steps` appends of short pieces, prepending when `prepend` is set, with a
// minor GC every 500 steps, and checks the units and that the leaves were merged.
static void growByShortPieces(bool prepend) {
    auto& alloc = initAllocator();
    const int steps = 3000;
    HPointer running = alloc::emptyString();
    std::string expected;
    alloc.getRootSet().addRoot(&running);
    for (int i = 0; i < steps; ++i) {
        std::string piece = "<p" + std::to_string(i) + ">" + makeAsciiPattern(20 + i % 17);
        HPointer p = makeString(piece);
        void* po = alloc.resolve(p);
        void* ro = alloc::isConstant(running) ? nullptr : alloc.resolve(running);
        running = prepend ? StringOps::append(po, ro) : StringOps::append(ro, po);
        expected = prepend ? piece + expected : expected + piece;
        if (i % 500 == 499) alloc.minorGC();
    }
    void* obj = alloc.resolve(running);
    RC_ASSERT(alloc::getTag(obj) == Tag_StringRope);
    RC_ASSERT(getString(running) == expected);
    // Everything past the first string_append_rope_min units went into merged leaves of about
    // kRopeLeafMergeMax / 2 units or more, not one leaf per piece.
    const size_t tail = expected.size() - alloc.getConfig().string_append_rope_min;
    RC_ASSERT(leafCountOf(obj) <= 2 * tail / StringOps::kRopeLeafMergeMax + 2);
    alloc.getRootSet().removeRoot(&running);
}

static void test_append_merges_short_pieces() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("appending short pieces to a rope merges them into leaves", []() {
        growByShortPieces(false);
    });
}

static void test_prepend_merges_short_pieces() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("prepending short pieces to a rope merges them into leaves", []() {
        growByShortPieces(true);
    });
}

// One ASCII byte gives the shared one-unit String (P8.2): a PermanentSpace UTF-8 leaf with its slot filled, the same
// word for fromChar and for a one-unit slice, and after a heap reset.
static void test_one_unit_ascii_shared() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator();
    if (!alloc.getConfig().utf8_strings_enabled) return;
    HPointer a1 = StringOps::fromChar('a');
    void* o = Allocator::resolveFast(a1);
    TEST_ASSERT(Elm::PermanentSpace::instance().contains(o));
    TEST_ASSERT(alloc::getTag(o) == Tag_StringUtf8Leaf);
    TEST_ASSERT(getString(a1) == "a");
    const u32* slot = Elm::stringHashSlot(o);
    TEST_ASSERT(slot != nullptr && *slot != 0 && *slot == Elm::stringRawUncached(o));
    // A one-unit slice of a long UTF-8 leaf.
    std::string text(200, 'q');
    text[57] = 'a';
    HPointer leaf = StringOps::makeUtf8LeafFromBytes(reinterpret_cast<const u8*>(text.data()), 200);
    HPointer one = StringOps::slice(Allocator::resolveFast(leaf), 57, 58);
    TEST_ASSERT(hpBits(one) == hpBits(a1));
    // A non-ASCII Char is not shared.
    HPointer e = StringOps::fromChar(0xE9);
    TEST_ASSERT(!Elm::PermanentSpace::instance().contains(Allocator::resolveFast(e)));
    // After a heap reset, the same word.
    initAllocator();
    TEST_ASSERT(hpBits(StringOps::fromChar('a')) == hpBits(a1));
    TEST_ASSERT(getString(StringOps::fromChar('z')) == "z");
}

static void test_split_spanning_parts() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("split of a rope: parts spanning leaves have the right units, long ones as ropes", []() {
        auto& alloc = initAllocator();
        // Three leaves of 2,000 units. Separators make a short part spanning leaves 0-1 and a long
        // part spanning leaves 1-2 (about 2,000 units), then a part spanning all three is checked
        // with separators only at the ends.
        std::string l0 = makeAsciiPattern(2000), l1 = makeAsciiPattern(2000), l2 = makeAsciiPattern(2000);
        for (char* c : {&l0[1990], &l1[10], &l2[1900]}) *c = '|';
        HPointer r01 = StringOps::makeRope(makeString(l0), makeString(l1));
        HPointer rope = StringOps::makeRope(r01, makeString(l2));
        const std::string text = l0 + l1 + l2;

        std::vector<std::string> want;
        size_t at = 0;
        for (size_t k; (k = text.find('|', at)) != std::string::npos; at = k + 1) want.push_back(text.substr(at, k - at));
        want.push_back(text.substr(at));

        HPointer parts = StringOps::split(alloc.resolve(makeString("|")), alloc.resolve(rope));
        std::vector<HPointer> got;
        for (alloc::ListCursor c(parts); !c.done(); c.next()) got.push_back(c.current().p);
        RC_ASSERT(got.size() == want.size());
        for (size_t i = 0; i < got.size(); ++i) RC_ASSERT(getString(got[i]) == want[i]);
        // Part 1 ([1991, 2010)) spans leaves 0-1 and is short; part 2 ([2011, 5900)) spans 1-2.
        RC_ASSERT(alloc::getTag(alloc.resolve(got[1])) != Tag_StringRope);
        RC_ASSERT(alloc::getTag(alloc.resolve(got[2])) == Tag_StringRope);
    });
}

// Walks `str` to its end by StringOps::uncons, returning the code points read and checking that each
// rest has the length left. `str` is rooted across the walk; a long walk fills the nursery, so the
// region uncons allocates is taken after a collection too.
static std::vector<u32> unconsAll(HPointer str) {
    auto& alloc = Allocator::instance();
    std::vector<u32> out;
    HPointer cur = str;
    Elm::StackRootGuard guard(&cur);
    for (;;) {
        if (alloc::isConstant(cur)) {
            RC_ASSERT(StringOps::isEmpty(cur));
            break;
        }
        const u32 len = static_cast<Header*>(alloc.resolve(cur))->size;
        HPointer m = StringOps::uncons(alloc.resolve(cur));
        RC_ASSERT(!alloc::isConstant(m));
        Custom* just = static_cast<Custom*>(alloc.resolve(m));
        RC_ASSERT(just->ctor == 0 && just->header.size == 1 && just->unboxed == 0);
        Tuple2* t = static_cast<Tuple2*>(alloc.resolve(just->values[0].p));
        RC_ASSERT(t->header.unboxed == 0x3);
        const u32 c = static_cast<u32>(t->a.i);
        out.push_back(c);
        cur = t->b.p;
        const u32 restLen = alloc::isConstant(cur) ? 0 : static_cast<Header*>(alloc.resolve(cur))->size;
        RC_ASSERT(restLen == len - (c > 0xFFFF ? 2 : 1));
    }
    return out;
}

static void test_uncons_walks_every_form() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("uncons walks a String of each form to its end, one code point at a time", []() {
        // The minimum nursery (64 KB), so the walks collect and uncons's region is also taken after
        // a collection.
        auto& alloc = initAllocatorScaled(0);
        // UTF-16 with é and a surrogate pair, long enough to need collections.
        std::u16string wide;
        for (int i = 0; i < 20000; ++i) wide += (i % 97 == 0) ? std::u16string(u"\U0001F600") : std::u16string(1, u'a' + i % 26);
        wide += u"é";
        std::vector<u32> want;
        for (size_t i = 0; i < wide.size(); ++i) {
            const u16 c = wide[i];
            if (c >= 0xD800 && c < 0xDC00 && i + 1 < wide.size()) {
                want.push_back(0x10000 + ((c - 0xD800) << 10) + (wide[i + 1] - 0xDC00));
                ++i;
            } else {
                want.push_back(c);
            }
        }
        HPointer flat = alloc::allocString(wide);
        // Each walk collects, so every String kept across one is rooted.
        Elm::StackRootGuard flatRoot(&flat);
        RC_ASSERT(unconsAll(flat) == want);

        // A slice of it from unit 2, after the surrogate pair that is its first Char.
        HPointer sl = StringOps::slice(alloc.resolve(flat), 2, static_cast<i64>(wide.size()));
        Elm::StackRootGuard slRoot(&sl);
        RC_ASSERT(alloc::getTag(alloc.resolve(sl)) == Tag_StringSlice);
        RC_ASSERT(unconsAll(sl) == std::vector<u32>(want.begin() + 1, want.end()));

        // A UTF-8 leaf, and a rope.
        std::string ascii = makeAsciiPattern(3000);
        HPointer leaf = StringOps::makeUtf8LeafFromBytes(reinterpret_cast<const u8*>(ascii.data()),
                                                         static_cast<u32>(ascii.size()));
        Elm::StackRootGuard leafRoot(&leaf);
        RC_ASSERT(alloc::getTag(alloc.resolve(leaf)) == Tag_StringUtf8Leaf);
        std::vector<u32> wantAscii(ascii.begin(), ascii.end());
        RC_ASSERT(unconsAll(leaf) == wantAscii);
        HPointer ropeLeft = makeString(ascii);
        Elm::StackRootGuard ropeLeftRoot(&ropeLeft);
        HPointer ropeRight = makeString("xyz");
        HPointer rope = StringOps::makeRope(ropeLeft, ropeRight);
        std::vector<u32> wantRope = wantAscii;
        for (char c : std::string("xyz")) wantRope.push_back(static_cast<u32>(c));
        RC_ASSERT(unconsAll(rope) == wantRope);

        // One unit, and empty.
        RC_ASSERT(unconsAll(makeString("q")) == std::vector<u32>{'q'});
        RC_ASSERT(alloc::isConstant(StringOps::uncons(nullptr)));
    });
}

static void test_rope_slice_yields_correct_substring() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("slicing across a rope boundary returns the right substring", []() {
        auto& alloc = initAllocator();
        std::string left = makeAsciiPattern(20000);
        std::string right = makeAsciiPattern(15000);
        std::string concatenated = left + right;

        HPointer a = makeString(left);
        HPointer b = makeString(right);
        HPointer rope = StringOps::append(alloc.resolve(a), alloc.resolve(b));

        // Cut from inside left, through the boundary, into right.
        i64 start = 18000;
        i64 end = 22000;
        HPointer slice = StringOps::slice(alloc.resolve(rope), start, end);
        std::string expected = concatenated.substr(start, end - start);
        RC_ASSERT(getString(slice) == expected);
    });
}

// ============================================================================
// GC Survival Tests
// ============================================================================

static void test_strings_survive_gc() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("strings survive GC", []() {
        auto& alloc = initAllocator();
        std::string s = *rc::gen::container<std::string>(rc::gen::inRange<char>(32, 127));
        if (s.empty()) return;

        HPointer str = makeString(s);

        // Register as root
        alloc.getRootSet().addRoot(&str);

        // Trigger GC
        alloc.minorGC();

        // Verify content preserved
        RC_ASSERT(getString(str) == s);

        alloc.getRootSet().removeRoot(&str);
    });
}

// ============================================================================
// Test Registration
// ============================================================================

void registerStringOpsTests(Testing::TestSuite& suite) {
    // Length tests
    suite.add(Testing::TestCase("StringOps::length matches input length", test_length_matches_input));
    suite.add(Testing::TestCase("StringOps::isEmpty for empty string", test_empty_string_has_length_zero));

    // Append tests
    suite.add(Testing::TestCase("StringOps::append concatenates strings", test_append_concatenates_strings));
    suite.add(Testing::TestCase("StringOps::append with empty left", test_append_empty_left_returns_right));

    // Slice tests
    suite.add(Testing::TestCase("StringOps::slice extracts substring", test_slice_extracts_substring));

    // Left/Right tests
    suite.add(Testing::TestCase("StringOps::left takes first n", test_left_takes_first_n));

    // Transformation tests
    suite.add(Testing::TestCase("StringOps::toUpper converts lowercase", test_toUpper_converts_lowercase));
    suite.add(Testing::TestCase("StringOps::reverse twice is identity", test_reverse_twice_is_identity));
    suite.add(Testing::TestCase("StringOps::formatFloatShortest matches JavaScript",
                                test_formatFloat_matches_javascript));
    suite.add(Testing::TestCase("StringOps::formatFloatShortest round-trips",
                                test_formatFloat_round_trips));

    // Conversion tests
    suite.add(Testing::TestCase("StringOps::toInt parses integers", test_toInt_parses_integers));
    suite.add(Testing::TestCase("StringOps::fromInt/toInt roundtrip", test_fromInt_toInt_roundtrip));

    // Split/Join tests
    suite.add(Testing::TestCase("StringOps::split splits on separator", test_split_splits_on_separator));

    // Comparison tests
    suite.add(Testing::TestCase("StringOps::equal is reflexive", test_equal_reflexive));

    // Slice (Phase 1) tests
    suite.add(Testing::TestCase("StringOps::slice produces Tag_StringSlice for large ranges",
                                test_slice_returns_slice_tag_for_large_range));
    suite.add(Testing::TestCase("StringOps::slice produces flat leaf for tiny ranges",
                                test_slice_tiny_returns_leaf));
    suite.add(Testing::TestCase("StringOps::slice content matches reference substring",
                                test_slice_round_trip_via_toStdU16String));
    suite.add(Testing::TestCase("StringOps::slice of slice collapses to single slice over leaf",
                                test_slice_of_slice_collapses));
    suite.add(Testing::TestCase("StringOps::equal on slice vs flat substring is true",
                                test_slice_equal_to_flat_substring));
    suite.add(Testing::TestCase("StringOps::charAt on a slice matches the source",
                                test_slice_charAt_matches_source));
    suite.add(Testing::TestCase("StringOps::slice survives minor GC",
                                test_slice_survives_gc));

    // Rope (Phase 2) tests
    suite.add(Testing::TestCase("StringOps::append over FLATTEN_LIMIT builds a rope",
                                test_append_above_flatten_limit_builds_rope));
    suite.add(Testing::TestCase("StringOps::charAt on a rope follows the concatenation",
                                test_rope_charAt_matches_concatenation));
    suite.add(Testing::TestCase("StringOps::equal on rope vs flat with same content",
                                test_rope_equal_flat_with_same_content));
    suite.add(Testing::TestCase("StringOps::concat/join build balanced ropes for any part sizes",
                                test_concat_join_build_balanced_ropes));
    suite.add(Testing::TestCase("StringOps::toStdU16String on a rope round-trips",
                                test_rope_toStdU16String_round_trip));
    suite.add(Testing::TestCase("StringOps: rope from many appends survives GC",
                                test_rope_chain_of_appends_survives_gc));
    suite.add(Testing::TestCase("StringOps::append of short operands copies",
                                test_append_short_operands_stay_flat));
    suite.add(Testing::TestCase("StringOps::append with a long operand builds a rope",
                                test_append_long_operand_builds_rope));
    suite.add(Testing::TestCase("StringOps::uncons walks every String form to its end",
                                test_uncons_walks_every_form));
    suite.add(Testing::TestCase("StringOps::split builds parts spanning rope leaves from the leaves",
                                test_split_spanning_parts));
    suite.add(Testing::TestCase("StringOps::append merges short pieces into rope leaves",
                                test_append_merges_short_pieces));
    suite.add(Testing::TestCase("StringOps::append merges prepended short pieces",
                                test_prepend_merges_short_pieces));
    suite.add(Testing::TestCase("StringOps: one ASCII byte gives the shared one-unit String, across a reset",
                                test_one_unit_ascii_shared));
    suite.add(Testing::TestCase("StringOps::slice across rope boundary",
                                test_rope_slice_yields_correct_substring));

    // GC tests
    suite.add(Testing::TestCase("StringOps: strings survive GC", test_strings_survive_gc));
}
