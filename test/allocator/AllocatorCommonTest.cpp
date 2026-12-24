// Tests of `getObjectSize` (AllocatorCommon.hpp), which returns the footprint of a heap object.
//
// A collector that steps through objects lying side by side adds this size to the address of one to find the next. A
// wrong size for one kind of object would make such a walk look for the next object at the wrong address.
//
// No test here uses the allocator or a real heap object. `getObjectSize` reads only the header word, so a test writes
// a tag, and in most tests a size, into the header at the start of one static buffer, `test_buffer`. The size may
// describe an object larger than the buffer. All but one of the tests compare the result with a formula, a literal
// number of bytes, or both; `testGetObjectSizeAlwaysAligned` checks only that it is a multiple of 8 and at least 8. The
// tests made for a Closure or an Array also write fields after the header, which must not change the result.
//
// The tests are properties run by `Testing::rcCheck`. Those that take no argument make the same assertions in every
// run of the property. What they establish:
//
//   - The sizes of the fixed-size objects Int, Float, Char, Tuple2, Tuple3, Cons, Process, Task and Forward.
//   - The size of a String, ByteBuffer, Custom, Record, DynRecord, FieldGroup, Array and Closure as a function of
//     `header.size`, for generated sizes and for a few chosen ones. A String of `kStringHashSlotMinUnits` units or more
//     is 4 bytes longer before rounding, for its hash slot.
//   - That an Array is sized by its capacity and not its length, and a Closure by `header.size` and not `n_values`.
//   - That a generated tag up to `Tag_Forward`, with a generated size below 100, gives a multiple of 8 that is at least
//     8. `Tag_Free` with a size of 0 breaks the second part, as the comment on that test says.
//   - That the unused tag 31 gives the size of a header.
//
// Among what is not tested:
//
//   - The exact sizes of slices, ropes, the UTF-8 String forms, the headers of large Strings and Bytes, `ConsChunk`,
//     `ListBacking`, `ElmHashed`, `ElmTensor` and free cells.
//   - The words that `header.unboxed` and `kHashSlotFlag` add to a Custom or Record, and the slot that the flag adds to
//     a short String. `header.unboxed` and the flag, a bit of `header.refcount`, are 0 in every test here. A real
//     Custom of more than `CUSTOM_HDR_SLOTS` fields, or Record of more than `RECORD_HDR_SLOTS`, has extension kind
//     words and is larger than these tests say.

#include "AllocatorCommonTest.hpp"
#include <cstring>
#include <rapidcheck.h>
#include "AllocatorCommon.hpp"
#include "Heap.hpp"

using namespace Elm;

// ============================================================================
// The object under test
// ============================================================================

/// The memory that holds the header, and sometimes a few fields, of the object under test. It is aligned as a heap
/// object is, and shared by all the tests here.
alignas(8) static char test_buffer[1024];

/// Sets `test_buffer` to zero and returns its address. The pointer stays valid, but the next call clears what was
/// written through it.
static void* getTestObject() {
    std::memset(test_buffer, 0, sizeof(test_buffer));
    return static_cast<void*>(test_buffer);
}

// ============================================================================
// Fixed-Size Object Tests
// ============================================================================

Testing::TestCase testGetObjectSizeInt("getObjectSize returns correct size for ElmInt", []() {
    Testing::rcCheck([]() {
        void* obj = getTestObject();
        Header* hdr = getHeader(obj);
        hdr->tag = Tag_Int;

        size_t expected = (sizeof(ElmInt) + 7) & ~7;
        RC_ASSERT(getObjectSize(obj) == expected);
        RC_ASSERT(getObjectSize(obj) == 16);  // Header(8) + i64(8) = 16
    });
});

Testing::TestCase testGetObjectSizeFloat("getObjectSize returns correct size for ElmFloat", []() {
    Testing::rcCheck([]() {
        void* obj = getTestObject();
        Header* hdr = getHeader(obj);
        hdr->tag = Tag_Float;

        size_t expected = (sizeof(ElmFloat) + 7) & ~7;
        RC_ASSERT(getObjectSize(obj) == expected);
        RC_ASSERT(getObjectSize(obj) == 16);  // Header(8) + f64(8) = 16
    });
});

Testing::TestCase testGetObjectSizeChar("getObjectSize returns correct size for ElmChar", []() {
    Testing::rcCheck([]() {
        void* obj = getTestObject();
        Header* hdr = getHeader(obj);
        hdr->tag = Tag_Char;

        size_t expected = (sizeof(ElmChar) + 7) & ~7;
        RC_ASSERT(getObjectSize(obj) == expected);
        RC_ASSERT(getObjectSize(obj) == 16);  // Header(8) + u32(4) + padding(4) = 16
    });
});

Testing::TestCase testGetObjectSizeTuple2("getObjectSize returns correct size for Tuple2", []() {
    Testing::rcCheck([]() {
        void* obj = getTestObject();
        Header* hdr = getHeader(obj);
        hdr->tag = Tag_Tuple2;

        size_t expected = (sizeof(Tuple2) + 7) & ~7;
        RC_ASSERT(getObjectSize(obj) == expected);
        RC_ASSERT(getObjectSize(obj) == 24);  // Header(8) + 2*Unboxable(16) = 24
    });
});

Testing::TestCase testGetObjectSizeTuple3("getObjectSize returns correct size for Tuple3", []() {
    Testing::rcCheck([]() {
        void* obj = getTestObject();
        Header* hdr = getHeader(obj);
        hdr->tag = Tag_Tuple3;

        size_t expected = (sizeof(Tuple3) + 7) & ~7;
        RC_ASSERT(getObjectSize(obj) == expected);
        RC_ASSERT(getObjectSize(obj) == 32);  // Header(8) + 3*Unboxable(24) = 32
    });
});

Testing::TestCase testGetObjectSizeCons("getObjectSize returns correct size for Cons", []() {
    Testing::rcCheck([]() {
        void* obj = getTestObject();
        Header* hdr = getHeader(obj);
        hdr->tag = Tag_Cons;

        size_t expected = (sizeof(Cons) + 7) & ~7;
        RC_ASSERT(getObjectSize(obj) == expected);
        RC_ASSERT(getObjectSize(obj) == 24);  // Header(8) + Unboxable(8) + HPointer(8) = 24
    });
});

Testing::TestCase testGetObjectSizeProcess("getObjectSize returns correct size for Process", []() {
    Testing::rcCheck([]() {
        void* obj = getTestObject();
        Header* hdr = getHeader(obj);
        hdr->tag = Tag_Process;

        size_t expected = (sizeof(Process) + 7) & ~7;
        RC_ASSERT(getObjectSize(obj) == expected);
        // Header(8) + id(8) + 3*HPointer(24) = 40
        RC_ASSERT(getObjectSize(obj) == 40);
    });
});

Testing::TestCase testGetObjectSizeTask("getObjectSize returns correct size for Task", []() {
    Testing::rcCheck([]() {
        void* obj = getTestObject();
        Header* hdr = getHeader(obj);
        hdr->tag = Tag_Task;

        size_t expected = (sizeof(Task) + 7) & ~7;
        RC_ASSERT(getObjectSize(obj) == expected);
        // Header(8) + ctor/id/padding(8) + Unboxable(8) + 3*HPointer(24) = 48
        RC_ASSERT(getObjectSize(obj) == 48);
    });
});

Testing::TestCase testGetObjectSizeForward("getObjectSize returns correct size for Forward", []() {
    Testing::rcCheck([]() {
        void* obj = getTestObject();
        Header* hdr = getHeader(obj);
        hdr->tag = Tag_Forward;

        size_t expected = (sizeof(Forward) + 7) & ~7;
        RC_ASSERT(getObjectSize(obj) == expected);
        RC_ASSERT(getObjectSize(obj) == 8);  // Just the header
    });
});

// ============================================================================
// Variable-Size Object Tests (using hdr->size)
// ============================================================================

/// Checks the size of a String of 0 to 99 UTF-16 units against the formula, hash slot included.
Testing::TestCase testGetObjectSizeString("getObjectSize returns correct size for ElmString with varying lengths", []() {
    Testing::rcCheck([](u32 num_chars) {
        num_chars = num_chars % 100;

        void* obj = getTestObject();
        Header* hdr = getHeader(obj);
        hdr->tag = Tag_String;
        hdr->size = num_chars;

        size_t base_size = sizeof(ElmString);  // Just the header
        // A String of kStringHashSlotMinUnits units or more ends in a 4-byte hash slot.
        const size_t slot = num_chars >= kStringHashSlotMinUnits ? 4 : 0;
        size_t expected = (base_size + num_chars * sizeof(u16) + slot + 7) & ~7;
        RC_ASSERT(getObjectSize(obj) == expected);
    });
});

/// Checks the size of a String of 0, 1, 4 and 5 units, and of 31, 32, 34 and 35, on both sides of the length from which
/// every flat String has a hash slot. No String of length 0 is allocated in a real heap, where the empty String is a
/// constant.
Testing::TestCase testGetObjectSizeStringEdgeCases("getObjectSize handles ElmString edge cases", []() {
    Testing::rcCheck([]() {
        void* obj = getTestObject();
        Header* hdr = getHeader(obj);
        hdr->tag = Tag_String;

        hdr->size = 0;
        RC_ASSERT(getObjectSize(obj) == ((sizeof(ElmString) + 7) & ~7));
        RC_ASSERT(getObjectSize(obj) == 8);  // Just aligned header

        hdr->size = 1;
        RC_ASSERT(getObjectSize(obj) == ((sizeof(ElmString) + 1 * sizeof(u16) + 7) & ~7));
        RC_ASSERT(getObjectSize(obj) == 16);  // 8 + 2 rounded up to 16

        hdr->size = 4;
        RC_ASSERT(getObjectSize(obj) == ((sizeof(ElmString) + 4 * sizeof(u16) + 7) & ~7));
        RC_ASSERT(getObjectSize(obj) == 16);  // 8 + 8 = 16

        hdr->size = 5;
        RC_ASSERT(getObjectSize(obj) == ((sizeof(ElmString) + 5 * sizeof(u16) + 7) & ~7));
        RC_ASSERT(getObjectSize(obj) == 24);  // 8 + 10 = 18, rounded to 24

        // 31 units is the longest String that has no hash slot unless flagged, and 32 the shortest that always has one.
        hdr->size = 31;
        RC_ASSERT(getObjectSize(obj) == 72);  // 8 + 62 = 70, rounded to 72
        hdr->size = 32;
        RC_ASSERT(getObjectSize(obj) == 80);  // 8 + 64 + the 4-byte slot = 76, rounded to 80
        hdr->size = 34;
        RC_ASSERT(getObjectSize(obj) == 80);  // 8 + 68 + 4 = 80: the slot fills the padding
        hdr->size = 35;
        RC_ASSERT(getObjectSize(obj) == 88);  // 8 + 70 + 4 = 82, rounded to 88
    });
});

/// Checks the size of a Custom of 0 to 49 fields against the formula, with no extension kind words and no hash slot.
Testing::TestCase testGetObjectSizeCustom("getObjectSize returns correct size for Custom with varying field counts", []() {
    Testing::rcCheck([](u32 num_values) {
        num_values = num_values % 50;

        void* obj = getTestObject();
        Header* hdr = getHeader(obj);
        hdr->tag = Tag_Custom;
        hdr->size = num_values;

        size_t base_size = sizeof(Custom);  // Header + ctor/unboxed word
        size_t expected = (base_size + num_values * sizeof(Unboxable) + 7) & ~7;
        RC_ASSERT(getObjectSize(obj) == expected);
    });
});

/// Checks the size of a Custom of 0, 1 and 2 fields.
Testing::TestCase testGetObjectSizeCustomEdgeCases("getObjectSize handles Custom edge cases", []() {
    Testing::rcCheck([]() {
        void* obj = getTestObject();
        Header* hdr = getHeader(obj);
        hdr->tag = Tag_Custom;

        hdr->size = 0;
        size_t base = (sizeof(Custom) + 7) & ~7;
        RC_ASSERT(getObjectSize(obj) == base);
        RC_ASSERT(getObjectSize(obj) == 16);  // Header(8) + ctor/unboxed(8) = 16

        hdr->size = 1;
        RC_ASSERT(getObjectSize(obj) == ((sizeof(Custom) + 1 * sizeof(Unboxable) + 7) & ~7));
        RC_ASSERT(getObjectSize(obj) == 24);  // 16 + 8 = 24

        hdr->size = 2;
        RC_ASSERT(getObjectSize(obj) == ((sizeof(Custom) + 2 * sizeof(Unboxable) + 7) & ~7));
        RC_ASSERT(getObjectSize(obj) == 32);  // 16 + 16 = 32
    });
});

/// Checks the size of a Record of 0 to 49 fields against the formula, with no extension kind words and no hash slot.
Testing::TestCase testGetObjectSizeRecord("getObjectSize returns correct size for Record with varying field counts", []() {
    Testing::rcCheck([](u32 num_values) {
        num_values = num_values % 50;

        void* obj = getTestObject();
        Header* hdr = getHeader(obj);
        hdr->tag = Tag_Record;
        hdr->size = num_values;

        size_t base_size = sizeof(Record);  // Header + unboxed bitmap
        size_t expected = (base_size + num_values * sizeof(Unboxable) + 7) & ~7;
        RC_ASSERT(getObjectSize(obj) == expected);
    });
});

/// Checks the size of a Record of 0, 1 and 3 fields.
Testing::TestCase testGetObjectSizeRecordEdgeCases("getObjectSize handles Record edge cases", []() {
    Testing::rcCheck([]() {
        void* obj = getTestObject();
        Header* hdr = getHeader(obj);
        hdr->tag = Tag_Record;

        hdr->size = 0;
        RC_ASSERT(getObjectSize(obj) == ((sizeof(Record) + 7) & ~7));
        RC_ASSERT(getObjectSize(obj) == 16);  // Header(8) + unboxed(8) = 16

        hdr->size = 1;
        RC_ASSERT(getObjectSize(obj) == ((sizeof(Record) + 1 * sizeof(Unboxable) + 7) & ~7));
        RC_ASSERT(getObjectSize(obj) == 24);

        hdr->size = 3;
        RC_ASSERT(getObjectSize(obj) == ((sizeof(Record) + 3 * sizeof(Unboxable) + 7) & ~7));
        RC_ASSERT(getObjectSize(obj) == 40);  // 16 + 24 = 40
    });
});

/// Checks the size of a DynRecord of 0 to 49 values against the formula.
Testing::TestCase testGetObjectSizeDynRecord("getObjectSize returns correct size for DynRecord with varying field counts", []() {
    Testing::rcCheck([](u32 num_values) {
        num_values = num_values % 50;

        void* obj = getTestObject();
        Header* hdr = getHeader(obj);
        hdr->tag = Tag_DynRecord;
        hdr->size = num_values;

        size_t base_size = sizeof(DynRecord);  // Header + unboxed + fieldgroup
        size_t expected = (base_size + num_values * sizeof(HPointer) + 7) & ~7;
        RC_ASSERT(getObjectSize(obj) == expected);
    });
});

/// Checks the size of a DynRecord of 0, 1 and 3 values.
Testing::TestCase testGetObjectSizeDynRecordEdgeCases("getObjectSize handles DynRecord edge cases", []() {
    Testing::rcCheck([]() {
        void* obj = getTestObject();
        Header* hdr = getHeader(obj);
        hdr->tag = Tag_DynRecord;

        hdr->size = 0;
        RC_ASSERT(getObjectSize(obj) == ((sizeof(DynRecord) + 7) & ~7));
        RC_ASSERT(getObjectSize(obj) == 24);  // Header(8) + unboxed(8) + fieldgroup(8) = 24

        hdr->size = 1;
        RC_ASSERT(getObjectSize(obj) == ((sizeof(DynRecord) + 1 * sizeof(HPointer) + 7) & ~7));
        RC_ASSERT(getObjectSize(obj) == 32);  // 24 + 8 = 32

        hdr->size = 3;
        RC_ASSERT(getObjectSize(obj) == ((sizeof(DynRecord) + 3 * sizeof(HPointer) + 7) & ~7));
        RC_ASSERT(getObjectSize(obj) == 48);  // 24 + 24 = 48
    });
});

/// Checks the size of a FieldGroup of 0 to 49 fields against the formula. A field is a 4-byte identifier.
Testing::TestCase testGetObjectSizeFieldGroup("getObjectSize returns correct size for FieldGroup with varying field counts", []() {
    Testing::rcCheck([](u32 num_fields) {
        num_fields = num_fields % 50;

        void* obj = getTestObject();
        Header* hdr = getHeader(obj);
        hdr->tag = Tag_FieldGroup;
        hdr->size = num_fields;

        size_t base_size = sizeof(FieldGroup);  // Header + count
        size_t expected = (base_size + num_fields * sizeof(u32) + 7) & ~7;
        RC_ASSERT(getObjectSize(obj) == expected);
    });
});

/// Checks the size of a FieldGroup of 0, 1, 2 and 4 fields. The fields start at byte 12, so one field fits without
/// growing the object.
Testing::TestCase testGetObjectSizeFieldGroupEdgeCases("getObjectSize handles FieldGroup edge cases", []() {
    Testing::rcCheck([]() {
        void* obj = getTestObject();
        Header* hdr = getHeader(obj);
        hdr->tag = Tag_FieldGroup;

        hdr->size = 0;
        RC_ASSERT(getObjectSize(obj) == ((sizeof(FieldGroup) + 7) & ~7));
        RC_ASSERT(getObjectSize(obj) == 16);  // Header(8) + count(4) + padding = 16

        hdr->size = 1;
        RC_ASSERT(getObjectSize(obj) == ((sizeof(FieldGroup) + 1 * sizeof(u32) + 7) & ~7));
        RC_ASSERT(getObjectSize(obj) == 16);  // 12 + 4 = 16

        hdr->size = 2;
        RC_ASSERT(getObjectSize(obj) == ((sizeof(FieldGroup) + 2 * sizeof(u32) + 7) & ~7));
        RC_ASSERT(getObjectSize(obj) == 24);  // 12 + 8 = 20, rounded to 24

        hdr->size = 4;
        RC_ASSERT(getObjectSize(obj) == ((sizeof(FieldGroup) + 4 * sizeof(u32) + 7) & ~7));
        RC_ASSERT(getObjectSize(obj) == 32);  // 12 + 16 = 28, rounded to 32
    });
});

// ============================================================================
// ByteBuffer Tests (hdr->size = byte count)
// ============================================================================

/// Checks the size of a ByteBuffer of 0 to 499 bytes against the formula.
Testing::TestCase testGetObjectSizeByteBuffer("getObjectSize returns correct size for ByteBuffer with varying byte counts", []() {
    Testing::rcCheck([](u32 num_bytes) {
        num_bytes = num_bytes % 500;

        void* obj = getTestObject();
        Header* hdr = getHeader(obj);
        hdr->tag = Tag_ByteBuffer;
        hdr->size = num_bytes;

        size_t base_size = sizeof(ByteBuffer);  // Just the header (flexible array)
        size_t expected = (base_size + num_bytes * sizeof(u8) + 7) & ~7;
        RC_ASSERT(getObjectSize(obj) == expected);
    });
});

/// Checks the size of a ByteBuffer of 0, 1, 8 and 9 bytes, and of 256 KiB.
Testing::TestCase testGetObjectSizeByteBufferEdgeCases("getObjectSize handles ByteBuffer edge cases", []() {
    Testing::rcCheck([]() {
        void* obj = getTestObject();
        Header* hdr = getHeader(obj);
        hdr->tag = Tag_ByteBuffer;

        hdr->size = 0;
        RC_ASSERT(getObjectSize(obj) == ((sizeof(ByteBuffer) + 7) & ~7));
        RC_ASSERT(getObjectSize(obj) == 8);  // Just aligned header

        hdr->size = 1;
        RC_ASSERT(getObjectSize(obj) == ((sizeof(ByteBuffer) + 1 + 7) & ~7));
        RC_ASSERT(getObjectSize(obj) == 16);  // 8 + 1 = 9, rounded to 16

        hdr->size = 8;
        RC_ASSERT(getObjectSize(obj) == 16);  // 8 + 8 = 16

        hdr->size = 9;
        RC_ASSERT(getObjectSize(obj) == 24);  // 8 + 9 = 17, rounded to 24

        // Larger than test_buffer, which is safe because getObjectSize reads only the header.
        hdr->size = 256 * 1024;
        size_t expected_large = (sizeof(ByteBuffer) + 256 * 1024 + 7) & ~7;
        RC_ASSERT(getObjectSize(obj) == expected_large);
        RC_ASSERT(getObjectSize(obj) % 8 == 0);
    });
});

// ============================================================================
// ElmArray Tests (hdr->size = capacity, which decides the size; arr->length does not)
// ============================================================================

/// Checks the size of an Array with a capacity of 0 to 49 against the formula. The length is half the capacity, so a
/// size computed from the length would be wrong for any capacity but 0.
Testing::TestCase testGetObjectSizeArray("getObjectSize returns correct size for ElmArray based on capacity", []() {
    Testing::rcCheck([](u32 cap) {
        cap = cap % 50;

        void* obj = getTestObject();
        Header* hdr = getHeader(obj);
        hdr->tag = Tag_Array;
        hdr->size = cap;

        ElmArray* arr = static_cast<ElmArray*>(obj);
        arr->length = cap / 2;

        size_t base_size = sizeof(ElmArray);  // Header + length + padding
        size_t expected = (base_size + cap * sizeof(Unboxable) + 7) & ~7;
        RC_ASSERT(getObjectSize(obj) == expected);
    });
});

/// Checks the size of an Array with a capacity of 0, 1, 3 and 32768, and of one with a capacity of 2 whose length field
/// says 1000.
Testing::TestCase testGetObjectSizeArrayEdgeCases("getObjectSize handles ElmArray edge cases", []() {
    Testing::rcCheck([]() {
        void* obj = getTestObject();
        Header* hdr = getHeader(obj);
        hdr->tag = Tag_Array;
        ElmArray* arr = static_cast<ElmArray*>(obj);

        hdr->size = 0;
        arr->length = 0;
        RC_ASSERT(getObjectSize(obj) == ((sizeof(ElmArray) + 7) & ~7));
        RC_ASSERT(getObjectSize(obj) == 16);  // Just the aligned struct

        hdr->size = 1;
        RC_ASSERT(getObjectSize(obj) == ((sizeof(ElmArray) + 1 * sizeof(Unboxable) + 7) & ~7));
        RC_ASSERT(getObjectSize(obj) == 24);  // 16 + 8 = 24

        hdr->size = 3;
        RC_ASSERT(getObjectSize(obj) == ((sizeof(ElmArray) + 3 * sizeof(Unboxable) + 7) & ~7));
        RC_ASSERT(getObjectSize(obj) == 40);  // 16 + 24 = 40

        // A length beyond the capacity is wrong on purpose, to show that it is ignored.
        hdr->size = 2;
        arr->length = 1000;
        RC_ASSERT(getObjectSize(obj) == ((sizeof(ElmArray) + 2 * sizeof(Unboxable) + 7) & ~7));
        RC_ASSERT(getObjectSize(obj) == 32);

        hdr->size = 32 * 1024;  // 32K elements * 8 bytes = 256 KiB payload
        arr->length = 0;
        size_t expected_large = (sizeof(ElmArray) + (size_t)(32 * 1024) * sizeof(Unboxable) + 7) & ~7;
        RC_ASSERT(getObjectSize(obj) == expected_large);
        RC_ASSERT(getObjectSize(obj) % 8 == 0);
    });
});

// ============================================================================
// Closure Tests (hdr->size = value slots allocated + K extension kind words, which hold the kinds of the slots past
// the first CLOSURE_HDR_SLOTS)
// ============================================================================

/// Checks the size of a Closure of stage arity 0 to 63, with no arguments applied, against the formula.
///
/// The test puts K into `hdr->size` itself, as the code that makes a Closure must, and `getObjectSize` must not add it
/// a second time.
Testing::TestCase testGetObjectSizeClosure("getObjectSize returns correct size for Closure based on hdr->size (allocated capacity)", []() {
    Testing::rcCheck([](u32 max_values) {
        max_values = max_values % 64;
        const u32 K = extWords(max_values, CLOSURE_HDR_SLOTS);

        void* obj = getTestObject();
        Header* hdr = getHeader(obj);
        hdr->tag = Tag_Closure;
        hdr->size = max_values + K;   // value slots + extension kind words

        Closure* cl = static_cast<Closure*>(obj);
        cl->n_values = 0;
        cl->max_values = max_values;

        size_t base_size = sizeof(Closure);  // Header + n_values/max_values/unboxed + evaluator
        size_t expected = (base_size + (max_values + K) * sizeof(Unboxable) + 7) & ~7;
        RC_ASSERT(getObjectSize(obj) == expected);
    });
});

/// Checks the size of a Closure of stage arity 0, 1 and 63, with every argument applied. The last has 2 extension kind
/// words.
Testing::TestCase testGetObjectSizeClosureEdgeCases("getObjectSize handles Closure edge cases", []() {
    Testing::rcCheck([]() {
        void* obj = getTestObject();
        Header* hdr = getHeader(obj);
        hdr->tag = Tag_Closure;

        Closure* cl = static_cast<Closure*>(obj);

        hdr->size = 0;
        cl->n_values = 0;
        cl->max_values = 0;
        RC_ASSERT(getObjectSize(obj) == ((sizeof(Closure) + 7) & ~7));
        RC_ASSERT(getObjectSize(obj) == 24);  // Header(8) + bitfields(8) + evaluator(8) = 24

        hdr->size = 1;
        cl->n_values = 1;
        cl->max_values = 1;
        RC_ASSERT(getObjectSize(obj) == ((sizeof(Closure) + 1 * sizeof(Unboxable) + 7) & ~7));
        RC_ASSERT(getObjectSize(obj) == 32);  // 24 + 8 = 32

        // K = extWords(63, 20) = 2
        hdr->size = 63 + 2;
        cl->n_values = 63;
        cl->max_values = 63;
        RC_ASSERT(getObjectSize(obj) == ((sizeof(Closure) + 65 * sizeof(Unboxable) + 7) & ~7));
        RC_ASSERT(getObjectSize(obj) == 544);  // 24 + 520 = 544
    });
});

/// Checks the size of a Closure of stage arity 1 to 63 that holds fewer arguments than its arity, against the formula.
///
/// This test does not run: `test/main.cpp` does not add it to a suite.
Testing::TestCase testGetObjectSizeClosurePartialApplication("getObjectSize uses allocated capacity for partially-applied closures", []() {
    Testing::rcCheck([](u32 max_values, u32 n_values) {
        max_values = (max_values % 63) + 1;
        n_values = n_values % max_values;  // strictly less than max_values
        const u32 K = extWords(max_values, CLOSURE_HDR_SLOTS);

        void* obj = getTestObject();
        Header* hdr = getHeader(obj);
        hdr->tag = Tag_Closure;
        hdr->size = max_values + K;  // value slots + extension kind words

        Closure* cl = static_cast<Closure*>(obj);
        cl->n_values = n_values;
        cl->max_values = max_values;

        // The object has room for all max_values arguments, so a collector that copied only n_values of them would
        // cut it short.
        size_t expected = (sizeof(Closure) + (max_values + K) * sizeof(Unboxable) + 7) & ~7;
        RC_ASSERT(getObjectSize(obj) == expected);
    });
});

// ============================================================================
// Alignment Tests
// ============================================================================

/// Checks that a header with a generated tag from 0 to `Tag_Forward` and a generated size of 0 to 99 gives a multiple
/// of 8 that is at least 8. A run checks only the tags it generates, which may not be all of them.
///
/// The second assertion does not hold for `Tag_Free` with a size of 0, for which `getObjectSize` returns 0. The test
/// fails in a run that generates that pair.
Testing::TestCase testGetObjectSizeAlwaysAligned("getObjectSize always returns 8-byte aligned size", []() {
    Testing::rcCheck([](u32 tag_val, u32 size_val) {
        tag_val = tag_val % (Tag_Forward + 1);
        size_val = size_val % 100;

        void* obj = getTestObject();
        Header* hdr = getHeader(obj);
        hdr->tag = tag_val;
        hdr->size = size_val;

        if (tag_val == Tag_Closure) {
            Closure* cl = static_cast<Closure*>(obj);
            cl->n_values = 0;
            cl->max_values = size_val % 64;
        }

        size_t result = getObjectSize(obj);
        RC_ASSERT(result % 8 == 0);
        RC_ASSERT(result >= 8);  // The size of a header
    });
});

// ============================================================================
// Default Case Test
// ============================================================================

Testing::TestCase testGetObjectSizeUnknownTag("getObjectSize returns header size for unknown tags", []() {
    Testing::rcCheck([]() {
        void* obj = getTestObject();
        Header* hdr = getHeader(obj);

        hdr->tag = 31;  // The largest value the 5-bit field holds; no Tag has it

        size_t expected = (sizeof(Header) + 7) & ~7;
        RC_ASSERT(getObjectSize(obj) == expected);
        RC_ASSERT(getObjectSize(obj) == 8);
    });
});

// ============================================================================
// Sizes of Several Tags in One Table
// ============================================================================

/// Checks the sizes of the nine fixed-size objects listed in the table, then those of a String, Custom, Record,
/// DynRecord, FieldGroup and Closure whose `hdr->size` is 5.
///
/// It covers 15 of the tags, not all of them. `Tag_ByteBuffer`, `Tag_Array` and 12 others are missing.
Testing::TestCase testGetObjectSizeAllTagsExhaustive("getObjectSize handles all valid tags correctly", []() {
    Testing::rcCheck([]() {
        void* obj = getTestObject();
        Header* hdr = getHeader(obj);

        // A tag and the size expected for it. `name` is not read.
        struct TagTest {
            Tag tag;
            size_t expected_size;
            const char* name;
        };

        TagTest tests[] = {
            {Tag_Int,       16,  "Int"},
            {Tag_Float,     16,  "Float"},
            {Tag_Char,      16,  "Char"},
            {Tag_Tuple2,    24,  "Tuple2"},
            {Tag_Tuple3,    32,  "Tuple3"},
            {Tag_Cons,      24,  "Cons"},
            {Tag_Process,   40,  "Process"},
            {Tag_Task,      48,  "Task"},
            {Tag_Forward,   8,   "Forward"},
        };

        for (const auto& test : tests) {
            std::memset(obj, 0, sizeof(test_buffer));
            hdr->tag = test.tag;
            size_t actual = getObjectSize(obj);
            RC_ASSERT(actual == test.expected_size);
        }

        hdr->size = 5;

        // String: sizeof(ElmString) + 5 * sizeof(u16) = 8 + 10 = 18 -> 24
        hdr->tag = Tag_String;
        RC_ASSERT(getObjectSize(obj) == 24);

        // Custom: sizeof(Custom) + 5 * sizeof(Unboxable) = 16 + 40 = 56
        hdr->tag = Tag_Custom;
        RC_ASSERT(getObjectSize(obj) == 56);

        // Record: sizeof(Record) + 5 * sizeof(Unboxable) = 16 + 40 = 56
        hdr->tag = Tag_Record;
        RC_ASSERT(getObjectSize(obj) == 56);

        // DynRecord: sizeof(DynRecord) + 5 * sizeof(HPointer) = 24 + 40 = 64
        hdr->tag = Tag_DynRecord;
        RC_ASSERT(getObjectSize(obj) == 64);

        // FieldGroup: sizeof(FieldGroup) + 5 * sizeof(u32) = 12 + 20 = 32
        hdr->tag = Tag_FieldGroup;
        RC_ASSERT(getObjectSize(obj) == 32);

        // Closure: sizeof(Closure) + 5 * sizeof(Unboxable) = 24 + 40 = 64
        hdr->tag = Tag_Closure;
        hdr->size = 5;
        Closure* cl = static_cast<Closure*>(obj);
        cl->n_values = 2;       // partially applied, which must not affect the size
        cl->max_values = 5;
        RC_ASSERT(getObjectSize(obj) == 64);
    });
});
