// Tests of `++`, and of the comparison and hashing of `""`. The Elm value that each gives must not depend on how its
// operands are represented.
//
// An Elm String has six heap forms and a list has two kinds of node, and one Elm value can be held in several of them.
// `""` and `[]` are embedded constants, words with no object behind them. `Utils::append` returns its first operand
// for a pair of objects that it does not recognise, so if it missed a form, an append could lose the second operand
// without an error. And `""` should always be the constant, but a String object of length 0 that some code made by
// mistake would still have to equal it. A comparison that looked only at the words would call the two different.
//
// The append tests build one value of each form and append every ordered pair of them, a form with itself included. The
// comparison tests build two String objects of length 0, a slice and a UTF-8 leaf. The functions that make those forms
// give `""` for a length of 0, so each object is made with some text and the length in its header is then set to 0.
//
// What the tests check:
//   - `Elm_Kernel_Utils_append` and `eco_string_append` give the concatenated text for all 64 pairs of 8 Strings: the
//     six heap forms, an interned literal and `""`.
//   - `Elm_Kernel_Utils_append` and `eco_list_append` give the concatenated elements for all 9 pairs of 3 lists of
//     Int: one of cells, one held in a chunk view, and `[]`.
//   - `Elm_Kernel_Utils_equal`, `Elm_Kernel_Utils_compare` and `eco_string_cmp3` find `""` and each object of length 0
//     equal, in both argument orders. `Elm_Kernel_Utils_notEqual` and `Elm_Kernel_Utils_cmp3` do so with `""` as the
//     first argument.
//   - `( "", 1 )` and the same tuple with an object of length 0 in place of `""` are equal by `Elm_Kernel_Utils_equal`,
//     with `""` on the left, and by `Elm_Kernel_Utils_compare`, in both orders.
//   - `Eco_Kernel_Hash_stringWithSeed` gives `""` and each object of length 0 the same hash, for one seed.
//
// Among what is not tested: which form the result of an append has, lists of anything but Int, operands that are
// lists of more than one chunk view, `<`, `<=`, `>` and `>=`, two objects of length 0 compared with each other, an
// object of length 0 in the other String forms or as an operand of `++`, and `""` inside lists, records and custom
// types.

#include "UtilsAppendEqualityTest.hpp"
#include "../../runtime/src/allocator/Heap.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/RuntimeExports.h"
#include "../../runtime/src/allocator/StringOps.hpp"
#include "../../elm-kernel/src/KernelExports.h"
#include "../../elm-kernel/src/ExportHelpers.hpp"
#include "../allocator/TestHelpers.hpp"
#include "../TestSuite.hpp"
#include <cstring>
#include <string>
#include <vector>

/// Returns the hash of the String `str` from `seed`. `eco-kernel/src/eco-kernel/KernelExports.h` has the contract.
extern "C" int64_t Eco_Kernel_Hash_stringWithSeed(int64_t seed, Elm::HPtr str);

using namespace Elm;
using namespace Elm::TestHelpers;
namespace Ex = Elm::Kernel::Export;

namespace {

// ---- `++` on every representation -----------------------------------------

/// A String in one of its representations, with the text it should hold.
///
/// `value` is not a root, so it may be stale after a collection.
struct Form {
    const char* name;
    HPtr value;
    std::string text;  ///< In UTF-8.
};

/// Returns the text of the String `h` in UTF-8, which is empty for `""`.
static std::string textOf(HPtr h) {
    return StringOps::toStdString(Ex::toPtr(h.toBits()));
}

/// Returns the heap tag of the object that `h` refers to. `h` must not be an embedded constant.
static Tag tagOf(HPtr h) {
    return alloc::getTag(Ex::toPtr(h.toBits()));
}

/// The ASCII text of the interned literal. `eco_alloc_string_literal_utf8` interns by the address of the bytes, so they
/// are in static storage, where no other text can take their address.
static const uint8_t kLiteralBytes[] = {'l', 'i', 't'};

/// Builds one String of each of the six heap forms, an interned literal and `""`, in the order that `checkFormTags`
/// expects.
///
/// Nothing is rooted, here or in the result, so this relies on no collection running once the first String is made. It
/// must be called on a heap that `initAllocator` has just reset to the default configuration.
static std::vector<Form> stringForms() {
    std::vector<Form> forms;

    // A large String, whose units are in a separate body. It is allocated first, while no unrooted word is held,
    // because the allocation of a large body can start a collection. Everything after it is small.
    std::u16string big(6000, u'z');
    big[0] = u'ç';
    HPointer large = alloc::allocString(reinterpret_cast<const u16*>(big.data()), big.size());

    // A UTF-16 leaf.
    std::u16string w16 = u"éx";
    HPointer leaf = alloc::allocString(reinterpret_cast<const u16*>(w16.data()), w16.size());
    forms.push_back({"utf16-leaf", HPtr::fromHPointer(leaf), "\xc3\xa9x"});

    // A UTF-8 leaf, which holds its bytes itself.
    const u8 ab[] = {'a', 'b'};
    forms.push_back({"utf8-leaf", HPtr::fromHPointer(StringOps::makeUtf8LeafFromBytes(ab, 2)), "ab"});

    // A UTF-8 view of bytes 2 to 6 of a ByteBuffer.
    const char* src = "0123456789abcdefghij";
    HPointer bb = alloc::allocByteBuffer(reinterpret_cast<const u8*>(src), std::strlen(src));
    forms.push_back({"utf8-view", HPtr::fromHPointer(StringOps::makeUtf8View(bb, 2, 5)), "23456"});

    // A slice of units 1 to 3 of a UTF-16 leaf.
    std::u16string u16b = u"épqrs";
    HPointer base = alloc::allocString(reinterpret_cast<const u16*>(u16b.data()), u16b.size());
    forms.push_back({"slice", HPtr::fromHPointer(StringOps::makeSlice(base, 1, 3)), "pqr"});

    // A rope of a UTF-8 leaf and a UTF-16 leaf. It is made with `makeRope` because `append` copies operands as short as
    // these into one leaf.
    const u8 cd[] = {'c', 'd'};
    HPointer l = StringOps::makeUtf8LeafFromBytes(cd, 2);
    std::u16string u16c = u"è";
    HPointer r = alloc::allocString(reinterpret_cast<const u16*>(u16c.data()), u16c.size());
    forms.push_back({"rope", HPtr::fromHPointer(StringOps::makeRope(l, r)), "cd\xc3\xa8"});

    forms.push_back({"large", HPtr::fromHPointer(large),
                     std::string("\xc3\xa7") + std::string(5999, 'z')});

    // An interned literal. It is normally in `PermanentSpace`, outside the collected heap, which nothing here checks.
    forms.push_back({"literal", eco_alloc_string_literal_utf8(kLiteralBytes, 3), "lit"});

    // The Empty constant.
    forms.push_back({"empty-const", HPtr::fromHPointer(alloc::emptyString()), ""});
    return forms;
}

/// Checks that `f`, a result of `stringForms`, has the six heap forms at indexes 0 to 5 and an embedded constant at 7,
/// and that each String holds its expected text. The form of the literal, at index 6, is not checked.
static void checkFormTags(const std::vector<Form>& f) {
    TEST_ASSERT(tagOf(f[0].value) == Tag_String);
    TEST_ASSERT(tagOf(f[1].value) == Tag_StringUtf8Leaf);
    TEST_ASSERT(tagOf(f[2].value) == Tag_StringUtf8View);
    TEST_ASSERT(tagOf(f[3].value) == Tag_StringSlice);
    TEST_ASSERT(tagOf(f[4].value) == Tag_StringRope);
    TEST_ASSERT(tagOf(f[5].value) == Tag_LargeStringHeader);
    TEST_ASSERT(Ex::toPtr(f[7].value.toBits()) == nullptr);
    for (const Form& x : f) TEST_ASSERT(textOf(x.value) == x.text);
}

/// An append function under test, which takes the words of two Strings or of two lists and returns the word of the
/// result. It may collect, so the caller must root any other word that it still needs.
using AppendFn = HPtr (*)(HPtr, HPtr);

/// Checks that `fn` gives the concatenated text for every ordered pair of the Strings of `stringForms`. `fnName` is the
/// name to print for `fn` if it does not. Resets the heap first.
static void checkStringAppendMatrix(AppendFn fn, const char* fnName) {
    initAllocator();
    std::vector<Form> forms = stringForms();
    checkFormTags(forms);
    // An append can collect, so the operands are passed from these rooted copies. `forms` keeps the old words and is
    // used below only for its names and texts.
    std::vector<HPointer> roots;
    for (const Form& x : forms) roots.push_back(x.value.toHPointer());
    StackRootRangeGuard guard(roots.data(), roots.size(), ~0ULL);
    for (size_t i = 0; i < forms.size(); ++i) {
        for (size_t j = 0; j < forms.size(); ++j) {
            const Form& a = forms[i];
            const Form& b = forms[j];
            HPtr r = fn(HPtr::fromHPointer(roots[i]), HPtr::fromHPointer(roots[j]));
            std::string got = textOf(r);
            if (got != a.text + b.text) {
                TEST_FAIL(std::string("SD-17 ") + fnName + "(" + a.name + ", " + b.name +
                          ") is not the concatenation (got " + std::to_string(got.size()) +
                          " bytes, expected " + std::to_string(a.text.size() + b.text.size()) + ")");
            }
        }
    }
}

/// Checks `Elm_Kernel_Utils_append`, the `++` that decides at run time between Strings and lists, on Strings.
static void test_sd17_utils_append_string_forms() {
    checkStringAppendMatrix(&Elm_Kernel_Utils_append, "Elm_Kernel_Utils_append");
}

/// Checks `eco_string_append`, the `++` for operands known to be Strings.
static void test_sd17_eco_string_append_forms() {
    checkStringAppendMatrix(&eco_string_append, "eco_string_append");
}

/// Returns the list of `vals`, made of list cells only. The word is not rooted.
static HPointer consInts(const std::vector<i64>& vals) {
    HPointer list = alloc::listNil();
    for (auto it = vals.rbegin(); it != vals.rend(); ++it)
        list = alloc::cons(alloc::unboxedInt(*it), list, static_cast<u8>(1));
    return list;
}

/// Returns the list of `vals` as one chunk view that covers a whole list backing. `vals` must not be empty. The word is
/// not rooted.
static HPointer chunkInts(const std::vector<i64>& vals) {
    HPointer backing = alloc::listBacking(static_cast<u32>(vals.size()), 1);
    ListBacking* lb = static_cast<ListBacking*>(Allocator::instance().resolve(backing));
    for (size_t i = 0; i < vals.size(); i++) lb->elems[i].i = vals[i];
    return alloc::consChunkView(backing, 0, static_cast<u32>(vals.size()), alloc::listNil(), 1);
}

/// Returns the elements of the list `h`, and fails the test if one is not a raw Int.
static std::vector<i64> intsOf(HPtr h) {
    std::vector<i64> out;
    for (alloc::ListCursor c(h.toHPointer()); !c.done(); c.next()) {
        TEST_ASSERT(c.currentKind() == 1u);
        out.push_back(c.current().i);
    }
    return out;
}

/// Checks that `fn` gives the concatenated elements for every ordered pair of three lists of Int: one of cells, one
/// held in a chunk view, and `[]`. `fnName` is the name to print for `fn` if it does not. Resets the heap first.
static void checkListAppendMatrix(AppendFn fn, const char* fnName) {
    initAllocator();
    // As with the Strings, no collection may run while `forms` is built, and the appends use the rooted copies.
    struct LForm { const char* name; HPtr value; std::vector<i64> elems; };
    std::vector<LForm> forms = {
        {"cons", HPtr::fromHPointer(consInts({1, 2})), {1, 2}},
        {"chunk", HPtr::fromHPointer(chunkInts({3, 4, 5})), {3, 4, 5}},
        {"nil", HPtr::fromHPointer(alloc::listNil()), {}},
    };
    TEST_ASSERT(tagOf(forms[0].value) == Tag_Cons);
    TEST_ASSERT(tagOf(forms[1].value) == Tag_ConsChunk);
    std::vector<HPointer> roots;
    for (const LForm& x : forms) roots.push_back(x.value.toHPointer());
    StackRootRangeGuard guard(roots.data(), roots.size(), ~0ULL);
    for (size_t i = 0; i < forms.size(); ++i) {
        for (size_t j = 0; j < forms.size(); ++j) {
            const LForm& a = forms[i];
            const LForm& b = forms[j];
            std::vector<i64> want = a.elems;
            want.insert(want.end(), b.elems.begin(), b.elems.end());
            if (intsOf(fn(HPtr::fromHPointer(roots[i]), HPtr::fromHPointer(roots[j]))) != want) {
                TEST_FAIL(std::string("SD-17 ") + fnName + "(" + a.name + ", " + b.name +
                          ") is not the concatenation");
            }
        }
    }
}

/// Checks `Elm_Kernel_Utils_append`, the `++` that decides at run time between Strings and lists, on lists.
static void test_sd17_utils_append_list_forms() {
    checkListAppendMatrix(&Elm_Kernel_Utils_append, "Elm_Kernel_Utils_append");
}

/// Checks `eco_list_append`, the `++` for operands known to be lists.
static void test_sd17_eco_list_append_forms() {
    checkListAppendMatrix(&eco_list_append, "eco_list_append");
}

// ---- `""` and a String object of length 0 ---------------------------------
//
// The tests below keep words that are not rooted across small allocations, on a heap that `initAllocator` has just
// reset, and rely on no collection running. In an `ECO_HEAP_VALIDATE` build a minor collection also walks the new
// objects that nothing refers to, and the header of the shrunken leaf gives that walk a size of 8 bytes, less than the
// leaf occupies.

/// Returns `""`, the Empty constant.
static HPtr emptyConst() { return HPtr::fromHPointer(alloc::emptyString()); }

/// Returns a String slice whose length has been set to 0. It is made as a slice of one unit, because `makeSlice` gives
/// `""` for a length of 0.
static HPtr zeroLengthSlice() {
    std::u16string s = u"éq";
    HPointer base = alloc::allocString(reinterpret_cast<const u16*>(s.data()), s.size());
    HPointer slc = StringOps::makeSlice(base, 0, 1);
    static_cast<Header*>(Allocator::instance().resolve(slc))->size = 0;
    return HPtr::fromHPointer(slc);
}

/// Returns a UTF-8 leaf whose length has been set to 0.
///
/// It is made with two bytes. For a single ASCII byte `makeUtf8LeafFromBytes` can return the String that the whole
/// process shares for that character, and shrinking that one would empty it for every later test in the process.
static HPtr zeroLengthUtf8Leaf() {
    const u8 ab[] = {'a', 'b'};
    HPointer leaf = StringOps::makeUtf8LeafFromBytes(ab, 2);
    static_cast<Header*>(Allocator::instance().resolve(leaf))->size = 0;
    return HPtr::fromHPointer(leaf);
}

/// Returns the slice and the UTF-8 leaf of length 0, after checking that each is a String object and not a constant,
/// and that its length is 0.
static std::vector<HPtr> zeroLengthForms() {
    std::vector<HPtr> v = {zeroLengthSlice(), zeroLengthUtf8Leaf()};
    for (HPtr z : v) {
        void* p = Ex::toPtr(z.toBits());
        TEST_ASSERT(p != nullptr && alloc::isString(p));
        TEST_ASSERT(StringOps::length(p) == 0);
    }
    return v;
}

/// Returns whether the Bool `b` is True.
static bool isTrue(HPtr b) { return Ex::decodeBoxedBool(b.toBits()); }

/// Checks that `Elm_Kernel_Utils_equal` gives True for `""` and each object of length 0, in both argument orders.
static void test_sd26_utils_equal() {
    initAllocator();
    for (HPtr z : zeroLengthForms()) {
        if (!isTrue(Elm_Kernel_Utils_equal(emptyConst(), z)))
            TEST_FAIL("SD-26: Elm_Kernel_Utils_equal(\"\", zero-length heap String) is False");
        if (!isTrue(Elm_Kernel_Utils_equal(z, emptyConst())))
            TEST_FAIL("SD-26: Elm_Kernel_Utils_equal(zero-length heap String, \"\") is False");
    }
}

/// Checks that `Elm_Kernel_Utils_notEqual` does not give True for `""` and each object of length 0, with `""` first.
static void test_sd26_utils_not_equal() {
    initAllocator();
    for (HPtr z : zeroLengthForms()) {
        if (isTrue(Elm_Kernel_Utils_notEqual(emptyConst(), z)))
            TEST_FAIL("SD-26: Elm_Kernel_Utils_notEqual(\"\", zero-length heap String) is True");
    }
}

/// Checks that `Elm_Kernel_Utils_compare` gives EQ for `""` and each object of length 0, in both argument orders.
static void test_sd26_utils_compare() {
    initAllocator();
    uint64_t eq = Eco_Runtime_getOrderEQ().toBits();
    for (HPtr z : zeroLengthForms()) {
        if (Elm_Kernel_Utils_compare(emptyConst(), z).toBits() != eq)
            TEST_FAIL("SD-26: Elm_Kernel_Utils_compare(\"\", zero-length heap String) is not EQ");
        if (Elm_Kernel_Utils_compare(z, emptyConst()).toBits() != eq)
            TEST_FAIL("SD-26: Elm_Kernel_Utils_compare(zero-length heap String, \"\") is not EQ");
    }
}

/// Checks that `Elm_Kernel_Utils_cmp3`, the comparison that gives a sign instead of an Order, gives 0 for `""` and each
/// object of length 0, with `""` first.
static void test_sd26_utils_cmp3() {
    initAllocator();
    for (HPtr z : zeroLengthForms()) {
        if (Elm_Kernel_Utils_cmp3(emptyConst(), z) != 0)
            TEST_FAIL("SD-26: Elm_Kernel_Utils_cmp3(\"\", zero-length heap String) != 0");
    }
}

/// Checks that `eco_string_cmp3`, the same comparison for operands known to be Strings, gives 0 for `""` and each
/// object of length 0, in both argument orders. It tests for `""` in code of its own.
static void test_sd26_eco_string_cmp3() {
    initAllocator();
    for (HPtr z : zeroLengthForms()) {
        if (eco_string_cmp3(emptyConst(), z) != 0)
            TEST_FAIL("SD-26: eco_string_cmp3(\"\", zero-length heap String) != 0");
        if (eco_string_cmp3(z, emptyConst()) != 0)
            TEST_FAIL("SD-26: eco_string_cmp3(zero-length heap String, \"\") != 0");
    }
}

/// Returns the tuple `( s, n )`. The word is not rooted.
static HPtr tupleStrInt(HPtr s, i64 n) {
    // The mask 0x4 gives slot 0 kind 0, boxed, and slot 1 kind 1, a raw Int.
    return HPtr::fromHPointer(
        alloc::tuple2(alloc::boxed(s.toHPointer()), alloc::unboxedInt(n), 0x4));
}

/// Checks that `Elm_Kernel_Utils_equal` gives True for `( "", 1 )` and `( z, 1 )`, in that order, where `z` is each
/// object of length 0. The fields of a tuple are compared by other code than two Strings passed directly.
static void test_sd26_tuple_field_equal() {
    initAllocator();
    for (HPtr z : zeroLengthForms()) {
        HPtr a = tupleStrInt(emptyConst(), 1);
        HPtr b = tupleStrInt(z, 1);
        if (!isTrue(Elm_Kernel_Utils_equal(a, b)))
            TEST_FAIL("SD-26: (\"\", 1) == (zero-length heap String, 1) is False");
    }
}

/// Checks that `Elm_Kernel_Utils_compare` gives EQ for `( "", 1 )` and `( z, 1 )`, in both argument orders, where `z`
/// is each object of length 0. The fields of a tuple are ordered by other code than two Strings passed directly.
static void test_sd26_tuple_field_compare() {
    initAllocator();
    uint64_t eq = Eco_Runtime_getOrderEQ().toBits();
    for (HPtr z : zeroLengthForms()) {
        HPtr a = tupleStrInt(emptyConst(), 1);
        HPtr b = tupleStrInt(z, 1);
        TEST_ASSERT(Elm_Kernel_Utils_compare(a, b).toBits() == eq);
        TEST_ASSERT(Elm_Kernel_Utils_compare(b, a).toBits() == eq);
    }
}

/// Checks that `Eco_Kernel_Hash_stringWithSeed` gives `""` and each object of length 0 the same hash from the seed
/// 12345. The value of the hash is not checked.
static void test_sd26_hash() {
    initAllocator();
    for (HPtr z : zeroLengthForms()) {
        TEST_ASSERT(Eco_Kernel_Hash_stringWithSeed(12345, emptyConst()) ==
                    Eco_Kernel_Hash_stringWithSeed(12345, z));
    }
}

}  // namespace

void registerUtilsAppendEqualityTests(Testing::TestSuite& suite) {
    suite.add(Testing::UnitTest("SD-17 Utils_append string forms", test_sd17_utils_append_string_forms));
    suite.add(Testing::UnitTest("SD-17 eco_string_append string forms", test_sd17_eco_string_append_forms));
    suite.add(Testing::UnitTest("SD-17 Utils_append list forms", test_sd17_utils_append_list_forms));
    suite.add(Testing::UnitTest("SD-17 eco_list_append list forms", test_sd17_eco_list_append_forms));
    suite.add(Testing::UnitTest("SD-26 [latent] Utils_equal empty vs zero-length heap", test_sd26_utils_equal));
    suite.add(Testing::UnitTest("SD-26 [latent] Utils_notEqual empty vs zero-length heap", test_sd26_utils_not_equal));
    suite.add(Testing::UnitTest("SD-26 [latent] Utils_compare empty vs zero-length heap", test_sd26_utils_compare));
    suite.add(Testing::UnitTest("SD-26 [latent] Utils_cmp3 empty vs zero-length heap", test_sd26_utils_cmp3));
    suite.add(Testing::UnitTest("SD-26 [latent] eco_string_cmp3 empty vs zero-length heap", test_sd26_eco_string_cmp3));
    suite.add(Testing::UnitTest("SD-26 [latent] tuple field equal empty vs zero-length heap", test_sd26_tuple_field_equal));
    suite.add(Testing::UnitTest("SD-26 tuple field compare empty vs zero-length heap", test_sd26_tuple_field_compare));
    suite.add(Testing::UnitTest("SD-26 Eco.Hash empty vs zero-length heap", test_sd26_hash));
}
