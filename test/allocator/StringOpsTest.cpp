// A String on the Elm heap can take several forms: a flat run of UTF-16 units, a UTF-8 leaf of ASCII bytes, a slice
// that shares the units of another String, a view that shares the ASCII bytes of a String or a Bytes value, or a rope
// that joins two others. `StringOps.hpp` implements Elm's `String` functions over all of them. A mistake in one form
// gives a program wrong text without any error, so these tests compare the functions with the same work done on a
// `std::string`, or with fixed answers.
//
// Each iteration of a property, and each test that is not one, starts with `initAllocator` or `initAllocatorScaled`,
// which replaces the heap. The tests of float text are the exception, because they format numbers without a heap, apart
// from one call of `fromFloat`. `makeString` builds the operands from ASCII text as UTF-16 Strings, even though ASCII
// would fit a UTF-8 leaf. `getString` reads results back. Many tests keep unrooted words across allocations, which is
// sound only because a new heap has room for what they allocate, so that nothing collects. Every test opens a
// `G1SyntheticHeapScope`, so `validateListSlotKind` and `validateCanonicalKinds` check nothing in them.
//
// The limits that decide the form of a result are settings of `HeapConfig`, left at their defaults here:
// `string_flatten_limit` is 128 Ki units, `string_append_rope_min` 16 Ki, and `string_tiny_slice_limit` 128.
// `makeString` makes a large String, a header with a separate body, from about 4,090 units.
//
// Several properties ask for random text of the characters 32 to 126. Rapidcheck scales a range from its lower end, and
// the length of a container, by the generator size. At 50, the runner's default maximum size, that text has at most 50
// characters, and none above 79 (`O`), so no lower-case letter. An iteration that draws an empty text, as one of size 0
// always does, returns without checking anything.
//
// What the tests establish:
//
// - `length` is the number of units of a flat String, and `isEmpty` accepts the Empty constant.
// - `formatFloatShortest` writes 21 chosen values as JavaScript does, and `strtod` reads its text of a random finite
//   double back as the same number. `fromFloat` is checked for one value.
// - `append` of two short Strings gives their joined text. Two operands just below `string_append_rope_min` give a
//   String that is not a rope, and one that reaches it gives a rope.
// - `slice` gives the right text over a flat String, a slice and a rope. A range of 9,000 units is a slice, one of 10
//   ASCII units is a UTF-8 leaf, and the base of a slice of a slice is a flat String.
// - `left`, `toUpper` on lower-case ASCII, and `reverse` applied twice give the right text.
// - `toInt` gives `Just n` for the text that `std::to_string` writes for `n`, and reads `n` back from what `fromInt`
//   writes.
// - `split` gives the right number of parts for a short flat String, and the right parts for a rope of three leaves.
// - `equal` holds between a String and itself, and `equal` and `compare` find a slice, and a rope, the same as a flat
//   String of the same text.
// - `charAt` gives the right unit at every 137th index of a slice and of a rope.
// - `concat` and `join`, when the result is too long to be flat, build ropes of bounded height, with the right text.
// - 3,000 short appends, or prepends, to one String merge the pieces into few leaves.
// - One ASCII character gives a shared String that outlives a heap reset.
// - `uncons` reads a flat String, a slice, a UTF-8 leaf and a rope to their ends.
// - A rooted flat String, slice and rope keep their text over a minor collection.
//
// Among what is not tested: `concat` and `join` of a result short enough to be flat; `append` of two UTF-8 forms;
// `right`; negative indexes of `slice`; text that `toInt` must refuse; Strings that `equal` must tell apart, and the
// order that `compare` gives to different ones; characters outside ASCII, except in the `uncons` test and for one call
// of `fromChar`; and major collections.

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

/// Returns a new UTF-16 String with the text `s`, which must be ASCII, or the Empty constant if `s` is empty. It is a
/// large String if its size reaches the large-object threshold. A GC point unless `s` is empty.
static HPointer makeString(const std::string& s) {
    std::u16string u16(s.begin(), s.end());
    return alloc::allocString(u16);
}

/// Returns the text of the String `ptr` as UTF-8. Any embedded constant gives "", even one that is not the empty
/// String, so a comparison with "" does not show which constant a function returned.
static std::string getString(HPointer ptr) {
    if (alloc::isConstant(ptr)) {
        if (StringOps::isEmpty(ptr)) return "";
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

/// Checks that `length` of a flat String of random ASCII text is the number of characters.
static void test_length_matches_input() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("length matches input string length", []() {
        initAllocator();
        std::string s = *rc::gen::container<std::string>(rc::gen::inRange<char>(32, 127));

        // The empty String is an embedded constant, which has no object to resolve.
        if (s.empty()) return;

        HPointer str = makeString(s);
        void* obj = Allocator::instance().resolve(str);

        i64 len = StringOps::length(obj);
        RC_ASSERT(len == static_cast<i64>(s.size()));
    });
}

/// Checks that `isEmpty` is true for the Empty constant. `length` is not called.
static void test_empty_string_has_length_zero() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("empty string has length zero", []() {
        initAllocator();

        HPointer str = alloc::emptyString();
        RC_ASSERT(StringOps::isEmpty(str));
    });
}

// ============================================================================
// Float formatting
// ============================================================================

/// Returns the text that `formatFloatShortest` writes for `x`.
static std::string formatFloat(double x) {
    char buf[32];
    size_t n = StringOps::formatFloatShortest(x, buf);
    return std::string(buf, n);
}

/// Checks the text of 21 doubles against fixed answers in the notation of JavaScript's `String(x)`: for a finite number
/// other than zero, plain digits if the magnitude is from 1e-6 up to but not including 1e21, and otherwise an exponent.
/// The values include both zeros, both sides of each limit, the smallest subnormal, the largest double, the infinities
/// and NaN. Also checks that `fromFloat` puts the text of 1e9 in a String.
///
/// `std::to_chars`, left to choose the notation, writes 1e9 as `1e+09`. A caller that adds `.0` to such text makes
/// `1e+09.0`, which is not a JavaScript number.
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
        initAllocator();
        RC_ASSERT(getString(StringOps::fromFloat(1e9)) == "1000000000");
    });
}

/// Checks that `strtod` reads the text of a random finite double back as an equal number.
///
/// The double is made from the bits of a random `u64`, whose width scales with the generator size. At size 50 only the
/// low 32 bits can be set, so a default run tries only 0 and positive subnormals below 1e-313. Ordinary numbers and
/// negative ones need a larger `--max-size`.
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

/// Checks the text of `append` for two random ASCII texts. At the default sizes the result is always flat.
static void test_append_concatenates_strings() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("append concatenates two strings", []() {
        initAllocator();
        std::string a = *rc::gen::container<std::string>(rc::gen::inRange<char>(32, 127));
        std::string b = *rc::gen::container<std::string>(rc::gen::inRange<char>(32, 127));

        // The empty String has no object to resolve. `append` takes a null pointer for it, which is not tried here.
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

/// Checks that `append` of a String to itself gives its text twice. Despite the test's name, no operand is empty.
static void test_append_empty_left_returns_right() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("append with empty left returns right", []() {
        initAllocator();
        std::string s = *rc::gen::container<std::string>(rc::gen::inRange<char>(32, 127));

        if (s.empty()) return;

        HPointer str = makeString(s);
        void* strObj = Allocator::instance().resolve(str);

        HPointer result = StringOps::append(strObj, strObj);
        RC_ASSERT(getString(result) == s + s);
    });
}

// ============================================================================
// Slice Tests: Text
// ============================================================================

/// Checks the text of `slice` for a random range of a random text of at least two characters. The range may be empty.
/// It can be the whole String only with a larger `--max-size` than the default. Neither index is negative or past the
/// end. A default run has only texts short enough that a range is copied and not shared.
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
// Left Tests
// ============================================================================

/// Checks the text of `left` for a random count. The range asked for is from 0 to the length, but at the default
/// maximum size the count is at most about half the length, rounded up.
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

/// Checks `toUpper` against the C library's `toupper` for a random text of lower-case ASCII letters. At the default
/// maximum size the scaled range reaches only about the middle of the alphabet.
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

/// Checks that `reverse` applied twice gives the first text. What one call gives is not checked.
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

/// Checks that `toInt` gives `Just n` for the text that `std::to_string` writes for a random `n`. The range asked for
/// is [-1000000, 1000000), but at the default maximum size no `n` is above 0.
static void test_toInt_parses_integers() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("toInt parses valid integers", []() {
        initAllocator();
        i64 n = *rc::gen::inRange<i64>(-1000000, 1000000);

        std::string s = std::to_string(n);
        HPointer str = makeString(s);
        auto& alloc = Allocator::instance();

        HPointer result = StringOps::toInt(alloc.resolve(str));

        void* resultObj = alloc.resolve(result);
        RC_ASSERT(static_cast<bool>(resultObj));

        Custom* custom = static_cast<Custom*>(resultObj);
        RC_ASSERT(custom->header.tag == Tag_Custom);
        RC_ASSERT(custom->ctor == 0);  // Just
        RC_ASSERT(custom->values[0].i == n);
    });
}

/// Checks that `toInt` reads back the number that `fromInt` wrote, for `n` as in `test_toInt_parses_integers`. Neither
/// the text nor the constructor of the result is checked.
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
// Split Tests
// ============================================================================

/// Checks that `split` of `hello,world,test` at `,` gives three parts. Their text is not checked.
static void test_split_splits_on_separator() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("split splits string on separator", []() {
        initAllocator();

        std::string sep = ",";
        std::vector<std::string> parts = {"hello", "world", "test"};
        std::string full = parts[0] + sep + parts[1] + sep + parts[2];

        HPointer sepH = makeString(sep);
        HPointer strH = makeString(full);
        auto& alloc = Allocator::instance();

        HPointer result = StringOps::split(alloc.resolve(sepH), alloc.resolve(strH));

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

/// Checks that `equal` is true when both arguments are the same object. Two separate Strings are not compared.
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
// Slice Tests: Form
// ============================================================================

/// Checks that a range of 9,000 units of a flat String of 20,000 or more has the tag of a slice and the right length.
static void test_slice_returns_slice_tag_for_large_range() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("slice over large range produces Tag_StringSlice", []() {
        auto& alloc = initAllocator();
        size_t baseLen = *rc::gen::inRange<size_t>(20000, 30000);
        std::string s(baseLen, 'a');
        HPointer base = makeString(s);

        // A range is shared, not copied, if it is longer than `string_tiny_slice_limit`, 128 units by default.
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

/// Checks that a range of 10 units of a UTF-16 String of ASCII text is copied into a UTF-8 leaf of that length, and so
/// is neither a slice nor a UTF-16 String.
static void test_slice_tiny_returns_leaf() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("slice over tiny range produces a flat leaf", []() {
        auto& alloc = initAllocator();
        std::string s(200, 'b');
        HPointer base = makeString(s);
        void* baseObj = alloc.resolve(base);
        HPointer sliceHp = StringOps::slice(baseObj, 10, 20);
        void* sliceObj = alloc.resolve(sliceHp);
        RC_ASSERT(static_cast<bool>(sliceObj));
        RC_ASSERT(alloc::getTag(sliceObj) == Tag_StringUtf8Leaf);
        RC_ASSERT(StringOps::length(sliceObj) == 10);
    });
}

/// Checks the text of `slice` for a random range of a flat String whose length is asked for from 50 to 1,499. The text
/// repeats the alphabet, so a wrong offset shows unless it is wrong by a multiple of 26. Ranges up to 128 units are
/// copied and longer ones shared, and which of the two a run tries depends on the numbers drawn.
static void test_slice_round_trip_via_toStdU16String() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("slice content matches reference substring", []() {
        auto& alloc = initAllocator();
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

/// Checks that a slice of a slice has the right text, and is itself a slice whose base is a flat String and not another
/// slice. That the base is the original String is not checked.
static void test_slice_of_slice_collapses() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("slice of slice still produces the right substring", []() {
        auto& alloc = initAllocator();
        std::string s(20000, 'X');
        for (size_t i = 0; i < s.size(); ++i) {
            s[i] = static_cast<char>('A' + (i % 26));
        }
        HPointer base = makeString(s);
        void* baseObj = alloc.resolve(base);
        HPointer slice1Hp = StringOps::slice(baseObj, 1000, 11000);
        // `slice1` is s[1000, 11000), so this is s[1000 + 500, 1000 + 9000) = s[1500, 10000), of 8,500 units.
        void* slice1Obj = alloc.resolve(slice1Hp);
        HPointer slice2Hp = StringOps::slice(slice1Obj, 500, 9000);

        std::string expected = s.substr(1500, 8500);
        RC_ASSERT(getString(slice2Hp) == expected);

        void* slice2Obj = alloc.resolve(slice2Hp);
        RC_ASSERT(alloc::getTag(slice2Obj) == Tag_StringSlice);
        ElmStringSlice* slc = static_cast<ElmStringSlice*>(slice2Obj);
        void* deepBase = alloc.resolve(slc->base);
        // A String of 20,000 units is a large String at the default threshold. The base must then be its header object
        // and not the body, because a body lives only as long as its header. The other branch is for a configuration
        // whose threshold leaves the String a leaf.
        u32 deepTag = alloc::getTag(deepBase);
        if (deepTag == Tag_LargeStringHeader) {
            LargeStringHeader* lh = static_cast<LargeStringHeader*>(deepBase);
            // The body has no object header of its own, so it can only be checked by the block it lies in.
            void* body = largeBodyAddr(lh);
            RC_ASSERT(AllocatorTestAccess::getOldGen(Allocator::instance())->isRawBody(body));
        } else {
            RC_ASSERT(deepTag == Tag_String);
        }
    });
}

/// Checks that `equal` is true and `compare` is 0 for a slice of 10,000 units and a flat String of the same text.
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
        std::string expected = s.substr(1000, 10000);
        HPointer flatHp = makeString(expected);

        void* sliceObj = alloc.resolve(sliceHp);
        void* flatObj = alloc.resolve(flatHp);
        RC_ASSERT(StringOps::equal(sliceObj, flatObj));
        RC_ASSERT(StringOps::compare(sliceObj, flatObj) == 0);
    });
}

/// Checks `charAt` at every 137th index of a slice of 9,000 units that starts at unit 5,000 of its base.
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

/// Checks that a rooted slice has the same text after one minor collection. Its base is not rooted, so the slice alone
/// must keep it alive.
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

        alloc.getRootSet().addRoot(&sliceHp);
        alloc.minorGC();
        RC_ASSERT(getString(sliceHp) == expected);
        alloc.getRootSet().removeRoot(&sliceHp);
    });
}

// ============================================================================
// Rope, Shared String and Uncons Tests
// ============================================================================

/// Returns `len` characters that repeat the alphabet from `A` to `Z`, so that a character shows its position modulo 26.
static std::string makeAsciiPattern(size_t len) {
    std::string s(len, ' ');
    for (size_t i = 0; i < len; ++i) {
        s[i] = static_cast<char>('A' + (i % 26));
    }
    return s;
}

/// Checks that `append` gives a rope of the right length when the total is above `string_flatten_limit`. Each operand
/// is also above `string_append_rope_min`, which makes a rope by itself, so the test does not show that the flatten
/// limit has any effect.
static void test_append_above_flatten_limit_builds_rope() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("append over FLATTEN_LIMIT produces a rope", []() {
        auto& alloc = initAllocator();
        // Taken from the configuration, so that the total stays above the limit if the default changes.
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

/// Checks `charAt` at every 137th index of the result of appending 15,000 units to 20,000, which is a rope of two
/// leaves.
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

        for (size_t i = 0; i < concatenated.size(); i += 137) {
            u16 expected = static_cast<u16>(concatenated[i]);
            u16 actual = StringOps::charAt(ropeObj, static_cast<i64>(i));
            RC_ASSERT(actual == expected);
        }
    });
}

/// Checks that `equal` is true and `compare` is 0 for a rope of 20,000 and 15,000 units and a flat String of the same
/// text.
static void test_rope_equal_flat_with_same_content() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("rope and flat string with same content compare equal", []() {
        auto& alloc = initAllocator();
        std::string left = makeAsciiPattern(20000);
        std::string right = makeAsciiPattern(15000);
        std::string concatenated = left + right;

        HPointer a = makeString(left);
        HPointer b = makeString(right);
        HPointer rope = StringOps::append(alloc.resolve(a), alloc.resolve(b));

        HPointer flat = makeString(concatenated);

        RC_ASSERT(StringOps::equal(alloc.resolve(rope), alloc.resolve(flat)));
        RC_ASSERT(StringOps::compare(alloc.resolve(rope), alloc.resolve(flat)) == 0);
    });
}

/// Checks the text of `append` for two operands whose lengths are asked for from 15,000 to 24,999. If one of them has
/// at least 16,384, the result is a rope, which `getString` reads through `toStdU16String`. Otherwise it is flat, and
/// nothing here tells the two apart.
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

/// Checks that a rooted String built by 12 appends of 4,000 units to a first 4,000 has the right text after one minor
/// collection.
static void test_rope_chain_of_appends_survives_gc() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("a tall rope from many appends survives minor GC", []() {
        auto& alloc = initAllocator();
        // The appends copy until the String has 20,000 units, which is past `string_append_rope_min`. Each of the last
        // 8 puts another rope on top. A piece of 4,000 units is too long to be merged into the leaf before it.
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
        alloc.minorGC();
        RC_ASSERT(getString(running) == expected);
        alloc.getRootSet().removeRoot(&running);
    });
}

/// Returns the height stored in `obj` if it is a rope, and 0 for any other String. `obj` must not be null.
static u32 ropeHeightOf(void* obj) {
    if (alloc::getTag(obj) != Tag_StringRope) return 0;
    return static_cast<u32>(static_cast<ElmStringRope*>(obj)->header.unboxed);
}

/// Checks the ropes that `concat` and `join` build when the total is above `string_flatten_limit`: the text, one leaf
/// for each part, and a height of at most ceil(log2 parts) + 1. For `join` the separators count as parts.
///
/// It tries 64 and 1,000 Strings, of equal, growing and shrinking lengths for `concat`, and of equal lengths for
/// `join`. It guards against a tree that turns into a chain, as high as there are parts, for some pattern of lengths.
static void test_concat_join_build_balanced_ropes() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator();
    const size_t limit = alloc.getConfig().string_flatten_limit;
    const char* shapeNames[] = {"equal", "increasing", "decreasing", "join (separator and items)"};
    for (size_t n : {size_t{64}, size_t{1000}}) {
        for (int shape = 0; shape < 4; ++shape) {
            // The lengths add up to about twice the flatten limit, so the result is a rope.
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

/// Returns the leaf count stored in `obj` if it is a rope, and 1 for any other String. `obj` must not be null.
static u32 leafCountOf(void* obj) {
    if (alloc::getTag(obj) != Tag_StringRope) return 1;
    return static_cast<ElmStringRope*>(obj)->leafCount;
}

/// Checks that `append` of two operands one unit shorter than `string_append_rope_min` gives the right text, and not as
/// a rope.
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

/// Checks that `append` gives a rope with the right text when its first operand has exactly `string_append_rope_min`
/// units and the second has 1,025. The total is well below `string_flatten_limit`, so it is the length of the operand
/// that decides. A long second operand is not tried.
static void test_append_long_operand_builds_rope() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("append with one operand at string_append_rope_min builds a rope", []() {
        auto& alloc = initAllocator();
        const size_t n = alloc.getConfig().string_append_rope_min;
        if (2 * n > alloc.getConfig().string_flatten_limit) RC_FAIL("precondition: limits overlap");
        HPointer a = makeString(makeAsciiPattern(n));
        // One unit too long to be merged into a leaf. Merging also needs an operand that is a rope, and neither is one.
        HPointer b = makeString(makeAsciiPattern(StringOps::kRopeLeafMergeMax + 1));
        HPointer r = StringOps::append(alloc.resolve(a), alloc.resolve(b));
        RC_ASSERT(alloc::getTag(alloc.resolve(r)) == Tag_StringRope);
        RC_ASSERT(getString(r) ==
                  makeAsciiPattern(n) + makeAsciiPattern(StringOps::kRopeLeafMergeMax + 1));
    });
}

/// Replaces the heap, grows an empty String by 3,000 pieces of 24 to 43 units, and checks that the result is a rope
/// with the right text and few leaves. Each piece goes at the front if `prepend` is true, and otherwise at the end. A
/// minor collection runs after every 500 pieces, the last included.
///
/// It fails by `RC_ASSERT`, so it must be called inside a property.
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
    // About the first `string_append_rope_min` units are one leaf. The bound lets the leaves of the rest be only half
    // full on average. With a leaf for each piece there would be over 2,000, far above it.
    const size_t tail = expected.size() - alloc.getConfig().string_append_rope_min;
    RC_ASSERT(leafCountOf(obj) <= 2 * tail / StringOps::kRopeLeafMergeMax + 2);
    alloc.getRootSet().removeRoot(&running);
}

/// Checks a String grown at its end, as `growByShortPieces` describes.
static void test_append_merges_short_pieces() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("appending short pieces to a rope merges them into leaves", []() {
        growByShortPieces(false);
    });
}

/// Checks a String grown at its front, as `growByShortPieces` describes.
static void test_prepend_merges_short_pieces() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("prepending short pieces to a rope merges them into leaves", []() {
        growByShortPieces(true);
    });
}

/// Checks that a String of one ASCII character is shared: `fromChar('a')` is a UTF-8 leaf in `PermanentSpace`, whose
/// hash slot is filled with the right state, and the same word comes from a one-unit slice of a UTF-8 leaf and from
/// `fromChar` after a heap reset. Also checks that `fromChar(0xE9)` is not in `PermanentSpace`.
///
/// It checks nothing if UTF-8 Strings are disabled, which the default configuration does not do. It fails if the
/// environment variable `ECO_CAF_PERMANENT` starts with `0`, because then there are no shared Strings.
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
    std::string text(200, 'q');
    text[57] = 'a';
    HPointer leaf = StringOps::makeUtf8LeafFromBytes(reinterpret_cast<const u8*>(text.data()), 200);
    HPointer one = StringOps::slice(Allocator::resolveFast(leaf), 57, 58);
    TEST_ASSERT(hpBits(one) == hpBits(a1));
    HPointer e = StringOps::fromChar(0xE9);
    TEST_ASSERT(!Elm::PermanentSpace::instance().contains(Allocator::resolveFast(e)));
    initAllocator();
    TEST_ASSERT(hpBits(StringOps::fromChar('a')) == hpBits(a1));
    TEST_ASSERT(getString(StringOps::fromChar('z')) == "z");
}

/// Checks the parts that `split` makes of a rope of three leaves of 2,000 units with three separators: their number and
/// text, and the form of the two that span leaves. The one of 19 units, short enough to copy, must not be a rope, and
/// the one of 3,889 units must be one.
///
/// No part spans all three leaves. The rope has not been searched before, so `split` works on its leaves and not on a
/// flat copy.
static void test_split_spanning_parts() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("split of a rope: parts spanning leaves have the right units, long ones as ropes", []() {
        auto& alloc = initAllocator();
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
        // Part 1 is [1991, 2010), in leaves 0 and 1, and part 2 is [2011, 5900), in leaves 1 and 2.
        RC_ASSERT(alloc::getTag(alloc.resolve(got[1])) != Tag_StringRope);
        RC_ASSERT(alloc::getTag(alloc.resolve(got[2])) == Tag_StringRope);
    });
}

/// Returns the code points of `str`, read by calling `uncons` on it and then on each rest until the rest is empty.
///
/// At each step it checks, with `RC_ASSERT`, that the result is a `Just` with one boxed slot, that its tuple holds a
/// raw Char and a boxed rest, and that the rest is shorter by the 1 or 2 units of the Char. So it must be called inside
/// a property. A GC point unless `str` is empty. It roots what it needs itself, but a word that the caller keeps must
/// be rooted by the caller.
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

/// Checks that `unconsAll` gives the right code points for a flat UTF-16 String, a slice of it, a UTF-8 leaf, a rope
/// and a String of one unit, and that `uncons` of null gives an embedded constant. The first two hold surrogate pairs.
/// The walk of the slice starts just after one.
///
/// The later steps of a walk are on the rests, so they also cover slices of large Strings, UTF-8 views and shrinking
/// ropes.
static void test_uncons_walks_every_form() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("uncons walks a String of each form to its end, one code point at a time", []() {
        // The smallest nursery that `scaledHeapConfig` gives, 2 blocks of 512 KiB. The walk over `wide` allocates more
        // than 1 MiB, so it collects, and `uncons` also takes the path that allocates after a collection.
        auto& alloc = initAllocatorScaled(0);
        // 20,000 code points, of which every 97th, from the first, is a surrogate pair, and then an é.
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
        // A walk may collect, so every String used after one is rooted.
        Elm::StackRootGuard flatRoot(&flat);
        RC_ASSERT(unconsAll(flat) == want);

        // From unit 2, which is after the surrogate pair that `wide` starts with.
        HPointer sl = StringOps::slice(alloc.resolve(flat), 2, static_cast<i64>(wide.size()));
        Elm::StackRootGuard slRoot(&sl);
        RC_ASSERT(alloc::getTag(alloc.resolve(sl)) == Tag_StringSlice);
        RC_ASSERT(unconsAll(sl) == std::vector<u32>(want.begin() + 1, want.end()));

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

        RC_ASSERT(unconsAll(makeString("q")) == std::vector<u32>{'q'});
        RC_ASSERT(alloc::isConstant(StringOps::uncons(nullptr)));
    });
}

/// Checks the text of a slice of 4,000 units, half from each of the two leaves of a rope.
static void test_rope_slice_yields_correct_substring() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("slicing across a rope boundary returns the right substring", []() {
        auto& alloc = initAllocator();
        std::string left = makeAsciiPattern(20000);
        std::string right = makeAsciiPattern(15000);
        std::string concatenated = left + right;

        HPointer a = makeString(left);
        HPointer b = makeString(right);
        HPointer rope = StringOps::append(alloc.resolve(a), alloc.resolve(b));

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

/// Checks that a rooted flat String of random ASCII text has the same text after one minor collection.
static void test_strings_survive_gc() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("strings survive GC", []() {
        auto& alloc = initAllocator();
        std::string s = *rc::gen::container<std::string>(rc::gen::inRange<char>(32, 127));
        if (s.empty()) return;

        HPointer str = makeString(s);

        alloc.getRootSet().addRoot(&str);

        alloc.minorGC();

        RC_ASSERT(getString(str) == s);

        alloc.getRootSet().removeRoot(&str);
    });
}

// ============================================================================
// Test Registration
// ============================================================================

/// Adds the tests of this file to `suite`. Each is a `TestCase`, also the two that are not rapidcheck properties and so
/// run once.
void registerStringOpsTests(Testing::TestSuite& suite) {
    // Length tests
    suite.add(Testing::TestCase("StringOps::length matches input length", test_length_matches_input));
    suite.add(Testing::TestCase("StringOps::isEmpty for empty string", test_empty_string_has_length_zero));

    // Append tests
    suite.add(Testing::TestCase("StringOps::append concatenates strings", test_append_concatenates_strings));
    suite.add(Testing::TestCase("StringOps::append with empty left", test_append_empty_left_returns_right));

    // Slice tests
    suite.add(Testing::TestCase("StringOps::slice extracts substring", test_slice_extracts_substring));

    // Left tests
    suite.add(Testing::TestCase("StringOps::left takes first n", test_left_takes_first_n));

    // Transformation and float formatting tests
    suite.add(Testing::TestCase("StringOps::toUpper converts lowercase", test_toUpper_converts_lowercase));
    suite.add(Testing::TestCase("StringOps::reverse twice is identity", test_reverse_twice_is_identity));
    suite.add(Testing::TestCase("StringOps::formatFloatShortest matches JavaScript",
                                test_formatFloat_matches_javascript));
    suite.add(Testing::TestCase("StringOps::formatFloatShortest round-trips",
                                test_formatFloat_round_trips));

    // Conversion tests
    suite.add(Testing::TestCase("StringOps::toInt parses integers", test_toInt_parses_integers));
    suite.add(Testing::TestCase("StringOps::fromInt/toInt roundtrip", test_fromInt_toInt_roundtrip));

    // Split tests
    suite.add(Testing::TestCase("StringOps::split splits on separator", test_split_splits_on_separator));

    // Comparison tests
    suite.add(Testing::TestCase("StringOps::equal is reflexive", test_equal_reflexive));

    // Slice form tests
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

    // Rope, shared String and uncons tests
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
