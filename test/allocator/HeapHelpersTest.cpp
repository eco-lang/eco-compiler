// Tests of the functions in HeapHelpers.hpp that make and read Elm values on the collected heap.
//
// C++ code in the kernels and the runtime makes many of its Elm values with these functions. A function that writes a
// wrong field, slot kind or size gives a value that reads back wrongly, or that makes a collection drop, corrupt or
// misread an object, and the failure then shows far from its cause.
//
// Tests that use the heap start from a fresh one, made by `initAllocator` with the default configuration, apart from
// the minor-collection settings that `ECO_TEST_MINOR_THREADS` can change if it is set; a property test makes one for
// each generated case. A value is usually held in a plain variable until the test registers it as a root, which is
// safe only because a case allocates far too little to start a collection of its own.
//
// A field that may hold either a reference or a raw number is a slot, and a 2-bit slot kind says which: 0 boxed (an
// `HPointer`), 1 Int, 2 Float, 3 Char. A tuple, `Custom`, `Record` or closure records the kinds of its slots, or of
// the first ones if it has many, in a mask, slot `i` at bits `2i` and `2i + 1`, so 0x5 is two Ints and 0x15 is three.
// An array records one kind, which all its elements have.
//
// Many tests store boxed Ints in slots, because an `ElmInt` is a convenient small heap object. Compiled programs keep
// Ints raw, and `ECO_HEAP_VALIDATE` builds abort on some boxed ones. Every property test therefore opens a
// `G1SyntheticHeapScope`, which turns off those checks on its thread, whether or not it stores a boxed Int.
//
// What the tests establish:
// - Constants: False, True and Empty are the words 0x4, 0x5 and 0x6, and Nil, Unit, `Nothing`, `""` and `{}` are all
//   Empty.
// - Primitives: `allocInt`, `allocFloat` and `allocChar` store the value and the tag, and the `unboxed...` helpers
//   store the value.
// - Strings and Bytes: the length reads back, for ASCII text of up to 99 characters and Bytes of up to 99 bytes, and so
//   do the contents, for text of up to 49 characters and the same Bytes.
// - Tags: `getTag` tells a boxed Int, a String and a list cell apart.
// - Lists, tuples and `just`: the raw Int fields read back.
// - Arrays: capacity, length, contents and slot kind, and the refusal of a push into a full array.
// - Closures: 30 captures, with kinds recorded for the first `CLOSURE_HDR_SLOTS`.
// - Survival: rooted Strings, Bytes, lists, arrays, boxed Floats and Chars, tuples, customs, records, closures,
//   Processes, Tasks, `DynRecord`s and `FieldGroup`s still hold what each test checks after one minor collection, or
//   two in `testMixedStructuresSurviveGC`.
//
// Among what is not tested:
// - major collections and promotion to the old generation;
// - raw Floats and Chars as fields of lists, tuples, customs, records and closures;
// - NaN and infinite Floats, UTF-8 text that is not ASCII, and large Strings and Bytes;
// - chunked lists, builders, `ok`, `err` and `allocTaskUnboxed`;
// - whether a collection takes a raw Int for a reference. The Ints used are small numbers that are not addresses in
//   the heap, and in an ordinary build a minor collection leaves such a word alone even if it looks at it;
// - in an ordinary build, whether a collection follows every reference. No test allocates on the heap after a
//   collection, so after a single one, an object that was missed is by default still intact at its old address and
//   reads back right.

#include "HeapHelpersTest.hpp"
#include <rapidcheck.h>
#include <cstring>
#include <cmath>
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../runtime/src/allocator/StringOps.hpp"
#include "TestHelpers.hpp"

using namespace Elm;
using namespace Elm::alloc;

// ============================================================================
// Embedded Constants Tests
// ============================================================================

/// Checks that `listNil` returns the word 0x6, that its address bits are 0, and that `isNil`, `isEmpty` and
/// `isConstant` accept it.
Testing::UnitTest testNilConstant("Nil is the merged empty constant (word 0x6)", []() {
    HPointer nil = listNil();
    TEST_ASSERT(Elm::hpBits(nil) == 0x6ULL);
    TEST_ASSERT(nil.ptr == 0);
    TEST_ASSERT(isNil(nil));
    TEST_ASSERT(isEmpty(nil));
    TEST_ASSERT(isConstant(nil));
});

/// Checks that `unit` returns the word 0x6, and that `isConstant`, `isEmpty` and `isNil` accept it. `isNil` does
/// because Unit and Nil are one word.
Testing::UnitTest testUnitConstant("Unit is the merged empty constant", []() {
    HPointer u = unit();
    TEST_ASSERT(Elm::hpBits(u) == 0x6ULL);
    TEST_ASSERT(isConstant(u));
    TEST_ASSERT(isNil(u));
    TEST_ASSERT(isEmpty(u));
});

/// Checks the words of True and False, that `isConstant` and `isBoolConst` accept both, that `boolValue` tells them
/// apart, and that `isEmpty` accepts neither.
Testing::UnitTest testBoolConstants("Bool constants are distinct (False 0x4, True 0x5)", []() {
    HPointer t = elmTrue();
    HPointer f = elmFalse();
    TEST_ASSERT(Elm::hpBits(t) == 0x5ULL);
    TEST_ASSERT(Elm::hpBits(f) == 0x4ULL);
    TEST_ASSERT(Elm::hpBits(t) != Elm::hpBits(f));
    TEST_ASSERT(isConstant(t));
    TEST_ASSERT(isConstant(f));
    TEST_ASSERT(isBoolConst(t));
    TEST_ASSERT(isBoolConst(f));
    TEST_ASSERT(boolValue(t));
    TEST_ASSERT(!boolValue(f));
    TEST_ASSERT(!isEmpty(t));
    TEST_ASSERT(!isEmpty(f));
});

/// Checks that `nothing` returns the word 0x6, and that `isConstant` and `isEmpty` accept it.
Testing::UnitTest testNothingConstant("Nothing is the merged empty constant", []() {
    HPointer n = nothing();
    TEST_ASSERT(Elm::hpBits(n) == 0x6ULL);
    TEST_ASSERT(isConstant(n));
    TEST_ASSERT(isEmpty(n));
});

/// Checks that `emptyString` returns the word 0x6, and that `isConstant` and `isEmptyString` accept it.
Testing::UnitTest testEmptyStringConstant("Empty string is the merged empty constant", []() {
    HPointer e = emptyString();
    TEST_ASSERT(Elm::hpBits(e) == 0x6ULL);
    TEST_ASSERT(isConstant(e));
    TEST_ASSERT(isEmptyString(e));
});

/// Checks that `emptyRecord` returns the word 0x6, and that `isConstant` and `isEmpty` accept it.
Testing::UnitTest testEmptyRecordConstant("Empty record is the merged empty constant", []() {
    HPointer r = emptyRecord();
    TEST_ASSERT(Elm::hpBits(r) == 0x6ULL);
    TEST_ASSERT(isConstant(r));
    TEST_ASSERT(isEmpty(r));
});

/// Checks the words of False, True and Empty, and that Nil, Unit, `Nothing`, `""` and `{}` all equal Empty. The
/// null-cons words, which are constants too, are not looked at.
Testing::UnitTest testAllConstantsDistinct("There are exactly three distinct constant words", []() {
    TEST_ASSERT(Elm::hpBits(elmFalse()) == 0x4ULL);
    TEST_ASSERT(Elm::hpBits(elmTrue()) == 0x5ULL);
    TEST_ASSERT(Elm::hpBits(empty()) == 0x6ULL);

    HPointer empties[] = {
        listNil(), unit(), nothing(), emptyString(), emptyRecord()
    };
    for (const HPointer& e : empties) {
        TEST_ASSERT(Elm::hpBits(e) == Elm::hpBits(empty()));
    }
});

// ============================================================================
// Primitive Allocation Tests
// ============================================================================

/// Checks that `allocInt` returns a heap object, not a constant, with the tag `Tag_Int` and the generated value.
Testing::TestCase testAllocIntPreservesValue("allocInt preserves value", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        i64 value = *rc::gen::arbitrary<i64>();
        HPointer ptr = allocInt(value);

        RC_ASSERT(!isConstant(ptr));

        void* obj = alloc.resolve(ptr);
        RC_ASSERT(static_cast<bool>(obj));

        ElmInt* intObj = static_cast<ElmInt*>(obj);
        RC_ASSERT(intObj->header.tag == Tag_Int);
        RC_ASSERT(intObj->value == value);
    });
});

/// Checks the tag and the value of the object that `allocFloat` makes, for a finite Float.
Testing::TestCase testAllocFloatPreservesValue("allocFloat preserves value", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        f64 value = *rc::gen::suchThat(rc::gen::arbitrary<f64>(), [](f64 f) {
            return std::isfinite(f);
        });

        HPointer ptr = allocFloat(value);

        void* obj = alloc.resolve(ptr);
        RC_ASSERT(static_cast<bool>(obj));

        ElmFloat* floatObj = static_cast<ElmFloat*>(obj);
        RC_ASSERT(floatObj->header.tag == Tag_Float);
        RC_ASSERT(floatObj->value == value);
    });
});

/// Checks the tag and the value of the object that `allocChar` makes, for a number from 0 to 0x10FFFF. The range
/// includes the surrogates.
Testing::TestCase testAllocCharPreservesValue("allocChar preserves value", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        u32 value = *rc::gen::inRange<u32>(0, 0x110000);
        HPointer ptr = allocChar(value);

        void* obj = alloc.resolve(ptr);
        RC_ASSERT(static_cast<bool>(obj));

        ElmChar* charObj = static_cast<ElmChar*>(obj);
        RC_ASSERT(charObj->header.tag == Tag_Char);
        RC_ASSERT(charObj->value == value);
    });
});

// ============================================================================
// Unboxable Helper Tests
// ============================================================================

/// Checks that the `i` member of what `unboxedInt` returns is the generated value.
Testing::TestCase testUnboxedIntValue("unboxedInt creates correct Unboxable", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        i64 value = *rc::gen::arbitrary<i64>();
        Unboxable u = unboxedInt(value);
        RC_ASSERT(u.i == value);
    });
});

/// Checks that the `f` member of what `unboxedFloat` returns is the generated value, for a finite Float.
Testing::TestCase testUnboxedFloatValue("unboxedFloat creates correct Unboxable", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        f64 value = *rc::gen::suchThat(rc::gen::arbitrary<f64>(), [](f64 f) {
            return std::isfinite(f);
        });
        Unboxable u = unboxedFloat(value);
        RC_ASSERT(u.f == value);
    });
});

/// Checks that `unboxedChar` gives a word that equals the code point as a whole, so that its upper 32 bits are 0. Code
/// that reads a Char slot as a word relies on that.
Testing::TestCase testUnboxedCharValue("unboxedChar creates correct Unboxable", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        u32 value = *rc::gen::inRange<u32>(0, 0x110000);
        // The -1 has no bearing on the result, because the assignment below replaces the whole word.
        Unboxable u;
        u.i = -1;
        u = unboxedChar(value);
        RC_ASSERT(u.c == value);
        RC_ASSERT(static_cast<u64>(u.i) == static_cast<u64>(value));
    });
});

// ============================================================================
// String Allocation Tests
// ============================================================================

/// Checks that `allocString` returns the Empty constant for text of length 0, not an object.
Testing::UnitTest testEmptyStringReturnsConstant("Empty string returns constant", []() {
    initAllocator();

    HPointer ptr = allocString(u"");
    TEST_ASSERT(isConstant(ptr));
    TEST_ASSERT(isEmptyString(ptr));
    TEST_ASSERT(Elm::hpBits(ptr) == 0x6ULL);
});

/// Checks that `allocString` makes a heap object whose length is that of the text, 1 to 99 ASCII characters.
Testing::TestCase testStringLengthPreserved("String length preserved", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        size_t len = *rc::gen::inRange<size_t>(1, 100);
        std::u16string str;
        str.reserve(len);
        for (size_t i = 0; i < len; ++i) {
            str.push_back(static_cast<char16_t>(*rc::gen::inRange<int>(32, 126)));
        }

        HPointer ptr = allocString(str);
        RC_ASSERT(!isConstant(ptr));

        void* obj = alloc.resolve(ptr);
        RC_ASSERT(static_cast<bool>(obj));
        RC_ASSERT(stringLength(obj) == len);
    });
});

/// Checks each UTF-16 unit of the String that `allocString` makes from 1 to 49 ASCII characters.
Testing::TestCase testStringDataPreserved("String data preserved", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        size_t len = *rc::gen::inRange<size_t>(1, 50);
        std::u16string str;
        for (size_t i = 0; i < len; ++i) {
            str.push_back(static_cast<char16_t>(*rc::gen::inRange<int>(32, 126)));
        }

        HPointer ptr = allocString(str);
        void* obj = alloc.resolve(ptr);

        const u16* data = stringData(obj);
        for (size_t i = 0; i < len; ++i) {
            RC_ASSERT(data[i] == static_cast<u16>(str[i]));
        }
    });
});

/// Checks the length and each character of the String that `allocStringFromUTF8` makes from 1 to 49 ASCII characters.
/// The decoding of longer UTF-8 sequences is not tested.
Testing::TestCase testAllocStringFromUTF8("UTF-8 string allocation works", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        size_t len = *rc::gen::inRange<size_t>(1, 50);
        std::string ascii;
        for (size_t i = 0; i < len; ++i) {
            ascii.push_back(static_cast<char>(*rc::gen::inRange<int>(32, 126)));
        }

        HPointer ptr = allocStringFromUTF8(ascii);
        void* obj = alloc.resolve(ptr);

        RC_ASSERT(stringLength(obj) == len);

        // With the default configuration `allocStringFromUTF8` makes a UTF-8 leaf of ASCII text this short, and
        // `stringData` cannot read one. `StringOps::charAt` reads every form.
        for (size_t i = 0; i < len; ++i) {
            RC_ASSERT(Elm::StringOps::charAt(obj, static_cast<i64>(i))
                      == static_cast<u16>(ascii[i]));
        }
    });
});

// ============================================================================
// List Allocation Tests
// ============================================================================

/// Checks that `cons` makes a heap object with the tag `Tag_Cons`. Its fields are not checked here.
Testing::UnitTest testConsCreatesValidCell("cons creates valid Cons cell", []() {
    auto& alloc = initAllocator();

    HPointer ptr = cons(unboxedInt(42), listNil(), false);

    TEST_ASSERT(!isConstant(ptr));

    void* obj = alloc.resolve(ptr);
    TEST_ASSERT(obj != nullptr);

    Header* hdr = static_cast<Header*>(obj);
    TEST_ASSERT(hdr->tag == Tag_Cons);
});

/// Checks the raw Int head and the Nil tail of a list of one element, and that the low bit of its slot kind is set, as
/// for an Int.
Testing::TestCase testConsPreservesHeadAndTail("cons preserves head and tail", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        i64 value = *rc::gen::arbitrary<i64>();
        HPointer ptr = cons(unboxedInt(value), listNil(), false);

        void* obj = alloc.resolve(ptr);
        Cons* cell = static_cast<Cons*>(obj);

        RC_ASSERT(cell->head.i == value);
        RC_ASSERT(isNil(cell->tail));
        RC_ASSERT(cell->header.unboxed & 1);
    });
});

/// Checks that a walk along the list made by `listFromInts` gives the same 0 to 19 Ints in order.
///
/// The walk reads each node as a `Cons`. It relies on `eco_g_list_chunks` being off, as it is by default; with it on, a
/// list of `LIST_CHUNK_MIN_ELEMS` elements or more could be made of chunk views.
Testing::TestCase testListFromIntsRoundtrip("listFromInts roundtrip", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        size_t len = *rc::gen::inRange<size_t>(0, 20);
        std::vector<i64> values;
        for (size_t i = 0; i < len; ++i) {
            values.push_back(*rc::gen::inRange<i64>(-1000, 1000));
        }

        HPointer list = listFromInts(values);

        std::vector<i64> extracted;
        HPointer current = list;
        while (!isNil(current)) {
            void* obj = alloc.resolve(current);
            RC_ASSERT(static_cast<bool>(obj));

            Cons* cell = static_cast<Cons*>(obj);
            extracted.push_back(cell->head.i);
            current = cell->tail;
        }

        RC_ASSERT(extracted == values);
    });
});

/// Checks the low bit of the head's slot kind: 1 for a raw Int and 0 for a boxed one.
Testing::TestCase testUnboxedFlagSetCorrectly("Unboxed flag set correctly for cons", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        i64 value = *rc::gen::arbitrary<i64>();

        HPointer unboxedPtr = cons(unboxedInt(value), listNil(), false);
        void* unboxedObj = alloc.resolve(unboxedPtr);
        Cons* unboxedCell = static_cast<Cons*>(unboxedObj);
        RC_ASSERT((unboxedCell->header.unboxed & 1) == 1);

        HPointer boxedInt = allocInt(value);
        HPointer boxedPtr = cons(boxed(boxedInt), listNil(), true);
        void* boxedObj = alloc.resolve(boxedPtr);
        Cons* boxedCell = static_cast<Cons*>(boxedObj);
        RC_ASSERT((boxedCell->header.unboxed & 1) == 0);
    });
});

// ============================================================================
// Tuple Allocation Tests
// ============================================================================

/// Checks the tag, both fields and the kind mask of a pair of raw Ints.
Testing::TestCase testTuple2PreservesValues("tuple2 preserves values", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        i64 a = *rc::gen::arbitrary<i64>();
        i64 b = *rc::gen::arbitrary<i64>();

        HPointer ptr = tuple2(unboxedInt(a), unboxedInt(b), 0x5);

        void* obj = alloc.resolve(ptr);
        RC_ASSERT(static_cast<bool>(obj));

        Tuple2* tuple = static_cast<Tuple2*>(obj);
        RC_ASSERT(tuple->header.tag == Tag_Tuple2);
        RC_ASSERT(tuple->a.i == a);
        RC_ASSERT(tuple->b.i == b);
        RC_ASSERT(tuple->header.unboxed == 5);
    });
});

/// Checks the tag, the three fields and the kind mask of a triple of raw Ints.
Testing::TestCase testTuple3PreservesValues("tuple3 preserves values", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        i64 a = *rc::gen::arbitrary<i64>();
        i64 b = *rc::gen::arbitrary<i64>();
        i64 c = *rc::gen::arbitrary<i64>();

        HPointer ptr = tuple3(unboxedInt(a), unboxedInt(b), unboxedInt(c), 0x15);

        void* obj = alloc.resolve(ptr);
        Tuple3* tuple = static_cast<Tuple3*>(obj);

        RC_ASSERT(tuple->header.tag == Tag_Tuple3);
        RC_ASSERT(tuple->a.i == a);
        RC_ASSERT(tuple->b.i == b);
        RC_ASSERT(tuple->c.i == c);
        RC_ASSERT(tuple->header.unboxed == 0x15);
    });
});

// ============================================================================
// Array Allocation Tests
// ============================================================================

/// Checks that a new array has the capacity asked for, 1 to 63, and length 0.
Testing::TestCase testAllocArrayCapacity("allocArray creates correct capacity", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        size_t capacity = *rc::gen::inRange<size_t>(1, 64);
        HPointer ptr = allocArray(capacity);

        void* obj = alloc.resolve(ptr);
        RC_ASSERT(static_cast<bool>(obj));
        RC_ASSERT(arrayCapacity(obj) == capacity);
        RC_ASSERT(arrayLength(obj) == 0);
    });
});

/// Checks that pushes of raw Ints succeed while there is room, and that the length is then the number pushed. The
/// array is never filled.
Testing::TestCase testArrayPushIncrementsLength("arrayPush increments length", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        size_t capacity = *rc::gen::inRange<size_t>(5, 20);
        size_t pushCount = *rc::gen::inRange<size_t>(1, capacity);

        HPointer ptr = allocArray(capacity);
        void* obj = alloc.resolve(ptr);

        for (size_t i = 0; i < pushCount; ++i) {
            bool success = arrayPush(obj, unboxedInt(static_cast<i64>(i)), false);
            RC_ASSERT(success);
        }

        RC_ASSERT(arrayLength(obj) == pushCount);
    });
});

/// Checks that `arrayPush` returns false for a full array and leaves its length alone.
Testing::TestCase testArrayPushRespectsCapacity("arrayPush respects capacity", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        size_t capacity = *rc::gen::inRange<size_t>(1, 10);
        HPointer ptr = allocArray(capacity);
        void* obj = alloc.resolve(ptr);

        for (size_t i = 0; i < capacity; ++i) {
            RC_ASSERT(arrayPush(obj, unboxedInt(static_cast<i64>(i)), false));
        }

        RC_ASSERT(!arrayPush(obj, unboxedInt(999), false));
        RC_ASSERT(arrayLength(obj) == capacity);
    });
});

/// Checks the length and the elements of the array that `arrayFromInts` makes from 1 to 29 Ints, and that it is marked
/// as raw.
Testing::TestCase testArrayFromIntsRoundtrip("arrayFromInts roundtrip", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        size_t len = *rc::gen::inRange<size_t>(1, 30);
        std::vector<i64> values;
        for (size_t i = 0; i < len; ++i) {
            values.push_back(*rc::gen::inRange<i64>(-1000, 1000));
        }

        HPointer ptr = arrayFromInts(values);
        void* obj = alloc.resolve(ptr);

        RC_ASSERT(arrayLength(obj) == len);
        RC_ASSERT(arrayIsUnboxed(obj));

        for (size_t i = 0; i < len; ++i) {
            RC_ASSERT(arrayGet(obj, i).i == values[i]);
        }
    });
});

/// Checks that `arrayFromPointers` makes an array marked as boxed, whose 1 to 19 elements refer to the boxed Ints
/// given, in order.
Testing::TestCase testCreateBoxedArrayRoundtrip("createBoxedArray roundtrip", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        size_t len = *rc::gen::inRange<size_t>(1, 20);
        std::vector<i64> values;
        std::vector<HPointer> ptrs;
        for (size_t i = 0; i < len; ++i) {
            i64 v = *rc::gen::inRange<i64>(-1000, 1000);
            values.push_back(v);
            ptrs.push_back(allocInt(v));
        }

        HPointer arr = arrayFromPointers(ptrs);
        void* obj = alloc.resolve(arr);

        RC_ASSERT(arrayLength(obj) == len);
        RC_ASSERT(!arrayIsUnboxed(obj));

        for (size_t i = 0; i < len; ++i) {
            HPointer elem = arrayGet(obj, i).p;
            void* elemObj = alloc.resolve(elem);
            ElmInt* intVal = static_cast<ElmInt*>(elemObj);
            RC_ASSERT(intVal->value == values[i]);
        }
    });
});

/// Checks that filling an array with boxed values leaves it marked as boxed and full. The elements are not read back.
Testing::TestCase testBoxedArrayPush("boxedArrayPush keeps unboxed flag 0", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        size_t capacity = *rc::gen::inRange<size_t>(3, 10);
        HPointer arr = allocArray(capacity);
        void* obj = alloc.resolve(arr);

        for (size_t i = 0; i < capacity; ++i) {
            HPointer val = allocInt(static_cast<i64>(i * 100));
            obj = alloc.resolve(arr);
            RC_ASSERT(arrayPush(obj, boxed(val), true));
        }

        obj = alloc.resolve(arr);
        RC_ASSERT(!arrayIsUnboxed(obj));
        RC_ASSERT(arrayLength(obj) == capacity);
    });
});

/// Checks the slot kind in the header itself: 0 for an array of boxed values and 1 for one of raw Ints. The arrays are
/// the same in every case.
Testing::TestCase testArrayUnboxedFlagInHeader("array unboxed flag stored in header", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        std::vector<HPointer> ptrs = {allocInt(1), allocInt(2)};
        HPointer boxedArr = arrayFromPointers(ptrs);
        ElmArray* ba = static_cast<ElmArray*>(alloc.resolve(boxedArr));
        RC_ASSERT(ba->header.unboxed == 0);

        std::vector<i64> ints = {10, 20, 30};
        HPointer unboxedArr = arrayFromInts(ints);
        ElmArray* ua = static_cast<ElmArray*>(alloc.resolve(unboxedArr));
        RC_ASSERT(ua->header.unboxed == 1);
    });
});

// ============================================================================
// ByteBuffer Allocation Tests
// ============================================================================

/// Checks the length and each byte of a Bytes value made from 1 to 99 generated bytes.
Testing::TestCase testAllocByteBufferPreservesData("allocByteBuffer preserves data", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        size_t len = *rc::gen::inRange<size_t>(1, 100);
        std::vector<u8> data;
        for (size_t i = 0; i < len; ++i) {
            data.push_back(*rc::gen::arbitrary<u8>());
        }

        HPointer ptr = allocByteBuffer(data.data(), data.size());
        void* obj = alloc.resolve(ptr);

        RC_ASSERT(byteBufferLength(obj) == len);

        const u8* bufData = byteBufferData(obj);
        for (size_t i = 0; i < len; ++i) {
            RC_ASSERT(bufData[i] == data[i]);
        }
    });
});

/// Checks the length of a Bytes value made by `allocByteBufferZero`, 1 to 99, and that each byte is 0.
Testing::TestCase testAllocByteBufferZeroIsZeroed("allocByteBufferZero is zeroed", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        size_t len = *rc::gen::inRange<size_t>(1, 100);
        HPointer ptr = allocByteBufferZero(len);
        void* obj = alloc.resolve(ptr);

        RC_ASSERT(byteBufferLength(obj) == len);

        const u8* data = byteBufferData(obj);
        for (size_t i = 0; i < len; ++i) {
            RC_ASSERT(data[i] == 0);
        }
    });
});

// ============================================================================
// Custom Type Allocation Tests
// ============================================================================

/// Checks that `just` makes a `Custom` with one field that holds the raw Int given. The constructor index and the slot
/// kind of the field are not checked.
Testing::TestCase testJustPreservesValue("just preserves value", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        i64 value = *rc::gen::arbitrary<i64>();
        HPointer ptr = just(unboxedInt(value), false);

        void* obj = alloc.resolve(ptr);
        RC_ASSERT(static_cast<bool>(obj));

        Custom* custom = static_cast<Custom*>(obj);
        RC_ASSERT(custom->header.tag == Tag_Custom);
        RC_ASSERT(custom->header.size == 1);
        RC_ASSERT(custom->values[0].i == value);
    });
});

// ============================================================================
// Type Checking Tests
// ============================================================================

/// Checks `getTag` on a boxed Int, a String and a list cell, and that `isString` and `isCons` accept the last two. No
/// test here gives either predicate an object that it should reject.
Testing::UnitTest testGetTagReturnsCorrectTag("getTag returns correct tag", []() {
    auto& alloc = initAllocator();

    HPointer intPtr = allocInt(42);
    void* intObj = alloc.resolve(intPtr);
    TEST_ASSERT(getTag(intObj) == Tag_Int);

    HPointer strPtr = allocString(u"hello");
    void* strObj = alloc.resolve(strPtr);
    TEST_ASSERT(getTag(strObj) == Tag_String);
    TEST_ASSERT(isString(strObj));

    HPointer consPtr = cons(unboxedInt(1), listNil(), false);
    void* consObj = alloc.resolve(consPtr);
    TEST_ASSERT(getTag(consObj) == Tag_Cons);
    TEST_ASSERT(isCons(consObj));
});

// ============================================================================
// GC Survival Tests
// ============================================================================

/// Checks the length and each unit of a rooted String of 1 to 49 letters after a minor collection.
Testing::TestCase testAllocatedStringSurvivesMinorGC("Allocated string survives minor GC", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        size_t len = *rc::gen::inRange<size_t>(1, 50);
        std::u16string str;
        for (size_t i = 0; i < len; ++i) {
            str.push_back(static_cast<char16_t>(*rc::gen::inRange<int>(65, 90)));
        }

        HPointer ptr = allocString(str);

        alloc.getRootSet().addRoot(&ptr);

        alloc.minorGC();

        void* obj = alloc.resolve(ptr);
        RC_ASSERT(static_cast<bool>(obj));
        RC_ASSERT(stringLength(obj) == len);

        const u16* data = stringData(obj);
        for (size_t i = 0; i < len; ++i) {
            RC_ASSERT(data[i] == static_cast<u16>(str[i]));
        }

        alloc.getRootSet().removeRoot(&ptr);
    });
});

/// Checks that a rooted list of 1 to 19 raw Ints holds the same Ints in order after a minor collection. Like
/// `testListFromIntsRoundtrip`, it reads each node as a `Cons`.
Testing::TestCase testAllocatedListSurvivesMinorGC("Allocated list survives minor GC", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        size_t len = *rc::gen::inRange<size_t>(1, 20);
        std::vector<i64> values;
        for (size_t i = 0; i < len; ++i) {
            values.push_back(*rc::gen::inRange<i64>(-100, 100));
        }

        HPointer list = listFromInts(values);
        alloc.getRootSet().addRoot(&list);

        alloc.minorGC();

        std::vector<i64> extracted;
        HPointer current = list;
        while (!isNil(current)) {
            void* obj = alloc.resolve(current);
            RC_ASSERT(static_cast<bool>(obj));
            Cons* cell = static_cast<Cons*>(obj);
            extracted.push_back(cell->head.i);
            current = cell->tail;
        }

        RC_ASSERT(extracted == values);

        alloc.getRootSet().removeRoot(&list);
    });
});

/// Checks the length and the elements of a rooted array of 1 to 29 raw Ints after a minor collection.
Testing::TestCase testAllocatedArraySurvivesMinorGC("Allocated array survives minor GC", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        size_t len = *rc::gen::inRange<size_t>(1, 30);
        std::vector<i64> values;
        for (size_t i = 0; i < len; ++i) {
            values.push_back(*rc::gen::inRange<i64>(-100, 100));
        }

        HPointer ptr = arrayFromInts(values);
        alloc.getRootSet().addRoot(&ptr);

        alloc.minorGC();

        void* obj = alloc.resolve(ptr);
        RC_ASSERT(static_cast<bool>(obj));
        RC_ASSERT(arrayLength(obj) == len);

        for (size_t i = 0; i < len; ++i) {
            RC_ASSERT(arrayGet(obj, i).i == values[i]);
        }

        alloc.getRootSet().removeRoot(&ptr);
    });
});

/// Checks a rooted array of 2 to 14 boxed Ints after a minor collection: its length, that it is still marked as boxed,
/// and the Int that each element refers to.
Testing::TestCase testBoxedArraySurvivesMinorGC("Boxed array survives minor GC", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        size_t len = *rc::gen::inRange<size_t>(2, 15);
        std::vector<i64> values;
        for (size_t i = 0; i < len; ++i) {
            values.push_back(*rc::gen::inRange<i64>(-500, 500));
        }

        std::vector<HPointer> ptrs;
        for (size_t i = 0; i < len; ++i) {
            ptrs.push_back(allocInt(values[i]));
        }
        HPointer arr = arrayFromPointers(ptrs);
        alloc.getRootSet().addRoot(&arr);

        alloc.minorGC();

        void* obj = alloc.resolve(arr);
        RC_ASSERT(static_cast<bool>(obj));
        RC_ASSERT(arrayLength(obj) == len);
        RC_ASSERT(!arrayIsUnboxed(obj));

        for (size_t i = 0; i < len; ++i) {
            HPointer elem = arrayGet(obj, i).p;
            void* elemObj = alloc.resolve(elem);
            RC_ASSERT(static_cast<bool>(elemObj));
            ElmInt* intVal = static_cast<ElmInt*>(elemObj);
            RC_ASSERT(intVal->value == values[i]);
        }

        alloc.getRootSet().removeRoot(&arr);
    });
});

/// Checks that each element of a rooted array of 3 to 19 boxed Ints still leads to an Int with its own value after a
/// minor collection. The Ints are not rooted themselves, and each is different, so an element that came to refer to
/// another's object would be noticed. In an ordinary build, an element that the collector had not followed would by
/// default still read back right.
Testing::TestCase testBoxedArrayElementsTracedByGC("Boxed array elements all traced by GC", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        size_t len = *rc::gen::inRange<size_t>(3, 20);
        std::vector<i64> values;
        std::vector<HPointer> ptrs;
        for (size_t i = 0; i < len; ++i) {
            i64 v = static_cast<i64>(i * 1000 + 7);
            values.push_back(v);
            ptrs.push_back(allocInt(v));
        }
        HPointer arr = arrayFromPointers(ptrs);

        // The Ints are deliberately not rooted.
        alloc.getRootSet().addRoot(&arr);

        alloc.minorGC();

        void* obj = alloc.resolve(arr);
        RC_ASSERT(static_cast<bool>(obj));
        RC_ASSERT(arrayLength(obj) == len);

        for (size_t i = 0; i < len; ++i) {
            HPointer elem = arrayGet(obj, i).p;
            void* elemObj = alloc.resolve(elem);
            RC_ASSERT(static_cast<bool>(elemObj));
            ElmInt* intVal = static_cast<ElmInt*>(elemObj);
            RC_ASSERT(intVal->value == values[i]);
        }

        alloc.getRootSet().removeRoot(&arr);
    });
});

/// Checks that a rooted array of 2 to 29 raw Ints is still marked as raw, and has the same length and elements, after a
/// minor collection.
///
/// In an ordinary build this would not show that the collector had taken an element for a reference. The Ints lie
/// between -100000 and 99999, and a minor collection leaves a word alone if it is not an address in the heap.
Testing::TestCase testUnboxedArrayElementsNotTracedByGC("Unboxed array elements not traced as pointers", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        size_t len = *rc::gen::inRange<size_t>(2, 30);
        std::vector<i64> values;
        for (size_t i = 0; i < len; ++i) {
            values.push_back(*rc::gen::inRange<i64>(-100000, 100000));
        }
        HPointer arr = arrayFromInts(values);
        alloc.getRootSet().addRoot(&arr);

        alloc.minorGC();

        void* obj = alloc.resolve(arr);
        RC_ASSERT(static_cast<bool>(obj));
        RC_ASSERT(arrayIsUnboxed(obj));
        RC_ASSERT(arrayLength(obj) == len);

        for (size_t i = 0; i < len; ++i) {
            RC_ASSERT(arrayGet(obj, i).i == values[i]);
        }

        alloc.getRootSet().removeRoot(&arr);
    });
});

/// Checks that a minor collection leaves the slot kind in the header at 0 for an array of boxed values and at 1 for one
/// of raw Ints. The elements are not checked.
Testing::TestCase testArrayUnboxedFlagPreservedAcrossGC("Array unboxed flag preserved across GC", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        std::vector<HPointer> bPtrs = {allocInt(1), allocInt(2)};
        HPointer boxedArr = arrayFromPointers(bPtrs);

        std::vector<i64> uInts = {10, 20, 30};
        HPointer unboxedArr = arrayFromInts(uInts);

        alloc.getRootSet().addRoot(&boxedArr);
        alloc.getRootSet().addRoot(&unboxedArr);

        alloc.minorGC();

        ElmArray* ba = static_cast<ElmArray*>(alloc.resolve(boxedArr));
        RC_ASSERT(ba->header.unboxed == 0);

        ElmArray* ua = static_cast<ElmArray*>(alloc.resolve(unboxedArr));
        RC_ASSERT(ua->header.unboxed == 1);

        alloc.getRootSet().removeRoot(&boxedArr);
        alloc.getRootSet().removeRoot(&unboxedArr);
    });
});

/// Checks that a rooted array of capacity 0 still has length 0 after a minor collection.
Testing::TestCase testEmptyArraySurvivesGC("Empty array survives GC", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        HPointer arr = allocArray(0);
        alloc.getRootSet().addRoot(&arr);

        alloc.minorGC();

        void* obj = alloc.resolve(arr);
        RC_ASSERT(static_cast<bool>(obj));
        RC_ASSERT(arrayLength(obj) == 0);

        alloc.getRootSet().removeRoot(&arr);
    });
});

/// Checks the length and every element of a rooted array of 100 to 149 boxed Ints after a minor collection. At about
/// 1 KiB, the array is far below the size at which an object is allocated as a large one.
Testing::TestCase testLargeBoxedArraySurvivesGC("Large boxed array (100+ elements) survives GC", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        size_t len = *rc::gen::inRange<size_t>(100, 150);
        std::vector<i64> values;
        std::vector<HPointer> ptrs;
        for (size_t i = 0; i < len; ++i) {
            i64 v = static_cast<i64>(i);
            values.push_back(v);
            ptrs.push_back(allocInt(v));
        }
        HPointer arr = arrayFromPointers(ptrs);
        alloc.getRootSet().addRoot(&arr);

        alloc.minorGC();

        void* obj = alloc.resolve(arr);
        RC_ASSERT(static_cast<bool>(obj));
        RC_ASSERT(arrayLength(obj) == len);

        for (size_t i = 0; i < len; ++i) {
            HPointer elem = arrayGet(obj, i).p;
            void* elemObj = alloc.resolve(elem);
            RC_ASSERT(static_cast<bool>(elemObj));
            ElmInt* intVal = static_cast<ElmInt*>(elemObj);
            RC_ASSERT(intVal->value == values[i]);
        }

        alloc.getRootSet().removeRoot(&arr);
    });
});

/// Checks the length and each byte of a rooted Bytes value of 1 to 99 bytes after a minor collection.
Testing::TestCase testAllocatedByteBufferSurvivesMinorGC("Allocated ByteBuffer survives minor GC", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        size_t len = *rc::gen::inRange<size_t>(1, 100);
        std::vector<u8> data;
        for (size_t i = 0; i < len; ++i) {
            data.push_back(*rc::gen::arbitrary<u8>());
        }

        HPointer ptr = allocByteBuffer(data.data(), data.size());
        alloc.getRootSet().addRoot(&ptr);

        alloc.minorGC();

        void* obj = alloc.resolve(ptr);
        RC_ASSERT(static_cast<bool>(obj));
        RC_ASSERT(byteBufferLength(obj) == len);

        const u8* bufData = byteBufferData(obj);
        for (size_t i = 0; i < len; ++i) {
            RC_ASSERT(bufData[i] == data[i]);
        }

        alloc.getRootSet().removeRoot(&ptr);
    });
});

/// Checks that a String of 4 units, reachable only through a rooted pair, still has its length after two minor
/// collections. The pair also refers to a list, but no assertion here tests that the list survives: `resolve` never
/// returns null, so the one on its result cannot fail.
Testing::TestCase testMixedStructuresSurviveGC("Mixed structures survive GC", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        std::u16string str = u"test";
        HPointer strPtr = allocString(str);

        std::vector<i64> listVals = {1, 2, 3};
        HPointer listPtr = listFromInts(listVals);

        HPointer tuple = tuple2(boxed(strPtr), boxed(listPtr), 0);

        alloc.getRootSet().addRoot(&tuple);

        alloc.minorGC();
        alloc.minorGC();

        void* tupleObj = alloc.resolve(tuple);
        RC_ASSERT(static_cast<bool>(tupleObj));

        Tuple2* t = static_cast<Tuple2*>(tupleObj);

        void* strObj = alloc.resolve(t->a.p);
        RC_ASSERT(static_cast<bool>(strObj));
        RC_ASSERT(stringLength(strObj) == 4);

        void* listObj = alloc.resolve(t->b.p);
        RC_ASSERT(static_cast<bool>(listObj));

        alloc.getRootSet().removeRoot(&tuple);
    });
});

// ============================================================================
// ElmFloat GC Survival
// ============================================================================

/// Checks the tag and the value of a rooted boxed Float after a minor collection, for a finite Float.
Testing::TestCase testAllocatedFloatSurvivesMinorGC("Allocated float survives minor GC", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        f64 value = *rc::gen::suchThat<f64>([](f64 v) { return std::isfinite(v); });
        HPointer ptr = allocFloat(value);
        alloc.getRootSet().addRoot(&ptr);

        alloc.minorGC();

        void* obj = alloc.resolve(ptr);
        RC_ASSERT(static_cast<bool>(obj));
        ElmFloat* f = static_cast<ElmFloat*>(obj);
        RC_ASSERT(f->header.tag == Tag_Float);
        RC_ASSERT(f->value == value);

        alloc.getRootSet().removeRoot(&ptr);
    });
});

// ============================================================================
// ElmChar GC Survival
// ============================================================================

/// Checks the tag and the value of a rooted boxed Char after a minor collection.
Testing::TestCase testAllocatedCharSurvivesMinorGC("Allocated char survives minor GC", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        u32 value = *rc::gen::inRange<u32>(0, 0x110000);
        HPointer ptr = allocChar(value);
        alloc.getRootSet().addRoot(&ptr);

        alloc.minorGC();

        void* obj = alloc.resolve(ptr);
        RC_ASSERT(static_cast<bool>(obj));
        ElmChar* c = static_cast<ElmChar*>(obj);
        RC_ASSERT(c->header.tag == Tag_Char);
        RC_ASSERT(c->value == value);

        alloc.getRootSet().removeRoot(&ptr);
    });
});

// ============================================================================
// Tuple3 GC Survival and Tracing
// ============================================================================

/// Checks the values of the three boxed Ints that a rooted triple refers to, and that its kind mask is still 0, after a
/// minor collection.
Testing::TestCase testTuple3BoxedSurvivesMinorGC("Tuple3 boxed children survive minor GC", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        i64 va = *rc::gen::inRange<i64>(-1000, 1000);
        i64 vb = *rc::gen::inRange<i64>(-1000, 1000);
        i64 vc = *rc::gen::inRange<i64>(-1000, 1000);

        HPointer ia = allocInt(va);
        HPointer ib = allocInt(vb);
        HPointer ic = allocInt(vc);

        HPointer t = tuple3(boxed(ia), boxed(ib), boxed(ic), 0);
        alloc.getRootSet().addRoot(&t);

        alloc.minorGC();

        Tuple3* tp = static_cast<Tuple3*>(alloc.resolve(t));
        RC_ASSERT(static_cast<bool>(tp));
        RC_ASSERT(tp->header.unboxed == 0);

        ElmInt* ra = static_cast<ElmInt*>(alloc.resolve(tp->a.p));
        ElmInt* rb = static_cast<ElmInt*>(alloc.resolve(tp->b.p));
        ElmInt* rc2 = static_cast<ElmInt*>(alloc.resolve(tp->c.p));
        RC_ASSERT(ra->value == va);
        RC_ASSERT(rb->value == vb);
        RC_ASSERT(rc2->value == vc);

        alloc.getRootSet().removeRoot(&t);
    });
});

/// Checks the three raw Ints and the kind mask of a rooted triple after a minor collection.
Testing::TestCase testTuple3UnboxedSurvivesMinorGC("Tuple3 unboxed fields survive minor GC", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        i64 va = *rc::gen::inRange<i64>(-1000, 1000);
        i64 vb = *rc::gen::inRange<i64>(-1000, 1000);
        i64 vc = *rc::gen::inRange<i64>(-1000, 1000);

        HPointer t = tuple3(unboxedInt(va), unboxedInt(vb), unboxedInt(vc), 0x15);
        alloc.getRootSet().addRoot(&t);

        alloc.minorGC();

        Tuple3* tp = static_cast<Tuple3*>(alloc.resolve(t));
        RC_ASSERT(static_cast<bool>(tp));
        RC_ASSERT(tp->header.unboxed == 0x15);
        RC_ASSERT(tp->a.i == va);
        RC_ASSERT(tp->b.i == vb);
        RC_ASSERT(tp->c.i == vc);

        alloc.getRootSet().removeRoot(&t);
    });
});

/// Checks a rooted triple of one boxed Int and two raw ones after a minor collection, and its kind mask.
Testing::TestCase testTuple3MixedSurvivesMinorGC("Tuple3 mixed boxed/unboxed survive minor GC", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        i64 va = *rc::gen::inRange<i64>(-1000, 1000);
        i64 vb = *rc::gen::inRange<i64>(-1000, 1000);
        i64 vc = *rc::gen::inRange<i64>(-1000, 1000);

        HPointer ia = allocInt(va);
        // 0x14: `a` is boxed, `b` and `c` are Ints.
        HPointer t = tuple3(boxed(ia), unboxedInt(vb), unboxedInt(vc), 0x14);
        alloc.getRootSet().addRoot(&t);

        alloc.minorGC();

        Tuple3* tp = static_cast<Tuple3*>(alloc.resolve(t));
        RC_ASSERT(static_cast<bool>(tp));
        RC_ASSERT(tp->header.unboxed == 0x14);

        ElmInt* ra = static_cast<ElmInt*>(alloc.resolve(tp->a.p));
        RC_ASSERT(ra->value == va);
        RC_ASSERT(tp->b.i == vb);
        RC_ASSERT(tp->c.i == vc);

        alloc.getRootSet().removeRoot(&t);
    });
});

// ============================================================================
// Custom GC Survival and Tracing
// ============================================================================

/// Checks a rooted `Custom` with 2 to 5 boxed Ints after a minor collection: its size, its kind mask and each field.
/// The constructor index is not checked.
Testing::TestCase testCustomBoxedFieldsSurviveMinorGC("Custom boxed fields survive minor GC", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        size_t n = *rc::gen::inRange<size_t>(2, 6);
        std::vector<i64> vals;
        std::vector<Unboxable> fields;
        for (size_t i = 0; i < n; ++i) {
            i64 v = *rc::gen::inRange<i64>(-1000, 1000);
            vals.push_back(v);
            fields.push_back(boxed(allocInt(v)));
        }

        HPointer c = custom(0, fields, 0);
        alloc.getRootSet().addRoot(&c);

        alloc.minorGC();

        Custom* cp = static_cast<Custom*>(alloc.resolve(c));
        RC_ASSERT(static_cast<bool>(cp));
        RC_ASSERT(cp->header.size == static_cast<u32>(n));
        RC_ASSERT(cp->unboxed == 0);

        for (size_t i = 0; i < n; ++i) {
            ElmInt* ei = static_cast<ElmInt*>(alloc.resolve(cp->values[i].p));
            RC_ASSERT(static_cast<bool>(ei));
            RC_ASSERT(ei->value == vals[i]);
        }

        alloc.getRootSet().removeRoot(&c);
    });
});

/// Checks the kind mask and each field of a rooted `Custom` with 1 to 5 raw Ints after a minor collection.
Testing::TestCase testCustomUnboxedFieldsSurviveMinorGC("Custom unboxed fields survive minor GC", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        size_t n = *rc::gen::inRange<size_t>(1, 6);
        std::vector<i64> vals;
        std::vector<Unboxable> fields;
        u64 mask = 0;
        for (size_t i = 0; i < n; ++i) {
            i64 v = *rc::gen::inRange<i64>(-100000, 100000);
            vals.push_back(v);
            fields.push_back(unboxedInt(v));
            mask |= (1ULL << (2 * i));
        }

        HPointer c = custom(0, fields, mask);
        alloc.getRootSet().addRoot(&c);

        alloc.minorGC();

        Custom* cp = static_cast<Custom*>(alloc.resolve(c));
        RC_ASSERT(static_cast<bool>(cp));
        RC_ASSERT(cp->unboxed == mask);

        for (size_t i = 0; i < n; ++i) {
            RC_ASSERT(cp->values[i].i == vals[i]);
        }

        alloc.getRootSet().removeRoot(&c);
    });
});

/// Checks a rooted `Custom` after a minor collection, and its kind mask. Fields 0 and 2 are boxed Ints, and fields 1
/// and 3 raw ones.
Testing::TestCase testCustomMixedFieldsSurviveMinorGC("Custom mixed boxed/unboxed fields survive minor GC", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        i64 v0 = *rc::gen::inRange<i64>(-1000, 1000);
        i64 v1 = *rc::gen::inRange<i64>(-100000, 100000);
        i64 v2 = *rc::gen::inRange<i64>(-1000, 1000);
        i64 v3 = *rc::gen::inRange<i64>(-100000, 100000);

        std::vector<Unboxable> fields(4);
        fields[0] = boxed(allocInt(v0));
        fields[1] = unboxedInt(v1);
        fields[2] = boxed(allocInt(v2));
        fields[3] = unboxedInt(v3);

        // 0x44: fields 1 and 3 are Ints, and the others boxed.
        HPointer c = custom(0, fields, 0x44);
        alloc.getRootSet().addRoot(&c);

        alloc.minorGC();

        Custom* cp = static_cast<Custom*>(alloc.resolve(c));
        RC_ASSERT(static_cast<bool>(cp));
        RC_ASSERT(cp->unboxed == 0x44);

        ElmInt* r0 = static_cast<ElmInt*>(alloc.resolve(cp->values[0].p));
        RC_ASSERT(r0->value == v0);
        RC_ASSERT(cp->values[1].i == v1);
        ElmInt* r2 = static_cast<ElmInt*>(alloc.resolve(cp->values[2].p));
        RC_ASSERT(r2->value == v2);
        RC_ASSERT(cp->values[3].i == v3);

        alloc.getRootSet().removeRoot(&c);
    });
});

// ============================================================================
// Record GC Survival and Tracing
// ============================================================================

/// Checks a rooted `Record` with 1 to 4 boxed Ints after a minor collection: its size, its kind mask and each field.
Testing::TestCase testRecordBoxedFieldsSurviveMinorGC("Record boxed fields survive minor GC", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        size_t n = *rc::gen::inRange<size_t>(1, 5);
        std::vector<i64> vals;
        std::vector<Unboxable> fields;
        for (size_t i = 0; i < n; ++i) {
            i64 v = *rc::gen::inRange<i64>(-1000, 1000);
            vals.push_back(v);
            fields.push_back(boxed(allocInt(v)));
        }

        HPointer r = record(fields, 0);
        alloc.getRootSet().addRoot(&r);

        alloc.minorGC();

        Record* rp = static_cast<Record*>(alloc.resolve(r));
        RC_ASSERT(static_cast<bool>(rp));
        RC_ASSERT(rp->header.size == static_cast<u32>(n));
        RC_ASSERT(rp->unboxed == 0);

        for (size_t i = 0; i < n; ++i) {
            ElmInt* ei = static_cast<ElmInt*>(alloc.resolve(rp->values[i].p));
            RC_ASSERT(static_cast<bool>(ei));
            RC_ASSERT(ei->value == vals[i]);
        }

        alloc.getRootSet().removeRoot(&r);
    });
});

/// Checks a rooted `Record` after a minor collection, and its kind mask. Fields 0 and 2 are boxed Ints, and fields 1
/// and 3 raw ones.
Testing::TestCase testRecordMixedFieldsSurviveMinorGC("Record mixed boxed/unboxed fields survive minor GC", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        i64 v0 = *rc::gen::inRange<i64>(-1000, 1000);
        i64 v1 = *rc::gen::inRange<i64>(-100000, 100000);
        i64 v2 = *rc::gen::inRange<i64>(-1000, 1000);
        i64 v3 = *rc::gen::inRange<i64>(-100000, 100000);

        std::vector<Unboxable> fields(4);
        fields[0] = boxed(allocInt(v0));
        fields[1] = unboxedInt(v1);
        fields[2] = boxed(allocInt(v2));
        fields[3] = unboxedInt(v3);

        // 0x44: fields 1 and 3 are Ints, and the others boxed.
        HPointer r = record(fields, 0x44);
        alloc.getRootSet().addRoot(&r);

        alloc.minorGC();

        Record* rp = static_cast<Record*>(alloc.resolve(r));
        RC_ASSERT(static_cast<bool>(rp));
        RC_ASSERT(rp->unboxed == 0x44);

        ElmInt* r0 = static_cast<ElmInt*>(alloc.resolve(rp->values[0].p));
        RC_ASSERT(r0->value == v0);
        RC_ASSERT(rp->values[1].i == v1);
        ElmInt* r2 = static_cast<ElmInt*>(alloc.resolve(rp->values[2].p));
        RC_ASSERT(r2->value == v2);
        RC_ASSERT(rp->values[3].i == v3);

        alloc.getRootSet().removeRoot(&r);
    });
});

// ============================================================================
// Closure GC Survival and Tracing
// ============================================================================

/// Checks a rooted closure with 1 to 4 boxed Ints captured, which is all its parameters, after a minor collection: the
/// count, the kind mask and each capture. The closure has a null evaluator and is never called.
Testing::TestCase testClosureBoxedCapturesSurviveMinorGC("Closure boxed captures survive minor GC", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        size_t n = *rc::gen::inRange<size_t>(1, 5);
        std::vector<i64> vals;

        HPointer cl = allocClosure(nullptr, static_cast<u32>(n));
        for (size_t i = 0; i < n; ++i) {
            i64 v = *rc::gen::inRange<i64>(-1000, 1000);
            vals.push_back(v);
            HPointer iv = allocInt(v);
            void* clObj = alloc.resolve(cl);
            closureCapture(clObj, boxed(iv), true);
        }

        alloc.getRootSet().addRoot(&cl);

        alloc.minorGC();

        Closure* cp = static_cast<Closure*>(alloc.resolve(cl));
        RC_ASSERT(static_cast<bool>(cp));
        RC_ASSERT(cp->n_values == static_cast<u32>(n));
        RC_ASSERT(cp->unboxed == 0);

        for (size_t i = 0; i < n; ++i) {
            ElmInt* ei = static_cast<ElmInt*>(alloc.resolve(cp->values[i].p));
            RC_ASSERT(static_cast<bool>(ei));
            RC_ASSERT(ei->value == vals[i]);
        }

        alloc.getRootSet().removeRoot(&cl);
    });
});

/// Checks a rooted closure that has captured one boxed Int and two raw ones, after a minor collection: the count, the
/// three slot kinds and the three values. The closure has a null evaluator and is never called.
Testing::TestCase testClosureMixedCapturesSurviveMinorGC("Closure mixed captures survive minor GC", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        i64 v0 = *rc::gen::inRange<i64>(-1000, 1000);
        i64 v1 = *rc::gen::inRange<i64>(-100000, 100000);
        i64 v2 = *rc::gen::inRange<i64>(-100000, 100000);

        HPointer cl = allocClosure(nullptr, 3);
        HPointer iv0 = allocInt(v0);

        void* clObj = alloc.resolve(cl);
        closureCapture(clObj, boxed(iv0), true);
        closureCapture(clObj, unboxedInt(v1), false);
        closureCapture(clObj, unboxedInt(v2), false);

        alloc.getRootSet().addRoot(&cl);

        alloc.minorGC();

        Closure* cp = static_cast<Closure*>(alloc.resolve(cl));
        RC_ASSERT(static_cast<bool>(cp));
        RC_ASSERT(cp->n_values == 3);
        RC_ASSERT(fieldKind(cp->unboxed, 0) == 0);
        RC_ASSERT(fieldKind(cp->unboxed, 1) == 1);
        RC_ASSERT(fieldKind(cp->unboxed, 2) == 1);
        RC_ASSERT((cp->unboxed & 0x1) == 0);

        ElmInt* r0 = static_cast<ElmInt*>(alloc.resolve(cp->values[0].p));
        RC_ASSERT(r0->value == v0);
        RC_ASSERT(cp->values[1].i == v1);
        RC_ASSERT(cp->values[2].i == v2);

        alloc.getRootSet().removeRoot(&cl);
    });
});

// ============================================================================
// Process GC Survival and Tracing
// ============================================================================

/// Checks the tag and the identifier of a rooted `Process` after a minor collection, and the boxed Ints that stand in
/// its root, stack and mailbox fields.
Testing::TestCase testProcessChildrenSurviveMinorGC("Process children survive minor GC", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        i64 vr = *rc::gen::inRange<i64>(-1000, 1000);
        i64 vs = *rc::gen::inRange<i64>(-1000, 1000);
        i64 vm = *rc::gen::inRange<i64>(-1000, 1000);

        HPointer root = allocInt(vr);
        HPointer stack = allocInt(vs);
        HPointer mailbox = allocInt(vm);

        HPointer proc = allocProcess(42, root, stack, mailbox);
        alloc.getRootSet().addRoot(&proc);

        alloc.minorGC();

        Process* pp = static_cast<Process*>(alloc.resolve(proc));
        RC_ASSERT(static_cast<bool>(pp));
        RC_ASSERT(pp->header.tag == Tag_Process);
        RC_ASSERT(pp->id == 42);

        ElmInt* rr = static_cast<ElmInt*>(alloc.resolve(pp->root));
        ElmInt* rs = static_cast<ElmInt*>(alloc.resolve(pp->stack));
        ElmInt* rm = static_cast<ElmInt*>(alloc.resolve(pp->mailbox));
        RC_ASSERT(rr->value == vr);
        RC_ASSERT(rs->value == vs);
        RC_ASSERT(rm->value == vm);

        alloc.getRootSet().removeRoot(&proc);
    });
});

// ============================================================================
// Task GC Survival and Tracing
// ============================================================================

/// Checks the tag of a rooted Task after a minor collection, and the boxed Ints that stand in its value, callback, kill
/// and task fields.
Testing::TestCase testTaskChildrenSurviveMinorGC("Task children survive minor GC", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        i64 vv = *rc::gen::inRange<i64>(-1000, 1000);
        i64 vc = *rc::gen::inRange<i64>(-1000, 1000);
        i64 vk = *rc::gen::inRange<i64>(-1000, 1000);
        i64 vt = *rc::gen::inRange<i64>(-1000, 1000);

        HPointer val = allocInt(vv);
        HPointer cb = allocInt(vc);
        HPointer kill = allocInt(vk);
        HPointer inner = allocInt(vt);

        HPointer task = allocTask(0, val, cb, kill, inner);
        alloc.getRootSet().addRoot(&task);

        alloc.minorGC();

        Task* tp = static_cast<Task*>(alloc.resolve(task));
        RC_ASSERT(static_cast<bool>(tp));
        RC_ASSERT(tp->header.tag == Tag_Task);

        ElmInt* rv = static_cast<ElmInt*>(alloc.resolve(tp->value.p));
        ElmInt* rcb = static_cast<ElmInt*>(alloc.resolve(tp->callback));
        ElmInt* rk = static_cast<ElmInt*>(alloc.resolve(tp->kill));
        ElmInt* rt = static_cast<ElmInt*>(alloc.resolve(tp->task));
        RC_ASSERT(rv->value == vv);
        RC_ASSERT(rcb->value == vc);
        RC_ASSERT(rk->value == vk);
        RC_ASSERT(rt->value == vt);

        alloc.getRootSet().removeRoot(&task);
    });
});

// ============================================================================
// DynRecord GC Survival and Tracing
// ============================================================================

/// Checks a rooted `DynRecord` with two boxed Ints after a minor collection: its tag and size, the `FieldGroup` that
/// only it refers to, and both values.
///
/// No function in HeapHelpers.hpp makes either object, so the test allocates them and writes their fields itself.
Testing::TestCase testDynRecordSurvivesMinorGC("DynRecord with fieldgroup survives minor GC", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        // `getObjectSize` works out the size of a `FieldGroup` from `header.size`, and a minor collection copies that
        // many bytes, so `header.size` must be the number of entries, like `count`.
        size_t fg_size = sizeof(FieldGroup) + 2 * sizeof(u32);
        fg_size = (fg_size + 7) & ~7;
        FieldGroup* fg = static_cast<FieldGroup*>(alloc.allocate(fg_size, Tag_FieldGroup));
        fg->header.size = 2;
        fg->count = 2;
        fg->fields[0] = 100;
        fg->fields[1] = 200;
        HPointer fgPtr = alloc.wrap(fg);

        i64 v0 = *rc::gen::inRange<i64>(-1000, 1000);
        i64 v1 = *rc::gen::inRange<i64>(-1000, 1000);
        HPointer iv0 = allocInt(v0);
        HPointer iv1 = allocInt(v1);

        size_t dr_size = sizeof(DynRecord) + 2 * sizeof(HPointer);
        dr_size = (dr_size + 7) & ~7;
        DynRecord* dr = static_cast<DynRecord*>(alloc.allocate(dr_size, Tag_DynRecord));
        dr->header.size = 2;
        dr->unboxed = 0;
        dr->fieldgroup = fgPtr;
        dr->values[0] = iv0;
        dr->values[1] = iv1;
        HPointer drPtr = alloc.wrap(dr);

        alloc.getRootSet().addRoot(&drPtr);

        alloc.minorGC();

        DynRecord* drp = static_cast<DynRecord*>(alloc.resolve(drPtr));
        RC_ASSERT(static_cast<bool>(drp));
        RC_ASSERT(drp->header.tag == Tag_DynRecord);
        RC_ASSERT(drp->header.size == 2);

        FieldGroup* fgp = static_cast<FieldGroup*>(alloc.resolve(drp->fieldgroup));
        RC_ASSERT(static_cast<bool>(fgp));
        RC_ASSERT(fgp->count == 2);
        RC_ASSERT(fgp->fields[0] == 100);
        RC_ASSERT(fgp->fields[1] == 200);

        ElmInt* r0 = static_cast<ElmInt*>(alloc.resolve(drp->values[0]));
        ElmInt* r1 = static_cast<ElmInt*>(alloc.resolve(drp->values[1]));
        RC_ASSERT(r0->value == v0);
        RC_ASSERT(r1->value == v1);

        alloc.getRootSet().removeRoot(&drPtr);
    });
});

// ============================================================================
// FieldGroup GC Survival
// ============================================================================

/// Checks the tag, the count and each identifier of a rooted `FieldGroup` of 1 to 9 entries after a minor collection.
/// The test allocates the object and writes its fields itself.
Testing::TestCase testFieldGroupSurvivesMinorGC("FieldGroup survives minor GC", []() {
        G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck([]() {
        auto& alloc = initAllocator();

        u32 count = *rc::gen::inRange<u32>(1, 10);

        // `header.size` must be the number of entries, like `count`: a minor collection works out from it how many
        // bytes to copy.
        size_t fg_size = sizeof(FieldGroup) + count * sizeof(u32);
        fg_size = (fg_size + 7) & ~7;
        FieldGroup* fg = static_cast<FieldGroup*>(alloc.allocate(fg_size, Tag_FieldGroup));
        fg->header.size = count;
        fg->count = count;
        std::vector<u32> fieldIds;
        for (u32 i = 0; i < count; ++i) {
            u32 fid = *rc::gen::inRange<u32>(0, 10000);
            fg->fields[i] = fid;
            fieldIds.push_back(fid);
        }
        HPointer fgPtr = alloc.wrap(fg);

        alloc.getRootSet().addRoot(&fgPtr);

        alloc.minorGC();

        FieldGroup* fgp = static_cast<FieldGroup*>(alloc.resolve(fgPtr));
        RC_ASSERT(static_cast<bool>(fgp));
        RC_ASSERT(fgp->header.tag == Tag_FieldGroup);
        RC_ASSERT(fgp->count == count);
        for (u32 i = 0; i < count; ++i) {
            RC_ASSERT(fgp->fields[i] == fieldIds[i]);
        }

        alloc.getRootSet().removeRoot(&fgPtr);
    });
});

// ============================================================================
// Slot Kinds of Closures and Arrays
// ============================================================================

/// Checks that a closure of 30 parameters takes a raw Int in each of its first `CLOSURE_HDR_SLOTS` slots and a boxed
/// value in each of the rest, and that `closureSlotKind` then gives 1 for the former and 0 for the latter.
///
/// `closureCapture` records kinds only in the closure's inline bitmap, which covers `CLOSURE_HDR_SLOTS` slots. A later
/// slot therefore always reads as boxed, and capturing a raw value there aborts, which is not tested here. The boxed
/// value is Nil. The captured values are not read back, and nothing is collected.
Testing::UnitTest testClosureCaptureBoxedBeyond25Allowed(
    "closureCapture of a boxed value at slot 20..29 is allowed",
    []() {
        initAllocator();

        const u32 capacity = 30;
        HPointer cl = allocClosure(nullptr, capacity);
        void* clObj = Allocator::instance().resolve(cl);

        for (u32 i = 0; i < CLOSURE_HDR_SLOTS; ++i) {
            TEST_ASSERT(closureCapture(clObj, unboxedInt(static_cast<i64>(i)), PK_Int));
        }
        for (u32 i = CLOSURE_HDR_SLOTS; i < capacity; ++i) {
            TEST_ASSERT(closureCapture(clObj, boxed(listNil()), PK_Boxed));
        }

        Closure* cp = static_cast<Closure*>(clObj);
        TEST_ASSERT(cp->n_values == capacity);
        for (u32 i = 0; i < CLOSURE_HDR_SLOTS; ++i) {
            TEST_ASSERT(closureSlotKind(cp, i) == 1);
        }
        for (u32 i = CLOSURE_HDR_SLOTS; i < capacity; ++i) {
            TEST_ASSERT(closureSlotKind(cp, i) == 0);
        }
    });

/// Checks that the first `arrayPushKind` into an array sets the slot kind of the array, for each of the kinds 1 to 3,
/// and leaves it 0 for kind 0, and that `arrayIsUnboxed` agrees. The element is not read back. For kinds 1 to 3 it is
/// the word 42, whatever the kind.
Testing::UnitTest testArrayUniformKindRoundtripsAllPrimitiveKinds(
    "arrayPushKind records correct uniform kind",
    []() {
        initAllocator();

        for (u8 kind : {u8(1), u8(2), u8(3)}) {
            HPointer arr = allocArray(1);
            void* arrObj = Allocator::instance().resolve(arr);
            Unboxable slot;
            slot.i = 42;
            arrayPushKind(arrObj, slot, kind);
            TEST_ASSERT(arrayElementKind(arrObj) == kind);
            TEST_ASSERT(arrayIsUnboxed(arrObj));
        }

        HPointer arr = allocArray(1);
        void* arrObj = Allocator::instance().resolve(arr);
        Unboxable slot;
        slot.p = listNil();
        arrayPushKind(arrObj, slot, 0);
        TEST_ASSERT(arrayElementKind(arrObj) == 0);
        TEST_ASSERT(!arrayIsUnboxed(arrObj));
    });

// ============================================================================
// Test Registration
// ============================================================================

/// Adds every test in this file to `suite`.
void registerHeapHelpersTests(Testing::TestSuite& suite) {
    // Embedded constants
    suite.add(testNilConstant);
    suite.add(testUnitConstant);
    suite.add(testBoolConstants);
    suite.add(testNothingConstant);
    suite.add(testEmptyStringConstant);
    suite.add(testEmptyRecordConstant);
    suite.add(testAllConstantsDistinct);

    // Primitive allocation
    suite.add(testAllocIntPreservesValue);
    suite.add(testAllocFloatPreservesValue);
    suite.add(testAllocCharPreservesValue);

    // Unboxable helpers
    suite.add(testUnboxedIntValue);
    suite.add(testUnboxedFloatValue);
    suite.add(testUnboxedCharValue);

    // String allocation
    suite.add(testEmptyStringReturnsConstant);
    suite.add(testStringLengthPreserved);
    suite.add(testStringDataPreserved);
    suite.add(testAllocStringFromUTF8);

    // List allocation
    suite.add(testConsCreatesValidCell);
    suite.add(testConsPreservesHeadAndTail);
    suite.add(testListFromIntsRoundtrip);
    suite.add(testUnboxedFlagSetCorrectly);

    // Tuple allocation
    suite.add(testTuple2PreservesValues);
    suite.add(testTuple3PreservesValues);

    // Array allocation
    suite.add(testAllocArrayCapacity);
    suite.add(testArrayPushIncrementsLength);
    suite.add(testArrayPushRespectsCapacity);
    suite.add(testArrayFromIntsRoundtrip);
    suite.add(testCreateBoxedArrayRoundtrip);
    suite.add(testBoxedArrayPush);
    suite.add(testArrayUnboxedFlagInHeader);

    // ByteBuffer allocation
    suite.add(testAllocByteBufferPreservesData);
    suite.add(testAllocByteBufferZeroIsZeroed);

    // Custom types
    suite.add(testJustPreservesValue);

    // Type checking
    suite.add(testGetTagReturnsCorrectTag);

    // GC survival
    suite.add(testAllocatedStringSurvivesMinorGC);
    suite.add(testAllocatedListSurvivesMinorGC);
    suite.add(testAllocatedArraySurvivesMinorGC);
    suite.add(testBoxedArraySurvivesMinorGC);
    suite.add(testBoxedArrayElementsTracedByGC);
    suite.add(testUnboxedArrayElementsNotTracedByGC);
    suite.add(testArrayUnboxedFlagPreservedAcrossGC);
    suite.add(testEmptyArraySurvivesGC);
    suite.add(testLargeBoxedArraySurvivesGC);
    suite.add(testAllocatedByteBufferSurvivesMinorGC);
    suite.add(testMixedStructuresSurviveGC);

    // Float / Char GC survival
    suite.add(testAllocatedFloatSurvivesMinorGC);
    suite.add(testAllocatedCharSurvivesMinorGC);

    // Tuple3 GC survival and tracing
    suite.add(testTuple3BoxedSurvivesMinorGC);
    suite.add(testTuple3UnboxedSurvivesMinorGC);
    suite.add(testTuple3MixedSurvivesMinorGC);

    // Custom GC survival and tracing
    suite.add(testCustomBoxedFieldsSurviveMinorGC);
    suite.add(testCustomUnboxedFieldsSurviveMinorGC);
    suite.add(testCustomMixedFieldsSurviveMinorGC);

    // Record GC survival and tracing
    suite.add(testRecordBoxedFieldsSurviveMinorGC);
    suite.add(testRecordMixedFieldsSurviveMinorGC);

    // Closure GC survival and tracing
    suite.add(testClosureBoxedCapturesSurviveMinorGC);
    suite.add(testClosureMixedCapturesSurviveMinorGC);

    // Process / Task GC survival and tracing
    suite.add(testProcessChildrenSurviveMinorGC);
    suite.add(testTaskChildrenSurviveMinorGC);

    // DynRecord / FieldGroup GC survival
    suite.add(testDynRecordSurvivesMinorGC);
    suite.add(testFieldGroupSurvivesMinorGC);

    // Slot kinds of closures and arrays
    suite.add(testClosureCaptureBoxedBeyond25Allowed);
    suite.add(testArrayUniformKindRoundtripsAllPrimitiveKinds);
}
