// An all-ASCII String may be stored with one byte per character instead of two. If an operation gave a different text
// for such a String than for the same text in UTF-16, an Elm program's result would depend on how its Strings happened
// to be made. These tests run many of the `StringOps` operations on the one-byte forms, compare the results of most of
// them with the expected ones, and check which form some of the operations and constructors give.
//
// `StringOps.hpp` defines the forms. These matter here: the UTF-16 leaf (`Tag_String`), the large String, whose UTF-16
// units are in a separate body, the slice, which shares a run of the units of one of those two, the *UTF-8 leaf*
// (`Tag_StringUtf8Leaf`), which holds its own ASCII bytes, and the *UTF-8 view* (`Tag_StringUtf8View`), which refers to
// ASCII bytes in another object. The last two are the UTF-8 forms. Text that is not all ASCII is never in one. A UTF-8
// leaf that would reach the heap's large-object threshold (8 KiB by default, 16 KiB with `pressureHeapConfig`) is not
// made: `makeUtf8LeafFromBytes` gives UTF-16 instead, and `allocStringFromUTF8` gives a view of a new Bytes value.
//
// The fixture is a set of builders that make a given ASCII text as a UTF-16 String, a UTF-8 leaf or a UTF-8 view of a
// new Bytes value, and `content`, which reads any String back as a `std::string`. Expected values are computed from
// `std::string` or `std::u16string`, or written out. The property tests use printable ASCII and reset the heap for each
// case.
//
// What the tests establish:
//
// - Single operations: length, `charAt`, conversion to `std::string` and `std::u16string`, case mapping, `reverse`,
//   `slice`, `left`, `right`, `dropLeft` and `dropRight` give the expected text on a UTF-16 leaf, a UTF-8 leaf and a
//   view, and on a view of large Bytes.
// - Two operands: `append`, `equal`, the sign of `compare`, and matches found by `startsWith`, `endsWith` and
//   `contains` are right for all nine pairs of those three forms.
// - ASCII against text that is not: a view of "cafe" is unequal to "caf\u00E9" and orders before it.
// - An emoji becomes two UTF-16 units and not a UTF-8 form.
// - Which form `makeUtf8LeafFromBytes`, `makeUtf8View` and `allocStringFromUTF8` give, the last also with UTF-8 Strings
//   turned off.
// - Views have the same text after more garbage has been allocated than the nursery first has room for in new objects.
// - Eleven operations on UTF-8 leaves, from `toUpper` to `split`, give a UTF-8 form. For `split` only the first part is
//   checked.
// - `fromChar` and `fromList` give a UTF-8 form for the ASCII Chars tried, and UTF-16 with U+00E9. `cons` of 'a' gives
//   a UTF-8 form on a UTF-8 leaf and UTF-16 on a UTF-16 leaf, and `cons` of U+00E9 on a UTF-8 leaf gives UTF-16.
//   U+1F600 is one Char to the folds and to `filter`, which is tested only dropping it.
// - `makeUtf8LeafFromBytes` gives the right text when a collection during the call moves its source bytes.
// - `equal` and `compare` agree with `std::u16string` on every pair of 16 texts, each in up to five constructions.
// - `eco_string_builder_alloc` with a width of 1 gives a UTF-8 form whose bytes are all 0.
//
// Among what is not tested: ropes, `trim`, `indexes`, `toList`, `map`, `any`, `all`, `toInt` and `toFloat`, the folds
// on a UTF-8 form, the character and rest that `uncons` returns, searches that should find nothing, a blank String
// large enough to be a view, and whether a collection ran in the test of views under garbage.

#include "Utf8StringTest.hpp"
#include "../../runtime/src/allocator/StringOps.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../elm-kernel/src/core/String.hpp"
#include "TestHelpers.hpp"
#include <rapidcheck.h>
#include <cstring>
#include <string>
#include <algorithm>
#include <vector>

using namespace Elm;
using namespace Elm::TestHelpers;

extern "C" Elm::HPtr eco_string_builder_alloc(int64_t n, int32_t width);

// ---------------------------------------------------------------------------
// Builders
// ---------------------------------------------------------------------------

/// Returns the address of the object `hp` refers to, or null for an embedded constant such as the empty String. The
/// address is stale after a collection.
static void* rz(HPointer hp) {
    if (alloc::isConstant(hp)) return nullptr;
    return Allocator::instance().resolve(hp);
}

/// Returns the text of the String `hp`, encoded as UTF-8.
static std::string content(HPointer hp) { return StringOps::toStdString(rz(hp)); }

/// Returns `s`, which must be ASCII, as a UTF-16 String: a leaf, or a large String from the large-object threshold up.
/// An empty `s` gives the empty String.
static HPointer makeU16(const std::string& s) {
    std::u16string u16(s.begin(), s.end());
    return alloc::allocString(u16);
}

/// Returns `s`, which must be ASCII, as `makeUtf8LeafFromBytes` makes it: a UTF-8 leaf, or a UTF-16 String if the leaf
/// would reach the large-object threshold. An empty `s` gives the empty String.
static HPointer makeU8Leaf(const std::string& s) {
    return StringOps::makeUtf8LeafFromBytes(
        reinterpret_cast<const u8*>(s.data()), static_cast<u32>(s.size()));
}

/// Returns `s`, which must be ASCII, as a UTF-8 view of a new Bytes value holding its bytes. The Bytes value is large
/// if it reaches the large-object threshold. An empty `s` gives the empty String.
static HPointer makeU8View(const std::string& s) {
    if (s.empty()) return alloc::emptyString();
    HPointer bb = alloc::allocByteBuffer(
        reinterpret_cast<const u8*>(s.data()), s.size());
    // `makeUtf8View` roots `bb` itself.
    return StringOps::makeUtf8View(bb, 0, static_cast<u32>(s.size()));
}

/// Returns the String that `allocStringFromUTF8` makes of the UTF-8 text `utf8`. While UTF-8 Strings are enabled,
/// all-ASCII text does not give UTF-16, so callers must pass other text if they need it.
static HPointer makeU16FromUtf8(const std::string& utf8) {
    return alloc::allocStringFromUTF8(utf8);
}

// ---------------------------------------------------------------------------
// Per-form single-operand checks against a reference ASCII string
// ---------------------------------------------------------------------------

/// Returns `s` with the letters a to z in upper case and every other byte unchanged.
static std::string asciiUpper(const std::string& s) {
    std::string r = s;
    for (char& c : r) if (c >= 'a' && c <= 'z') c -= 32;
    return r;
}
/// Returns `s` with the letters A to Z in lower case and every other byte unchanged.
static std::string asciiLower(const std::string& s) {
    std::string r = s;
    for (char& c : r) if (c >= 'A' && c <= 'Z') c += 32;
    return r;
}

/// Checks the operations that take one String on `s`, whose text must be `ref`, which must be ASCII. For use inside a
/// property.
///
/// The length, each `charAt`, the two conversions to C++ strings, `toUpper`, `toLower`, `reverse`, `slice` at up to
/// three starts and ends, and `left`, `right`, `dropLeft` and `dropRight` by half the length are compared with values
/// computed from `ref`. For `uncons` it checks only that the result is not `Nothing`.
///
/// `s` is not rooted, so no collection may run during the call.
static void checkSingle(HPointer s, const std::string& ref) {
    void* o = rz(s);
    const i64 n = static_cast<i64>(ref.size());

    RC_ASSERT(StringOps::length(o) == n);
    RC_ASSERT(content(s) == ref);
    for (i64 i = 0; i < n; ++i) {
        RC_ASSERT(StringOps::charAt(o, i) == static_cast<u16>(
                      static_cast<unsigned char>(ref[static_cast<size_t>(i)])));
    }
    {
        auto u16 = StringOps::toStdU16String(o);
        RC_ASSERT(u16.size() == ref.size());
        for (size_t i = 0; i < ref.size(); ++i)
            RC_ASSERT(u16[i] == static_cast<char16_t>(
                          static_cast<unsigned char>(ref[i])));
    }
    RC_ASSERT(content(StringOps::toUpper(o)) == asciiUpper(ref));
    RC_ASSERT(content(StringOps::toLower(o)) == asciiLower(ref));
    {
        std::string rev(ref.rbegin(), ref.rend());
        RC_ASSERT(content(StringOps::reverse(o)) == rev);
    }
    // The expected slice, with the indexes clamped to the text.
    auto sub = [&](i64 a, i64 b) {
        a = std::max<i64>(0, std::min<i64>(a, n));
        b = std::max<i64>(a, std::min<i64>(b, n));
        return ref.substr(static_cast<size_t>(a), static_cast<size_t>(b - a));
    };
    for (i64 a = 0; a <= n; a += (n / 3 + 1)) {
        for (i64 b = a; b <= n; b += (n / 3 + 1)) {
            RC_ASSERT(content(StringOps::slice(o, a, b)) == sub(a, b));
        }
    }
    if (n > 0) {
        RC_ASSERT(content(StringOps::left(o, n / 2)) == sub(0, n / 2));
        RC_ASSERT(content(StringOps::right(o, n / 2)) == sub(n - n / 2, n));
        RC_ASSERT(content(StringOps::dropLeft(o, n / 2)) == sub(n / 2, n));
        RC_ASSERT(content(StringOps::dropRight(o, n / 2)) == sub(0, n - n / 2));
    }
    // `Nothing` and the empty String are the same embedded constant, so this is a test for `Nothing`.
    if (n > 0) {
        HPointer u = StringOps::uncons(o);
        RC_ASSERT(!alloc::isEmptyString(u));
    }
}

// ---------------------------------------------------------------------------
// Properties: operations on one String
// ---------------------------------------------------------------------------

/// Generates a string, possibly empty, of printable ASCII characters (32 to 126). For use inside a property.
static std::string genAscii() {
    return *rc::gen::container<std::string>(rc::gen::inRange<char>(32, 127));
}

/// Runs `checkSingle` on a generated text as a UTF-16 leaf, a UTF-8 leaf and a view. A case whose text is empty checks
/// nothing.
static void test_forms_agree_single() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("all UTF-8 forms agree with UTF-16 (single-operand ops)", []() {
        initAllocator();
        std::string s = genAscii();
        if (s.empty()) return;

        checkSingle(makeU16(s), s);
        checkSingle(makeU8Leaf(s), s);
        checkSingle(makeU8View(s), s);
    });
}

/// Runs `checkSingle` on a view of 9,000 to 9,199 bytes, which cycle through the characters 33 to 126. That is over the
/// default large-object threshold, so the view is of large Bytes. No UTF-16 String of the text is made.
static void test_large_view_agrees() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("large UTF-8 view agrees with UTF-16", [](){
        initAllocator();
        size_t len = 9000 + *rc::gen::inRange<size_t>(0, 200);
        std::string s;
        s.reserve(len);
        for (size_t i = 0; i < len; ++i) s.push_back(static_cast<char>(33 + (i % 94)));
        checkSingle(makeU8View(s), s);
    });
}

// ---------------------------------------------------------------------------
// Operations on two Strings
// ---------------------------------------------------------------------------

/// Returns -1, 0 or 1 as `x` is negative, zero or positive.
static int sign(int x) { return (x > 0) - (x < 0); }

/// Checks operations on two generated texts `a` and `b`, for each of the nine pairs of the forms UTF-16 leaf, UTF-8
/// leaf and view.
///
/// The text of `append`, the result of `equal` and the sign of `compare` must be those of `std::string`, and `a` in one
/// form must equal `a` in the other. If `a` has two characters or more, its first half must be found by `startsWith`
/// and `contains`, and its second half by `endsWith`. A search that should fail is not tried. A case in which either
/// text is empty checks nothing.
static void test_binary_ops_cross_form() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("append/equal/compare/search agree across forms", []() {
        initAllocator();
        std::string a = genAscii();
        std::string b = genAscii();
        if (a.empty() || b.empty()) return;

        // `kind` is 0 for a UTF-16 leaf, 1 for a UTF-8 leaf and 2 for a view.
        auto build = [](int kind, const std::string& s) -> HPointer {
            switch (kind) {
                case 0: return makeU16(s);
                case 1: return makeU8Leaf(s);
                default: return makeU8View(s);
            }
        };

        for (int ka = 0; ka < 3; ++ka) {
            for (int kb = 0; kb < 3; ++kb) {
                HPointer ha = build(ka, a);
                HPointer hb = build(kb, b);
                void* oa = rz(ha);
                void* ob = rz(hb);

                RC_ASSERT(content(StringOps::append(oa, ob)) == a + b);
                RC_ASSERT(StringOps::equal(oa, ob) == (a == b));
                {
                    HPointer ha2 = build(kb, a);
                    RC_ASSERT(StringOps::equal(rz(ha), rz(ha2)));
                }
                RC_ASSERT(sign(StringOps::compare(oa, ob)) ==
                          sign(a.compare(b)));
                if (a.size() >= 2) {
                    std::string pre = a.substr(0, a.size() / 2);
                    std::string suf = a.substr(a.size() / 2);
                    HPointer hpre = build(kb, pre);
                    HPointer hsuf = build(kb, suf);
                    RC_ASSERT(StringOps::startsWith(rz(hpre), oa));
                    RC_ASSERT(StringOps::endsWith(rz(hsuf), oa));
                    RC_ASSERT(StringOps::contains(rz(hpre), oa));
                }
            }
        }
    });
}

/// Checks a UTF-8 view of "cafe" against "caf\u00E9". They must be unequal, and "cafe" must order first in both
/// argument orders, because its last unit, 0x65, is below 0xE9. The second String must be a UTF-16 leaf of 4 units.
static void test_mixed_nonascii_operand() { G1SyntheticHeapScope g1Synthetic;
    initAllocator();
    std::string asciiStr = "cafe";
    std::string nonAscii = "caf\xC3\xA9";  // UTF-8 for "café"

    HPointer utf8 = makeU8View(asciiStr);
    HPointer u16 = makeU16FromUtf8(nonAscii);
    void* a = rz(utf8);
    void* b = rz(u16);

    TEST_ASSERT(!StringOps::equal(a, b));
    TEST_ASSERT(StringOps::compare(a, b) < 0);
    TEST_ASSERT(StringOps::compare(b, a) > 0);
    TEST_ASSERT(!StringOps::isUtf8(b));
    TEST_ASSERT(alloc::getTag(b) == Tag_String);
    TEST_ASSERT(StringOps::length(b) == 4);
}

/// Checks that `allocStringFromUTF8` makes the four UTF-8 bytes of U+1F600 a String of 2 units that is not a UTF-8 form
/// and that reads back as the same bytes.
static void test_astral_stays_utf16() { G1SyntheticHeapScope g1Synthetic;
    initAllocator();
    std::string emoji = "\xF0\x9F\x98\x80";  // U+1F600, 4 UTF-8 bytes
    HPointer h = makeU16FromUtf8(emoji);
    void* o = rz(h);
    TEST_ASSERT(StringOps::length(o) == 2);
    TEST_ASSERT(!StringOps::isUtf8(o));
    TEST_ASSERT(content(h) == emoji);
}

// ---------------------------------------------------------------------------
// The form that each constructor gives
// ---------------------------------------------------------------------------

/// Checks the form that `makeUtf8LeafFromBytes` and `makeUtf8View` give: a UTF-8 leaf and a view for short text, and
/// the Empty constant for length 0. A text of 9,000 bytes, over the default large-object threshold, must come out of
/// `makeUtf8LeafFromBytes` in a form that is not UTF-8, with its text unchanged.
static void test_representation_tags() { G1SyntheticHeapScope g1Synthetic;
    initAllocator();
    HPointer leaf = makeU8Leaf("hello world");
    TEST_ASSERT(alloc::getTag(rz(leaf)) == Tag_StringUtf8Leaf);
    TEST_ASSERT(StringOps::isUtf8(rz(leaf)));

    HPointer view = makeU8View("some longer ascii content here");
    TEST_ASSERT(alloc::getTag(rz(view)) == Tag_StringUtf8View);

    TEST_ASSERT(alloc::isEmptyString(StringOps::makeUtf8LeafFromBytes(nullptr, 0)));
    HPointer bb = alloc::allocByteBuffer(nullptr, 0);
    TEST_ASSERT(alloc::isEmptyString(StringOps::makeUtf8View(bb, 0, 0)));

    std::string big(9000, 'x');
    HPointer bigLeaf = makeU8Leaf(big);
    TEST_ASSERT(!StringOps::isUtf8(rz(bigLeaf)));
    TEST_ASSERT(content(bigLeaf) == big);
}

// ---------------------------------------------------------------------------
// Collection, and the forms that operations give
// ---------------------------------------------------------------------------

/// Checks that two rooted views, of 43 and of 9,000 bytes, still have their text after 5,000 unrooted Strings have been
/// allocated, with a call to `collectAtSafepoint` at every 64th. The Strings take more than the 128 KiB that the
/// nursery of this heap first has for new objects.
///
/// `collectAtSafepoint` collects only when the heap is full enough, and the test does not check that a minor or a major
/// collection ran. Both Bytes values are ordinary nursery objects, since the threshold of this heap is 16 KiB.
static void test_utf8_survives_gc() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator(pressureHeapConfig());

    std::string small = "the quick brown fox jumps over the lazy dog";
    std::string large(9000, 'q');

    HPointer v0 = makeU8View(small);
    HPointer v1 = makeU8View(large);
    alloc.getRootSet().addRoot(&v0);
    alloc.getRootSet().addRoot(&v1);

    for (int i = 0; i < 5000; ++i) {
        HPointer junk = makeU16("garbage allocation to churn the heap here");
        (void)junk;
        if (i % 64 == 0) alloc.collectAtSafepoint();
    }
    alloc.collectAtSafepoint();

    TEST_ASSERT(content(v0) == small);
    TEST_ASSERT(content(v1) == large);

    alloc.getRootSet().removeRoot(&v0);
    alloc.getRootSet().removeRoot(&v1);
}

/// Checks the form that `alloc::allocStringFromUTF8` gives.
///
/// With the default configuration, short ASCII becomes a UTF-8 leaf and 9,000 bytes of ASCII a view, each with its
/// text, and "caf\u00E9" a UTF-16 leaf of 4 units. The two bytes 0x80 0xC2, which are not valid UTF-8, become a UTF-16
/// leaf, whose text is not checked. Empty input gives an embedded constant. With `utf8_strings_enabled` off, short
/// ASCII becomes a UTF-16 leaf.
static void test_ingestion_gate() { G1SyntheticHeapScope g1Synthetic;
    {
        auto& alloc = initAllocator();
        HPointer small = alloc::allocStringFromUTF8("hello world");
        TEST_ASSERT(alloc::getTag(rz(small)) == Tag_StringUtf8Leaf);
        TEST_ASSERT(content(small) == "hello world");

        std::string big(9000, 'a');
        HPointer large = alloc::allocStringFromUTF8(big);
        TEST_ASSERT(alloc::getTag(rz(large)) == Tag_StringUtf8View);
        TEST_ASSERT(content(large) == big);
        TEST_ASSERT(StringOps::length(rz(large)) == 9000);

        HPointer nonAscii = alloc::allocStringFromUTF8("caf\xC3\xA9");
        TEST_ASSERT(alloc::getTag(rz(nonAscii)) == Tag_String);
        TEST_ASSERT(StringOps::length(rz(nonAscii)) == 4);

        HPointer invalid = alloc::allocStringFromUTF8(std::string("\x80\xC2", 2));
        (void)invalid;
        TEST_ASSERT(alloc::getTag(rz(invalid)) == Tag_String);

        TEST_ASSERT(alloc::isConstant(alloc::allocStringFromUTF8("")));
    }
    {
        HeapConfig cfg;
        cfg.utf8_strings_enabled = false;
        initAllocator(cfg);
        HPointer s = alloc::allocStringFromUTF8("hello world");
        TEST_ASSERT(alloc::getTag(rz(s)) == Tag_String);
        TEST_ASSERT(content(s) == "hello world");
    }
}

/// Returns whether `hp` is a String in a UTF-8 form. An embedded constant, the empty String included, is not.
static bool isU8(HPointer hp) {
    void* o = rz(hp);
    return o != nullptr && StringOps::isUtf8(o);
}

/// Checks that operations on UTF-8 leaves give a UTF-8 form. An operation that gave UTF-16 could make later operations
/// on its result work in UTF-16 too.
///
/// `toUpper`, `toLower`, `reverse`, `repeat`, `padLeft`, `padRight`, `filter`, `append`, `concat`, `join`, and the
/// first part that `split` gives are checked for their form and not for their text. The last case is the reverse:
/// `append` of a UTF-8 and a UTF-16 operand is checked for its text and not for its form.
static void test_conservative_widening() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator();
    HPointer a = makeU8Leaf("Hello, World foo bar baz qux 123");
    HPointer b = makeU8Leaf("XYZ");
    alloc.getRootSet().addRoot(&a);
    alloc.getRootSet().addRoot(&b);

    TEST_ASSERT(isU8(StringOps::toUpper(rz(a))));
    TEST_ASSERT(isU8(StringOps::toLower(rz(a))));
    TEST_ASSERT(isU8(StringOps::reverse(rz(a))));
    TEST_ASSERT(isU8(StringOps::repeat(rz(a), 3)));
    TEST_ASSERT(isU8(StringOps::padLeft(rz(a), 50, static_cast<u16>(' '))));
    TEST_ASSERT(isU8(StringOps::padRight(rz(a), 50, static_cast<u16>(' '))));
    TEST_ASSERT(isU8(StringOps::filter([](u32 c) { return c != static_cast<u32>(' '); },
                                       rz(a))));
    TEST_ASSERT(isU8(StringOps::append(rz(a), rz(b))));

    HPointer list = alloc::listFromPointers(std::vector<HPointer>{a, b, a});
    TEST_ASSERT(isU8(StringOps::concat(list)));

    HPointer sep = makeU8Leaf(", ");
    alloc.getRootSet().addRoot(&sep);
    HPointer list2 = alloc::listFromPointers(std::vector<HPointer>{a, b});
    TEST_ASSERT(isU8(StringOps::join(rz(sep), list2)));

    HPointer csv = makeU8Leaf("aaa,bbb,ccc");
    HPointer comma = makeU8Leaf(",");
    alloc.getRootSet().addRoot(&csv);
    HPointer parts = StringOps::split(rz(comma), rz(csv));
    void* cell = rz(parts);
    TEST_ASSERT(cell != nullptr);
    Cons* c = static_cast<Cons*>(cell);
    TEST_ASSERT(StringOps::isUtf8(alloc.resolve(c->head.p)));

    HPointer u16 = makeU16("MID");
    alloc.getRootSet().addRoot(&u16);
    TEST_ASSERT(content(StringOps::append(rz(a), rz(u16))) ==
                std::string("Hello, World foo bar baz qux 123") + "MID");
}

/// Checks the String constructors that take Chars: `StringOps::fromChar`, `StringOps::cons` and the kernel's
/// `fromList`.
///
/// - `fromChar` gives a UTF-8 leaf for 'a' and a UTF-16 leaf of 1 unit for U+00E9.
/// - `cons` of 'a' gives "abc" in a UTF-8 form on a UTF-8 leaf, and as a UTF-16 leaf on a UTF-16 one. `cons` of U+00E9
///   on a UTF-8 leaf gives a UTF-16 leaf of 3 units.
/// - `fromList` gives a UTF-8 form for three ASCII Chars, and a UTF-16 leaf when one of two is U+00E9.
/// - U+1F600 becomes the surrogate pair D83D DE00 in `fromChar` and `fromList`. For `cons` the length, the first unit
///   and the unit after the pair are checked, and not the second unit. `foldl` and `foldr` over 'a', U+1F600, 'b' call
///   their function three times, `foldl` with the whole code point, and `filter` can drop it as one Char.
/// - `append` of a String from `fromChar` to a UTF-8 leaf gives a UTF-8 form with the right text.
static void test_seed_constructors() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator();

    HPointer a = StringOps::fromChar(u'a');
    TEST_ASSERT(alloc::getTag(rz(a)) == Tag_StringUtf8Leaf);
    TEST_ASSERT(content(a) == "a");
    HPointer e = StringOps::fromChar(0x00E9);
    TEST_ASSERT(alloc::getTag(rz(e)) == Tag_String);
    TEST_ASSERT(StringOps::length(rz(e)) == 1);

    HPointer base8 = makeU8Leaf("bc");
    alloc.getRootSet().addRoot(&base8);
    HPointer c1 = StringOps::cons(u'a', rz(base8));
    TEST_ASSERT(StringOps::isUtf8(rz(c1)));
    TEST_ASSERT(content(c1) == "abc");
    HPointer base16 = makeU16("bc");
    alloc.getRootSet().addRoot(&base16);
    HPointer c2 = StringOps::cons(u'a', rz(base16));
    TEST_ASSERT(alloc::getTag(rz(c2)) == Tag_String);
    TEST_ASSERT(content(c2) == "abc");
    HPointer c3 = StringOps::cons(0x00E9, rz(base8));
    TEST_ASSERT(alloc::getTag(rz(c3)) == Tag_String);
    TEST_ASSERT(StringOps::length(rz(c3)) == 3);

    // The last argument of `alloc::cons` is the slot kind of the head, and 3 is a raw Char.
    {
        HPointer l = alloc::listNil();
        alloc.getRootSet().addRoot(&l);
        l = alloc::cons(alloc::unboxedChar(u'c'), l, static_cast<u8>(3));
        l = alloc::cons(alloc::unboxedChar(u'b'), l, static_cast<u8>(3));
        l = alloc::cons(alloc::unboxedChar(u'a'), l, static_cast<u8>(3));
        HPointer s = Elm::Kernel::String::fromList(l);
        TEST_ASSERT(StringOps::isUtf8(rz(s)));
        TEST_ASSERT(content(s) == "abc");
    }
    {
        HPointer l = alloc::listNil();
        alloc.getRootSet().addRoot(&l);
        l = alloc::cons(alloc::unboxedChar(0x00E9), l, static_cast<u8>(3));
        l = alloc::cons(alloc::unboxedChar(u'a'), l, static_cast<u8>(3));
        HPointer s = Elm::Kernel::String::fromList(l);
        TEST_ASSERT(alloc::getTag(rz(s)) == Tag_String);
        TEST_ASSERT(StringOps::length(rz(s)) == 2);
        TEST_ASSERT(StringOps::charAt(rz(s), 1) == 0x00E9);
    }

    {
        HPointer g = StringOps::fromChar(0x1F600u);
        alloc.getRootSet().addRoot(&g);
        TEST_ASSERT(alloc::getTag(rz(g)) == Tag_String);
        TEST_ASSERT(StringOps::length(rz(g)) == 2);
        TEST_ASSERT(StringOps::charAt(rz(g), 0) == 0xD83D);
        TEST_ASSERT(StringOps::charAt(rz(g), 1) == 0xDE00);

        HPointer c4 = StringOps::cons(0x1F600u, rz(base8));
        TEST_ASSERT(StringOps::length(rz(c4)) == 4);
        TEST_ASSERT(StringOps::charAt(rz(c4), 0) == 0xD83D);
        TEST_ASSERT(StringOps::charAt(rz(c4), 2) == u'b');

        HPointer l = alloc::listNil();
        alloc.getRootSet().addRoot(&l);
        l = alloc::cons(alloc::unboxedChar(u'b'), l, static_cast<u8>(3));
        l = alloc::cons(alloc::unboxedChar(0x1F600u), l, static_cast<u8>(3));
        l = alloc::cons(alloc::unboxedChar(u'a'), l, static_cast<u8>(3));
        HPointer s = Elm::Kernel::String::fromList(l);
        alloc.getRootSet().addRoot(&s);
        TEST_ASSERT(StringOps::length(rz(s)) == 4);
        TEST_ASSERT(StringOps::charAt(rz(s), 1) == 0xD83D);
        TEST_ASSERT(StringOps::charAt(rz(s), 2) == 0xDE00);

        Unboxable n0 = alloc::unboxedInt(0);
        auto count = [](u32, Unboxable acc) { return alloc::unboxedInt(acc.i + 1); };
        TEST_ASSERT(StringOps::foldl(count, n0, rz(s)).i == 3);
        TEST_ASSERT(StringOps::foldr(count, n0, rz(s)).i == 3);
        auto sumCp = [](u32 c, Unboxable acc) { return alloc::unboxedInt(acc.i + c); };
        TEST_ASSERT(StringOps::foldl(sumCp, n0, rz(s)).i == 0x61 + 0x1F600 + 0x62);

        HPointer f = StringOps::filter([](u32 c) { return c != 0x1F600u; }, rz(s));
        TEST_ASSERT(content(f) == "ab");

        alloc.getRootSet().removeRoot(&s);
        alloc.getRootSet().removeRoot(&l);
        alloc.getRootSet().removeRoot(&g);
    }

    HPointer x = StringOps::fromChar(u'x');
    alloc.getRootSet().addRoot(&x);
    HPointer chain = StringOps::append(rz(base8), rz(x));
    TEST_ASSERT(StringOps::isUtf8(rz(chain)));
    TEST_ASSERT(content(chain) == "bcx");
}


/// Checks that `makeUtf8LeafFromBytes` gives the right text when its source is in the nursery and moves during the
/// call.
///
/// The function's own allocation may collect, and that moves the source, so the function must copy the bytes out first.
/// If it did not, it would read memory that the source has left. An `ECO_HEAP_VALIDATE` build normally overwrites that
/// memory with bytes that are not ASCII, so there an assertion in the function would fail. In other builds the old
/// bytes are normally still there, and the fault would not show.
///
/// Each of 4,000 rounds makes a Bytes value, roots it, and makes a leaf from the address of its bytes. At least one of
/// the calls must have moved the source. The lengths include 256 and 257, on either side of the size up to which the
/// function copies to a buffer on the C stack instead of a vector. For length 1 it normally returns a shared String and
/// allocates nothing, so those rounds do not test the copy.
///
/// Each round first allocates 0 to 12 objects of garbage. Without that variation each collection could fall at the same
/// point of a round, such as the allocation of the source, and none inside the call.
static void test_leaf_from_heap_bytes_under_gc() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator(pressureHeapConfig());
    const u32 lens[] = {1, 31, 128, 256, 257};
    int moved = 0;
    for (int iter = 0; iter < 4000; ++iter) {
        u32 len = lens[iter % 5];
        std::string want(len, ' ');
        for (u32 i = 0; i < len; ++i) want[i] = static_cast<char>('a' + (i * 7 + iter) % 26);
        for (int g = 0; g < iter % 13; ++g) (void)alloc::allocInt(g);
        HPointer bb = alloc::allocByteBuffer(reinterpret_cast<const u8*>(want.data()), len);
        alloc.getRootSet().addRoot(&bb);
        const u8* src = alloc::byteBufferData(Allocator::instance().resolve(bb));
        TEST_ASSERT(alloc.isInHeap(const_cast<u8*>(src)));
        HPointer leaf = StringOps::makeUtf8LeafFromBytes(src, len);
        if (alloc::byteBufferData(Allocator::instance().resolve(bb)) != src) ++moved;
        alloc.getRootSet().removeRoot(&bb);
        TEST_ASSERT(content(leaf) == want);
    }
    TEST_ASSERT(moved > 0);
}


/// Checks `equal` and the sign of `compare` against `std::u16string`, which also orders by UTF-16 unit, for every
/// ordered pair of 16 texts in every pair of their constructions.
///
/// `equal` and `compare` have separate code for two UTF-8 forms, for two UTF-16 leaves, and for any other pair. The
/// texts are the empty one, short ones that differ in length or in one unit around 8 units, some with U+00E9 or
/// U+1F600, and three of about 5,000 units that differ at the end.
///
/// The constructions are `allocString`, which gives a large String for the three long texts; for ASCII text, a UTF-8
/// leaf and a view; `slice` of a longer UTF-16 String; and `append` of two halves. For the empty text the first four
/// give the Empty constant, and `append` is used only for texts of two units or more. Only the long texts give a real
/// slice, because a short range is copied. `append` copies in every case, since no half is long enough for a rope. The
/// tags are not checked.
///
/// The Strings are not rooted, so the test depends on no collection running.
static void test_compare_split_all_forms() { G1SyntheticHeapScope g1Synthetic;
    initAllocator();
    std::vector<std::u16string> strs = {
        u"", u"a", u"abc", u"abcd", u"abcdefg", u"abcdefgh", u"abcdefghi", u"abcdefgx",
        u"b", u"é", u"aé", u"a\U0001F600", u"\U0001F600",
        std::u16string(5000, u'm'), std::u16string(5000, u'm') + u"n",
        std::u16string(4999, u'm') + u"l",
    };
    auto ascii = [](const std::u16string& u) {
        for (char16_t c : u) if (c >= 0x80) return false;
        return true;
    };
    auto narrow = [](const std::u16string& u) { return std::string(u.begin(), u.end()); };
    auto forms = [&](const std::u16string& u) {
        std::vector<HPointer> out;
        out.push_back(alloc::allocString(u));
        if (ascii(u)) {
            out.push_back(makeU8Leaf(narrow(u)));
            out.push_back(makeU8View(narrow(u)));
        }
        {
            std::u16string padded = u"XY" + u + u"Z";
            HPointer base = alloc::allocString(padded);
            out.push_back(StringOps::slice(rz(base), 2, 2 + static_cast<i64>(u.size())));
        }
        if (u.size() >= 2) {
            size_t h = u.size() / 2;
            HPointer l = ascii(u.substr(0, h)) ? makeU8View(narrow(u.substr(0, h)))
                                                : alloc::allocString(u.substr(0, h));
            HPointer r = alloc::allocString(u.substr(h));
            out.push_back(StringOps::append(rz(l), rz(r)));
        }
        return out;
    };
    int pairs = 0;
    for (const auto& x : strs) {
        for (const auto& y : strs) {
            int want = sign(x.compare(y));
            for (HPointer hx : forms(x)) {
                for (HPointer hy : forms(y)) {
                    TEST_ASSERT(sign(StringOps::compare(rz(hx), rz(hy))) == want);
                    TEST_ASSERT(StringOps::equal(rz(hx), rz(hy)) == (x == y));
                    ++pairs;
                }
            }
        }
    }
    TEST_ASSERT(pairs > 1000);
}

/// Checks that `eco_string_builder_alloc` with a width of 1 gives a UTF-8 form of the length asked for, with every byte
/// 0, for five lengths from 1 to 5,000.
///
/// The String is a finished object before its caller writes the text, and a UTF-8 form may hold only ASCII, so its
/// bytes must be ASCII from the start. Nursery memory is not cleared before it is used again by default, so the
/// function must clear them. To make a missing clear show, each round first fills 2,000 unrooted Bytes values with 0xFF
/// and calls `collectAtSafepoint`, so that later Strings may land on memory with old contents. The test does not check
/// that any did.
///
/// With the 16 KiB threshold of this heap all five lengths give leaves. The view that a longer String gets is not
/// tested.
static void test_builder_alloc_blank_is_ascii() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator(pressureHeapConfig());
    for (int round = 0; round < 4; ++round) {
        for (int i = 0; i < 2000; ++i) {
            alloc::BlankByteBuffer bb = alloc::allocByteBufferBlank(64);
            std::memset(bb.bytes, 0xFF, 64);
        }
        alloc.collectAtSafepoint();
        for (int64_t n : {1, 7, 31, 100, 5000}) {
            HPointer s = eco_string_builder_alloc(n, 1).toHPointer();
            void* obj = rz(s);
            TEST_ASSERT(StringOps::isUtf8(obj));
            TEST_ASSERT(StringOps::length(obj) == n);
            auto pr = StringOps::utf8Bytes(obj);
            TEST_ASSERT(pr.second == static_cast<u32>(n));
            for (u32 k = 0; k < pr.second; ++k)
                TEST_ASSERT(pr.first[k] == 0);
        }
    }
}

/// Adds the tests of this file to `suite`.
void registerUtf8StringTests(Testing::TestSuite& suite) {
    suite.add(Testing::TestCase("Utf8String: seed constructors (fromChar/cons/fromList)",
                                test_seed_constructors));
    suite.add(Testing::TestCase("Utf8String: conservative widening (UTF-8 in => UTF-8 out)",
                                test_conservative_widening));
    suite.add(Testing::TestCase("Utf8String: ingestion gate (allocStringFromUTF8)",
                                test_ingestion_gate));
    suite.add(Testing::TestCase("Utf8String: all forms agree (single-operand)",
                                test_forms_agree_single));
    suite.add(Testing::TestCase("Utf8String: large view agrees",
                                test_large_view_agrees));
    suite.add(Testing::TestCase("Utf8String: binary ops agree across forms",
                                test_binary_ops_cross_form));
    suite.add(Testing::TestCase("Utf8String: mixed non-ASCII operand",
                                test_mixed_nonascii_operand));
    suite.add(Testing::TestCase("Utf8String: astral stays UTF-16",
                                test_astral_stays_utf16));
    suite.add(Testing::TestCase("Utf8String: representation tags",
                                test_representation_tags));
    suite.add(Testing::TestCase("Utf8String: survives GC", test_utf8_survives_gc));
    suite.add(Testing::TestCase("Utf8String: compare/equal split, all forms (S9)",
                                test_compare_split_all_forms));
    suite.add(Testing::TestCase("Utf8String: leaf from heap bytes under GC (S11c)",
                                test_leaf_from_heap_bytes_under_gc));
    suite.add(Testing::TestCase("Utf8String: builder alloc blank bytes are ASCII (0)",
                                test_builder_alloc_blank_is_ascii));
}
