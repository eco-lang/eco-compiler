// Tests of the C functions in `RuntimeExports.h` that allocate objects, store fields, read tags and intern string
// literals. Compiled Elm code calls such functions by name. A wrong tag, size or field written by one of them could go
// unnoticed until something read the object.
//
// Fixture. `initAllocator` gives every property case, and each literal test, a new heap with that function's default
// configuration. The two literal tests use fixed data; the others are RapidCheck properties. The ranges given below are
// the ones the generators ask for. RapidCheck scales them down when its size parameter is below 100, and the test
// runner's default maximum is 50. A default run therefore covers about the lower half of a range, and an arbitrary
// integer has at most about half of its bits in use.
//
// The tests box Ints, Floats and Chars, which compiled programs do not do. The box allocators abort unless
// `eco_primitive_boxes_permitted` is set, as the test runner's `main` sets it for these tests, or the build turns that
// check off. Each test also opens a `G1SyntheticHeapScope`, which turns off some of the checks that `ECO_HEAP_VALIDATE`
// builds make for boxed primitives in lists and a few other kinds of object. Only `test_eco_store_field_cons` needs it.
//
// What the tests establish:
//
// - `eco_alloc_int`, `eco_alloc_float` and `eco_alloc_char` give an object with the right tag and value.
// - `eco_alloc_cons`, `eco_alloc_tuple2` and `eco_alloc_tuple3` give an object with the right tag, whose head or
//   components are the words passed in.
// - `eco_alloc_custom` sets the tag, constructor number and field count, `eco_alloc_string` the tag and length, and
//   `eco_alloc_closure_fn` the tag, value counts and evaluator descriptor.
// - `eco_allocate` sets the header tag, for three tags.
// - `eco_store_field`, `eco_store_field_i64` and `eco_store_field_f64` write a field of a Custom.
// - `eco_get_header_tag` returns the tag of nine kinds of object, and `eco_get_custom_ctor` a Custom's constructor
//   number.
// - After a minor collection, rooted objects of five kinds have their tags, and an Int, Float and Char their values. An
//   Int also has its value after repeated minor collections and a major one.
// - `eco_alloc_string_literal` returns one String for one address and another for a second address, and gives the
//   right text again after a major collection and after a heap reset.
//
// Among what is not tested: the tail of a cons cell; slots of a kind other than 0 passed to the allocators; stores into
// a cons cell, and what a store into a tuple wrote; whether a collection updates the fields of an object; the result
// kind of a closure; and the tag functions given an embedded constant.

#include "RuntimeExportsTest.hpp"
#include "../../runtime/src/allocator/RuntimeExports.h"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/Heap.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "TestHelpers.hpp"
#include "../TestSuite.hpp"
#include <rapidcheck.h>
#include <cmath>
#include <cstring>

using namespace Elm;

/// Returns the address of the heap object the word `hptr` refers to, or null if `hptr` is 0 or its `constant` field is
/// not 0. The address is good until the next collection.
///
/// `hptr` must not be the constant False, whose `constant` field is 0, so that it is passed on to `Allocator::resolve`,
/// which must not be given a constant.
static void* hptrToRaw(uint64_t hptr) {
    if (hptr == 0) return nullptr;
    HPointer hp;
    std::memcpy(&hp, &hptr, sizeof(hp));
    if (hp.constant != 0) return nullptr;
    return Allocator::instance().resolve(hp);
}

/// Returns the word of the empty list, an embedded constant.
static uint64_t nilHPtr() {
    HPointer nil = alloc::listNil();
    uint64_t result;
    std::memcpy(&result, &nil, sizeof(result));
    return result;
}

// ============================================================================
// Allocation Function Tests
// ============================================================================

/// Checks the tag and value of a boxed Int, for an arbitrary `i64`.
static void test_eco_alloc_int_stores_value() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("eco_alloc_int stores correct value", []() {
        initAllocator();
        i64 value = *rc::gen::arbitrary<i64>();

        auto hptr = eco_alloc_int(value);
        RC_ASSERT(hptr.toBits() != 0);

        void* obj = hptrToRaw(hptr.toBits());
        RC_ASSERT(static_cast<bool>(obj));

        ElmInt* elmInt = static_cast<ElmInt*>(obj);
        RC_ASSERT(elmInt->header.tag == Tag_Int);
        RC_ASSERT(elmInt->value == value);
    });
}

/// Checks the tag and value of a boxed Float, for an `int` divided by 100. Infinities and NaN are not tried.
static void test_eco_alloc_float_stores_value() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("eco_alloc_float stores correct value", []() {
        initAllocator();
        // Always finite: a NaN would fail the == below.
        double value = *rc::gen::map(rc::gen::arbitrary<int>(), [](int x) {
            return static_cast<double>(x) / 100.0;
        });

        auto hptr = eco_alloc_float(value);
        RC_ASSERT(hptr.toBits() != 0);

        void* obj = hptrToRaw(hptr.toBits());
        RC_ASSERT(static_cast<bool>(obj));

        ElmFloat* elmFloat = static_cast<ElmFloat*>(obj);
        RC_ASSERT(elmFloat->header.tag == Tag_Float);
        RC_ASSERT(elmFloat->value == value);
    });
}

/// Checks the tag and value of a boxed Char, for a code point from 0 to 0x10FFFF.
static void test_eco_alloc_char_stores_value() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("eco_alloc_char stores correct value", []() {
        initAllocator();
        // Code points above 0xFFFF are included: a Char holds 32 bits, not a UTF-16 unit.
        uint32_t value = *rc::gen::inRange<uint32_t>(0, 0x110000);

        auto hptr = eco_alloc_char(value);
        RC_ASSERT(hptr.toBits() != 0);

        void* obj = hptrToRaw(hptr.toBits());
        RC_ASSERT(static_cast<bool>(obj));

        ElmChar* elmChar = static_cast<ElmChar*>(obj);
        RC_ASSERT(elmChar->header.tag == Tag_Char);
        RC_ASSERT(elmChar->value == value);
    });
}

/// Checks the tag of a cons cell whose head and tail are both the empty list. Neither field is read back.
static void test_eco_alloc_cons_correct_tag() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("eco_alloc_cons creates object with Tag_Cons", []() {
        initAllocator();

        uint64_t nil = nilHPtr();
        auto hptr = eco_alloc_cons(nil, HPtr::fromBits(nil), 0);
        RC_ASSERT(hptr.toBits() != 0);

        void* obj = hptrToRaw(hptr.toBits());
        RC_ASSERT(static_cast<bool>(obj));

        Header* header = static_cast<Header*>(obj);
        RC_ASSERT(header->tag == Tag_Cons);
    });
}

/// Checks the tag of a 2-tuple.
static void test_eco_alloc_tuple2_correct_tag() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("eco_alloc_tuple2 creates object with Tag_Tuple2", []() {
        initAllocator();

        // The components are 0 words, which are not Elm values; only the tag is read.
        auto hptr = eco_alloc_tuple2(0, 0, 0);
        RC_ASSERT(hptr.toBits() != 0);

        void* obj = hptrToRaw(hptr.toBits());
        RC_ASSERT(static_cast<bool>(obj));

        Header* header = static_cast<Header*>(obj);
        RC_ASSERT(header->tag == Tag_Tuple2);
    });
}

/// Checks the tag of a 3-tuple.
static void test_eco_alloc_tuple3_correct_tag() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("eco_alloc_tuple3 creates object with Tag_Tuple3", []() {
        initAllocator();

        // The components are 0 words, which are not Elm values; only the tag is read.
        auto hptr = eco_alloc_tuple3(0, 0, 0, 0);
        RC_ASSERT(hptr.toBits() != 0);

        void* obj = hptrToRaw(hptr.toBits());
        RC_ASSERT(static_cast<bool>(obj));

        Header* header = static_cast<Header*>(obj);
        RC_ASSERT(header->tag == Tag_Tuple3);
    });
}

/// Checks the tag, constructor number and field count of a Custom, for constructor numbers from 0 to 99 and 1 to 9
/// fields. The fields are neither written nor read.
static void test_eco_alloc_custom_fields() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("eco_alloc_custom allocates with correct ctor and fields", []() {
        initAllocator();
        uint32_t ctor_tag = *rc::gen::inRange<uint32_t>(0, 100);
        // At least 1 field: a constructor without fields is an embedded constant, never a heap Custom, and
        // `eco_alloc_custom` asserts that the count is not 0.
        uint32_t field_count = *rc::gen::inRange<uint32_t>(1, 10);

        auto hptr = eco_alloc_custom(ctor_tag, field_count);
        RC_ASSERT(hptr.toBits() != 0);

        void* obj = hptrToRaw(hptr.toBits());
        RC_ASSERT(static_cast<bool>(obj));

        Custom* custom = static_cast<Custom*>(obj);
        RC_ASSERT(custom->header.tag == Tag_Custom);
        RC_ASSERT(custom->ctor == ctor_tag);
        RC_ASSERT(custom->header.size == field_count);
    });
}

/// Checks the tag and the length in the header of a String of 1 to 999 UTF-16 units. The units are not written.
static void test_eco_alloc_string_length() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("eco_alloc_string sets header.size to length", []() {
        initAllocator();
        uint32_t length = *rc::gen::inRange<uint32_t>(1, 1000);

        auto hptr = eco_alloc_string(length);
        RC_ASSERT(hptr.toBits() != 0);

        void* obj = hptrToRaw(hptr.toBits());
        RC_ASSERT(static_cast<bool>(obj));

        ElmString* str = static_cast<ElmString*>(obj);
        RC_ASSERT(str->header.tag == Tag_String);
        RC_ASSERT(str->header.size == length);
    });
}

/// Checks a closure made by `eco_alloc_closure_fn` with room for 0 to 9 captured values: its tag, that it holds no
/// value yet, its capacity, and the function and arity in its evaluator descriptor. The result kind is not checked.
static void test_eco_alloc_closure_metadata() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("eco_alloc_closure sets metadata correctly", []() {
        initAllocator();
        uint32_t num_captures = *rc::gen::inRange<uint32_t>(0, 10);

        // Not a function: the closure is never called.
        void* func_ptr = reinterpret_cast<void*>(0x12345678);

        auto hptr = eco_alloc_closure_fn(func_ptr, num_captures, /*result_kind=*/0);
        RC_ASSERT(hptr.toBits() != 0);

        void* obj = hptrToRaw(hptr.toBits());
        RC_ASSERT(static_cast<bool>(obj));

        Closure* closure = static_cast<Closure*>(obj);
        RC_ASSERT(closure->header.tag == Tag_Closure);
        RC_ASSERT(closure->n_values == 0);
        RC_ASSERT(closure->max_values == num_captures);
        // `evaluator` points to an `EvaluatorDesc`, not to code. `eco_alloc_closure_fn` interns one descriptor for each
        // function, arity and result kind, so a wrong descriptor could come from a wrong match.
        RC_ASSERT(closure->evaluator != nullptr);
        RC_ASSERT(reinterpret_cast<uintptr_t>(closure->evaluator->generic) ==
                  reinterpret_cast<uintptr_t>(func_ptr));
        RC_ASSERT(static_cast<uint32_t>(closure->evaluator->stage_arity) ==
                  num_captures);
    });
}

/// Checks the header tag `eco_allocate` writes for `Tag_Int`, `Tag_Float` and `Tag_Cons`. The rest of each object is
/// not written.
static void test_eco_allocate_generic() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("eco_allocate works with various tags", []() {
        initAllocator();

        auto intHptr = eco_allocate(sizeof(ElmInt), Tag_Int);
        RC_ASSERT(intHptr.toBits() != 0);
        void* intObj = hptrToRaw(intHptr.toBits());
        RC_ASSERT(static_cast<bool>(intObj));
        RC_ASSERT(static_cast<Header*>(intObj)->tag == Tag_Int);

        auto floatHptr = eco_allocate(sizeof(ElmFloat), Tag_Float);
        RC_ASSERT(floatHptr.toBits() != 0);
        void* floatObj = hptrToRaw(floatHptr.toBits());
        RC_ASSERT(static_cast<bool>(floatObj));
        RC_ASSERT(static_cast<Header*>(floatObj)->tag == Tag_Float);

        auto consHptr = eco_allocate(sizeof(Cons), Tag_Cons);
        RC_ASSERT(consHptr.toBits() != 0);
        void* consObj = hptrToRaw(consHptr.toBits());
        RC_ASSERT(static_cast<bool>(consObj));
        RC_ASSERT(static_cast<Header*>(consObj)->tag == Tag_Cons);
    });
}

// ============================================================================
// Field Store Function Tests
// ============================================================================

/// Checks that `eco_store_field` writes the word of a boxed Int into the chosen field of a Custom of 1 to 4 fields. The
/// other fields are not checked.
static void test_eco_store_field_custom() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("eco_store_field stores values in Custom object fields", []() {
        initAllocator();
        uint32_t field_count = *rc::gen::inRange<uint32_t>(1, 5);
        uint32_t index = *rc::gen::inRange<uint32_t>(0, field_count);

        // `eco_store_field` takes a heap word, which `ECO_HEAP_VALIDATE` builds check, so the value is a real object.
        i64 inner_val = *rc::gen::arbitrary<i64>();
        auto value_hptr = eco_alloc_int(inner_val);
        RC_ASSERT(value_hptr.toBits() != 0);

        auto hptr = eco_alloc_custom(0, field_count);
        RC_ASSERT(hptr.toBits() != 0);

        eco_store_field(hptr, index, value_hptr);

        void* obj = hptrToRaw(hptr.toBits());
        Custom* custom = static_cast<Custom*>(obj);
        RC_ASSERT(static_cast<uint64_t>(custom->values[index].i) == static_cast<i64>(value_hptr.toBits()));
    });
}

/// Checks that `eco_alloc_tuple2` puts its two arguments in the tuple's components. Despite this function's name it
/// does not call `eco_store_field`.
///
/// The components are arbitrary words in slots of kind 0, so they need not be valid heap words. The test relies on no
/// collection following them.
static void test_eco_store_field_tuple2() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("eco_alloc_tuple2 initializes values correctly", []() {
        initAllocator();
        uint64_t val_a = *rc::gen::arbitrary<uint64_t>();
        uint64_t val_b = *rc::gen::arbitrary<uint64_t>();

        auto hptr = eco_alloc_tuple2(val_a, val_b, 0);
        RC_ASSERT(hptr.toBits() != 0);

        void* obj = hptrToRaw(hptr.toBits());
        Tuple2* tuple = static_cast<Tuple2*>(obj);
        RC_ASSERT(static_cast<uint64_t>(tuple->a.i) == static_cast<i64>(val_a));
        RC_ASSERT(static_cast<uint64_t>(tuple->b.i) == static_cast<i64>(val_b));
    });
}

/// Checks that `eco_alloc_tuple3` puts its three arguments in the tuple's components, which are arbitrary words as in
/// `test_eco_store_field_tuple2`. It does not call `eco_store_field` either.
static void test_eco_store_field_tuple3() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("eco_alloc_tuple3 initializes values correctly", []() {
        initAllocator();
        uint64_t val_a = *rc::gen::arbitrary<uint64_t>();
        uint64_t val_b = *rc::gen::arbitrary<uint64_t>();
        uint64_t val_c = *rc::gen::arbitrary<uint64_t>();

        auto hptr = eco_alloc_tuple3(val_a, val_b, val_c, 0);
        RC_ASSERT(hptr.toBits() != 0);

        void* obj = hptrToRaw(hptr.toBits());
        Tuple3* tuple = static_cast<Tuple3*>(obj);
        RC_ASSERT(static_cast<uint64_t>(tuple->a.i) == static_cast<i64>(val_a));
        RC_ASSERT(static_cast<uint64_t>(tuple->b.i) == static_cast<i64>(val_b));
        RC_ASSERT(static_cast<uint64_t>(tuple->c.i) == static_cast<i64>(val_c));
    });
}

/// Checks that `eco_alloc_cons` puts its first argument in the cell's head. It does not call `eco_store_field`, and the
/// tail is not checked.
///
/// The head is an arbitrary word in a slot of kind 0. The `G1SyntheticHeapScope` is needed for that: without it, an
/// `ECO_HEAP_VALIDATE` build could read an object header at the address in the word.
static void test_eco_store_field_cons() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("eco_alloc_cons initializes head correctly", []() {
        initAllocator();
        uint64_t head_val = *rc::gen::arbitrary<uint64_t>();
        uint64_t nil = nilHPtr();

        auto hptr = eco_alloc_cons(head_val, HPtr::fromBits(nil), 0);
        RC_ASSERT(hptr.toBits() != 0);

        void* obj = hptrToRaw(hptr.toBits());
        Cons* cons = static_cast<Cons*>(obj);
        RC_ASSERT(static_cast<uint64_t>(cons->head.i) == static_cast<i64>(head_val));
    });
}

/// Checks that `eco_store_field_i64` writes an arbitrary `i64` into the one field of a Custom.
static void test_eco_store_field_i64() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("eco_store_field_i64 stores int64 values correctly", []() {
        initAllocator();
        i64 value = *rc::gen::arbitrary<i64>();

        auto hptr = eco_alloc_custom(0, 1);
        RC_ASSERT(hptr.toBits() != 0);

        eco_store_field_i64(hptr, 0, value);

        void* obj = hptrToRaw(hptr.toBits());
        Custom* custom = static_cast<Custom*>(obj);
        RC_ASSERT(custom->values[0].i == value);
    });
}

/// Checks that `eco_store_field_f64` writes an `int` divided by 100 into the one field of a Custom.
static void test_eco_store_field_f64() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("eco_store_field_f64 stores double values correctly", []() {
        initAllocator();
        // Always finite: a NaN would fail the == below.
        double value = *rc::gen::map(rc::gen::arbitrary<int>(), [](int x) {
            return static_cast<double>(x) / 100.0;
        });

        auto hptr = eco_alloc_custom(0, 1);
        RC_ASSERT(hptr.toBits() != 0);

        eco_store_field_f64(hptr, 0, value);

        void* obj = hptrToRaw(hptr.toBits());
        Custom* custom = static_cast<Custom*>(obj);
        RC_ASSERT(custom->values[0].f == value);
    });
}

// ============================================================================
// Tag Extraction Tests
// ============================================================================

/// Checks the tag `eco_get_header_tag` returns for one object each of nine kinds.
///
/// The Int case is weaker than the others: `Tag_Int` is 0, which is also the result for an embedded constant.
static void test_eco_get_header_tag() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("eco_get_header_tag returns correct tag", []() {
        initAllocator();
        uint64_t nil = nilHPtr();

        auto intHptr = eco_alloc_int(42);
        RC_ASSERT(eco_get_header_tag(intHptr) == Tag_Int);

        auto floatHptr = eco_alloc_float(3.14);
        RC_ASSERT(eco_get_header_tag(floatHptr) == Tag_Float);

        auto charHptr = eco_alloc_char('A');
        RC_ASSERT(eco_get_header_tag(charHptr) == Tag_Char);

        auto consHptr = eco_alloc_cons(nil, HPtr::fromBits(nil), 0);
        RC_ASSERT(eco_get_header_tag(consHptr) == Tag_Cons);

        auto tuple2Hptr = eco_alloc_tuple2(0, 0, 0);
        RC_ASSERT(eco_get_header_tag(tuple2Hptr) == Tag_Tuple2);

        auto tuple3Hptr = eco_alloc_tuple3(0, 0, 0, 0);
        RC_ASSERT(eco_get_header_tag(tuple3Hptr) == Tag_Tuple3);

        auto customHptr = eco_alloc_custom(5, 2);
        RC_ASSERT(eco_get_header_tag(customHptr) == Tag_Custom);

        auto stringHptr = eco_alloc_string(10);
        RC_ASSERT(eco_get_header_tag(stringHptr) == Tag_String);

        auto closureHptr = eco_alloc_closure_fn(nullptr, 3, /*result_kind=*/0);
        RC_ASSERT(eco_get_header_tag(closureHptr) == Tag_Closure);
    });
}

/// Checks that `eco_get_custom_ctor` returns the constructor number a Custom was made with, from 0 to 999.
static void test_eco_get_custom_ctor() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("eco_get_custom_ctor returns correct constructor tag", []() {
        initAllocator();
        uint32_t ctor_tag = *rc::gen::inRange<uint32_t>(0, 1000);

        // 1 field, because a constructor without fields is an embedded constant, never a heap Custom.
        auto hptr = eco_alloc_custom(ctor_tag, 1);
        RC_ASSERT(hptr.toBits() != 0);

        RC_ASSERT(eco_get_custom_ctor(hptr) == ctor_tag);
    });
}

// ============================================================================
// GC Integration Tests
// ============================================================================

/// Checks that a rooted Int has its value after one minor collection. Whether it moved is not checked.
static void test_allocated_objects_survive_minor_gc() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("objects allocated via eco_alloc_* survive minor GC when rooted", []() {
        auto& alloc = initAllocator();
        i64 value = *rc::gen::arbitrary<i64>();

        auto hptr = eco_alloc_int(value);
        RC_ASSERT(hptr.toBits() != 0);

        HPointer ptr = hptr.toHPointer();

        alloc.getRootSet().addRoot(&ptr);

        alloc.minorGC();

        void* resolved = alloc.resolve(ptr);
        RC_ASSERT(static_cast<bool>(resolved));

        ElmInt* elmInt = static_cast<ElmInt*>(resolved);
        RC_ASSERT(elmInt->value == value);

        alloc.getRootSet().removeRoot(&ptr);
    });
}

/// Checks that a rooted Int has its value after the minor collections of `promoteToOldGen` and then a major collection.
/// That it reached the old generation is not checked.
static void test_allocated_objects_survive_major_gc() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("objects survive major GC when rooted", []() {
        auto& alloc = initAllocator();
        i64 value = *rc::gen::arbitrary<i64>();

        auto hptr = eco_alloc_int(value);
        RC_ASSERT(hptr.toBits() != 0);

        HPointer ptr = hptr.toHPointer();
        alloc.getRootSet().addRoot(&ptr);

        promoteToOldGen(alloc);

        alloc.majorGC();

        void* resolved = alloc.resolve(ptr);
        RC_ASSERT(static_cast<bool>(resolved));

        ElmInt* elmInt = static_cast<ElmInt*>(resolved);
        RC_ASSERT(elmInt->value == value);

        alloc.getRootSet().removeRoot(&ptr);
    });
}

/// Checks that two Ints, from -1000 to 999, have their values after a minor collection during which a rooted tuple
/// refers to them.
///
/// The Ints are read through roots of their own and not through the tuple, so a collection that left the tuple's fields
/// stale would pass. Of the tuple itself only the resolved address is checked, against null, which
/// `Allocator::resolve` does not return.
static void test_field_values_preserved_after_gc() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("field values stored via eco_store_field preserved after GC", []() {
        auto& alloc = initAllocator();

        auto tupleH = eco_alloc_tuple2(0, 0, 0);
        RC_ASSERT(tupleH.toBits() != 0);

        i64 val1 = *rc::gen::inRange<i64>(-1000, 1000);
        i64 val2 = *rc::gen::inRange<i64>(-1000, 1000);

        auto int1H = eco_alloc_int(val1);
        auto int2H = eco_alloc_int(val2);
        RC_ASSERT(int1H.toBits() != 0);
        RC_ASSERT(int2H.toBits() != 0);

        eco_store_field(tupleH, 0, int1H);
        eco_store_field(tupleH, 1, int2H);

        HPointer tuplePtr = tupleH.toHPointer();
        HPointer int1Ptr = int1H.toHPointer();
        HPointer int2Ptr = int2H.toHPointer();

        alloc.getRootSet().addRoot(&tuplePtr);
        alloc.getRootSet().addRoot(&int1Ptr);
        alloc.getRootSet().addRoot(&int2Ptr);

        alloc.minorGC();

        void* resolvedTuple = alloc.resolve(tuplePtr);
        RC_ASSERT(static_cast<bool>(resolvedTuple));

        void* resolvedInt1 = alloc.resolve(int1Ptr);
        void* resolvedInt2 = alloc.resolve(int2Ptr);
        RC_ASSERT(static_cast<bool>(resolvedInt1));
        RC_ASSERT(static_cast<bool>(resolvedInt2));

        ElmInt* elmInt1 = static_cast<ElmInt*>(resolvedInt1);
        ElmInt* elmInt2 = static_cast<ElmInt*>(resolvedInt2);
        RC_ASSERT(elmInt1->value == val1);
        RC_ASSERT(elmInt2->value == val2);

        alloc.getRootSet().removeRoot(&tuplePtr);
        alloc.getRootSet().removeRoot(&int1Ptr);
        alloc.getRootSet().removeRoot(&int2Ptr);
    });
}

/// Checks a rooted Int, Float, Char, cons cell and Custom after one minor collection: the tag of each, the values of
/// the first three, and the constructor number of the Custom. The fields of the cons cell and the Custom are not
/// checked.
static void test_multiple_alloc_types_survive_gc() { G1SyntheticHeapScope g1Synthetic;
    Testing::rcCheck("multiple object types allocated via eco_alloc_* survive GC", []() {
        auto& alloc = initAllocator();
        uint64_t nil = nilHPtr();

        auto intH = eco_alloc_int(42);
        auto floatH = eco_alloc_float(3.14159);
        auto charH = eco_alloc_char('X');
        auto consH = eco_alloc_cons(nil, HPtr::fromBits(nil), 0);
        auto customH = eco_alloc_custom(7, 2);

        RC_ASSERT(intH.toBits() != 0);
        RC_ASSERT(floatH.toBits() != 0);
        RC_ASSERT(charH.toBits() != 0);
        RC_ASSERT(consH.toBits() != 0);
        RC_ASSERT(customH.toBits() != 0);

        // `eco_alloc_custom` leaves the fields unwritten, and the collection below follows them as heap words.
        eco_store_field(customH, 0, HPtr::fromBits(nil));
        eco_store_field(customH, 1, HPtr::fromBits(nil));

        HPointer intPtr = intH.toHPointer();
        HPointer floatPtr = floatH.toHPointer();
        HPointer charPtr = charH.toHPointer();
        HPointer consPtr = consH.toHPointer();
        HPointer customPtr = customH.toHPointer();

        alloc.getRootSet().addRoot(&intPtr);
        alloc.getRootSet().addRoot(&floatPtr);
        alloc.getRootSet().addRoot(&charPtr);
        alloc.getRootSet().addRoot(&consPtr);
        alloc.getRootSet().addRoot(&customPtr);

        alloc.minorGC();

        HPtr intHptrNew = HPtr::fromHPointer(intPtr);
        HPtr floatHptrNew = HPtr::fromHPointer(floatPtr);
        HPtr charHptrNew = HPtr::fromHPointer(charPtr);
        HPtr consHptrNew = HPtr::fromHPointer(consPtr);
        HPtr customHptrNew = HPtr::fromHPointer(customPtr);

        RC_ASSERT(eco_get_header_tag(intHptrNew) == Tag_Int);
        RC_ASSERT(eco_get_header_tag(floatHptrNew) == Tag_Float);
        RC_ASSERT(eco_get_header_tag(charHptrNew) == Tag_Char);
        RC_ASSERT(eco_get_header_tag(consHptrNew) == Tag_Cons);
        RC_ASSERT(eco_get_header_tag(customHptrNew) == Tag_Custom);

        RC_ASSERT(eco_get_custom_ctor(customHptrNew) == 7);

        RC_ASSERT(static_cast<ElmInt*>(alloc.resolve(intPtr))->value == 42);
        RC_ASSERT(static_cast<ElmFloat*>(alloc.resolve(floatPtr))->value == 3.14159);
        RC_ASSERT(static_cast<ElmChar*>(alloc.resolve(charPtr))->value == 'X');

        alloc.getRootSet().removeRoot(&intPtr);
        alloc.getRootSet().removeRoot(&floatPtr);
        alloc.getRootSet().removeRoot(&charPtr);
        alloc.getRootSet().removeRoot(&consPtr);
        alloc.getRootSet().removeRoot(&customPtr);
    });
}

// ============================================================================
// String Literal Interning Tests
// ============================================================================

/// Checks that `eco_alloc_string_literal` returns the same word twice for one address and a different word for a second
/// address, and that the String for the first address has the right length and units before and after a major
/// collection.
///
/// An interned String normally lives in `PermanentSpace`, which no collector touches. The major collection can affect
/// it only when it is in the old generation instead, kept alive by a root on the cached word. That happens when
/// `PermanentSpace` cannot take it or the environment variable `ECO_CAF_PERMANENT` starts with `0`.
static void test_string_literal_interning() { G1SyntheticHeapScope g1Synthetic;
    auto& alloc = initAllocator();

    static const uint16_t litA[] = {'h', 'e', 'l', 'l', 'o'};
    static const uint16_t litB[] = {'w', 'o', 'r', 'l', 'd'};

    HPtr a1 = eco_alloc_string_literal(litA, 5);
    HPtr a2 = eco_alloc_string_literal(litA, 5);
    HPtr b1 = eco_alloc_string_literal(litB, 5);

    TEST_ASSERT(a1.toBits() != 0);
    TEST_ASSERT(a1.toBits() == a2.toBits());
    TEST_ASSERT(b1.toBits() != a1.toBits());

    ElmString* sa = static_cast<ElmString*>(alloc.resolve(a1.toHPointer()));
    TEST_ASSERT(sa && sa->header.size == 5);
    TEST_ASSERT(std::memcmp(sa->chars, litA, 5 * sizeof(uint16_t)) == 0);

    alloc.majorGC();
    HPtr a3 = eco_alloc_string_literal(litA, 5);
    TEST_ASSERT(a3.toBits() != 0);
    ElmString* s3 = static_cast<ElmString*>(alloc.resolve(a3.toHPointer()));
    TEST_ASSERT(s3 && s3->header.size == 5);
    TEST_ASSERT(std::memcmp(s3->chars, litA, 5 * sizeof(uint16_t)) == 0);
}

/// Checks that after a heap reset, `eco_alloc_string_literal` gives a String with the right length and units for an
/// address that was interned before it.
///
/// A reset destroys every heap and root set, so a cached word for an old-generation String would then dangle, and the
/// cache must be dropped. A String in `PermanentSpace`, the normal case, outlives the reset, so there this test would
/// pass even if the cache were kept. It does not check that the second String is a new one.
static void test_string_literal_interning_survives_reset() { G1SyntheticHeapScope g1Synthetic;
    static const uint16_t lit[] = {'r', 'e', 's', 'e', 't', '!'};

    initAllocator();
    HPtr first = eco_alloc_string_literal(lit, 6);
    TEST_ASSERT(first.toBits() != 0);

    initAllocator();
    HPtr second = eco_alloc_string_literal(lit, 6);
    TEST_ASSERT(second.toBits() != 0);

    ElmString* s = static_cast<ElmString*>(
        Allocator::instance().resolve(second.toHPointer()));
    TEST_ASSERT(s && s->header.size == 6);
    TEST_ASSERT(std::memcmp(s->chars, lit, 6 * sizeof(uint16_t)) == 0);
}

// ============================================================================
// Test Registration
// ============================================================================

void registerRuntimeExportsTests(Testing::TestSuite& suite) {
    suite.add(Testing::TestCase("eco_alloc_string_literal interns by global address",
                                test_string_literal_interning));
    suite.add(Testing::TestCase("eco_alloc_string_literal survives heap reset",
                                test_string_literal_interning_survives_reset));
    // Allocation function tests
    suite.add(Testing::TestCase("eco_alloc_int stores correct value", test_eco_alloc_int_stores_value));
    suite.add(Testing::TestCase("eco_alloc_float stores correct value", test_eco_alloc_float_stores_value));
    suite.add(Testing::TestCase("eco_alloc_char stores correct value", test_eco_alloc_char_stores_value));
    suite.add(Testing::TestCase("eco_alloc_cons creates Tag_Cons", test_eco_alloc_cons_correct_tag));
    suite.add(Testing::TestCase("eco_alloc_tuple2 creates Tag_Tuple2", test_eco_alloc_tuple2_correct_tag));
    suite.add(Testing::TestCase("eco_alloc_tuple3 creates Tag_Tuple3", test_eco_alloc_tuple3_correct_tag));
    suite.add(Testing::TestCase("eco_alloc_custom sets ctor and fields", test_eco_alloc_custom_fields));
    suite.add(Testing::TestCase("eco_alloc_string sets header.size", test_eco_alloc_string_length));
    suite.add(Testing::TestCase("eco_alloc_closure sets metadata", test_eco_alloc_closure_metadata));
    suite.add(Testing::TestCase("eco_allocate generic allocation", test_eco_allocate_generic));

    // Field store function tests
    suite.add(Testing::TestCase("eco_store_field Custom fields", test_eco_store_field_custom));
    suite.add(Testing::TestCase("eco_store_field Tuple2 fields", test_eco_store_field_tuple2));
    suite.add(Testing::TestCase("eco_store_field Tuple3 fields", test_eco_store_field_tuple3));
    suite.add(Testing::TestCase("eco_store_field Cons head", test_eco_store_field_cons));
    suite.add(Testing::TestCase("eco_store_field_i64 stores int64", test_eco_store_field_i64));
    suite.add(Testing::TestCase("eco_store_field_f64 stores double", test_eco_store_field_f64));

    // Tag extraction tests
    suite.add(Testing::TestCase("eco_get_header_tag returns correct tag", test_eco_get_header_tag));
    suite.add(Testing::TestCase("eco_get_custom_ctor returns ctor", test_eco_get_custom_ctor));

    // GC integration tests
    suite.add(Testing::TestCase("RuntimeExports: objects survive minor GC", test_allocated_objects_survive_minor_gc));
    suite.add(Testing::TestCase("RuntimeExports: objects survive major GC", test_allocated_objects_survive_major_gc));
    suite.add(Testing::TestCase("RuntimeExports: field values preserved after GC", test_field_values_preserved_after_gc));
    suite.add(Testing::TestCase("RuntimeExports: multiple types survive GC", test_multiple_alloc_types_survive_gc));
}
