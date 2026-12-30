// Native code that eco generates builds heap words, object headers and closure words with literal shifts, while the
// C++ runtime reads them through bit-fields, whose packing C++ leaves to the compiler. If the two disagreed, each side
// would misread what the other wrote. Some of these tests compare bit-fields in Heap.hpp, at run time, with words
// written as literals or built with literal shifts.
//
// The tests use no heap objects. Heap addresses are made-up numbers that are never dereferenced, and the `Header`,
// `Custom`, `Closure` and `EvaluatorDesc` are local variables. Each test opens a `G1SyntheticHeapScope`, which changes
// nothing here, because it only turns off checks on the contents of heap objects.
//
// In heap words, the tests establish:
//   - the words of False (0x4), True (0x5) and Empty (0x6), and that `[]`, `()`, `Nothing`, `""` and `{}` as
//     HeapHelpers makes them are all Empty;
//   - what some of the functions that classify a word answer for one or more of those constants and, for some of them,
//     for null;
//   - the null-cons words, `(index << 43) | 0b111`, for the indexes 0, 1 and 1023, and what some of the functions that
//     classify or decode a word, `eco_get_tag` included, answer for two or more of them;
//   - that the word for a heap address is the address, and converts back to it, for 40 addresses below 2^43;
//   - that a forwarding address survives encoding and decoding, for the same addresses;
//   - that seven words survive conversion to an `HPointer` and back.
//
// In objects and descriptors, they establish:
//   - the positions of `tag`, `unboxed` and `size` in a `Header`, and of the bit-fields of a `Custom` and a `Closure`;
//   - the offsets in `EvaluatorDesc` and `EvalParamLayout`.
//
// Among what is not tested: the code generator's own constants, of which the shifts here are copies, so a change there
// does not fail these tests; the header's `color`, `pin`, `age`, `refcount` and `builder`; the bit-fields of `Forward`;
// and words that carry the view bit, a spare word's level or the constructor index of a tagged word.

#include "HPointerLayoutTest.hpp"

#include <cstdint>

#include "Allocator.hpp"
#include "Heap.hpp"
#include "HeapHelpers.hpp"
#include "RuntimeExports.h"
#include "TestHelpers.hpp"

using namespace Elm;

/// Checks the words of False, True and Empty, and that five empty values made by HeapHelpers are the Empty word. The
/// empty Bytes is not among them.
///
/// The null check converts the word 0 to an `HPointer` and back, so it shows only that the conversion keeps it.
Testing::TestCase testHPointerGoldenWords(
    "HPointer constants encode to their canonical words", []() { G1SyntheticHeapScope g1Synthetic;
        TEST_ASSERT(hpBits(alloc::elmFalse()) == 0x4ULL);
        TEST_ASSERT(hpBits(alloc::elmTrue()) == 0x5ULL);
        TEST_ASSERT(hpBits(alloc::empty()) == 0x6ULL);
        TEST_ASSERT(hpBits(alloc::listNil()) == 0x6ULL);
        TEST_ASSERT(hpBits(alloc::unit()) == 0x6ULL);
        TEST_ASSERT(hpBits(alloc::nothing()) == 0x6ULL);
        TEST_ASSERT(hpBits(alloc::emptyString()) == 0x6ULL);
        TEST_ASSERT(hpBits(alloc::emptyRecord()) == 0x6ULL);
        TEST_ASSERT(hpBits(hpFromBits(0)) == 0x0ULL);
    });

/// Checks some of the functions in Heap.hpp and HeapHelpers.hpp that classify a word or read a Bool from it, each on
/// one or more of False, True, Empty and null.
///
/// None is given a heap address here; `testHPointerPointerRoundTrip` gives addresses to `isConstantBits`.
Testing::TestCase testHPointerConstantPredicates(
    "HPointer classifier helpers agree with the golden words", []() { G1SyntheticHeapScope g1Synthetic;
        uint64_t f = 0x4, t = 0x5, e = 0x6, nul = 0x0;

        TEST_ASSERT(isConstantBits(f));
        TEST_ASSERT(isConstantBits(t));
        TEST_ASSERT(isConstantBits(e));
        TEST_ASSERT(!isConstantBits(nul));

        TEST_ASSERT(isEmptyBits(e));
        TEST_ASSERT(!isEmptyBits(f));
        TEST_ASSERT(!isEmptyBits(t));
        TEST_ASSERT(!isEmptyBits(nul));

        TEST_ASSERT(boolValueBits(t) == 1);
        TEST_ASSERT(boolValueBits(f) == 0);

        TEST_ASSERT(alloc::isConstant(alloc::elmTrue()));
        TEST_ASSERT(alloc::isBoolConst(alloc::elmTrue()));
        TEST_ASSERT(!alloc::isBoolConst(alloc::empty()));
        TEST_ASSERT(alloc::boolValue(alloc::elmTrue()));
        TEST_ASSERT(!alloc::boolValue(alloc::elmFalse()));
        TEST_ASSERT(alloc::isEmpty(alloc::empty()));
        TEST_ASSERT(alloc::isNil(alloc::listNil()));
        TEST_ASSERT(alloc::isEmptyString(alloc::emptyString()));
        TEST_ASSERT(!alloc::isEmpty(alloc::elmTrue()));
    });

/// Checks null-cons words, for the indexes 0, 1 and 1023. A null-cons word is the embedded constant that stands for a
/// constructor without fields whose value is not False, True, Empty or a spare word; kernels make some of their own.
///
/// For each index it checks the word, that the word is a constant and a null-cons word but not Empty, and that
/// `nullConsTagBits` and `eco_get_tag` return the index. It also checks that False, True, Empty, null and one heap
/// address are not null-cons words, and that the null-cons words of 0 and 1023 are not Bools.
Testing::TestCase testHPointerNullConsWords(
    "null-cons embedded constants encode/decode/classify (HEAP_044)", []() { G1SyntheticHeapScope g1Synthetic;
        // 1 is the index of the empty Dict's constructor, and 1023 the largest that the 10-bit field holds.
        TEST_ASSERT(nullConsWordFor(0) == 0x7ULL);
        TEST_ASSERT(nullConsWordFor(1) == ((1ULL << 43) | 0x7ULL));
        TEST_ASSERT(nullConsWordFor(1023) == ((1023ULL << 43) | 0x7ULL));

        TEST_ASSERT(nullConsWordFor(0) != 0x4ULL);
        TEST_ASSERT(nullConsWordFor(0) != 0x5ULL);
        TEST_ASSERT(nullConsWordFor(0) != 0x6ULL);

        uint32_t indices[] = {0, 1, 1023};
        for (uint32_t idx : indices) {
            uint64_t w = nullConsWordFor(idx);
            TEST_ASSERT(isConstantBits(w));
            TEST_ASSERT(isNullConsBits(w));
            TEST_ASSERT(!isEmptyBits(w));
            TEST_ASSERT(nullConsTagBits(w) == idx);
            TEST_ASSERT(hpBits(hpFromBits(w)) == w);
            // `eco_get_tag` returns the number that a `case` compares, which for a null-cons word is its index.
            TEST_ASSERT(eco_get_tag(HPtr::fromBits(w)) == idx);
        }

        TEST_ASSERT(!isNullConsBits(0x4ULL));
        TEST_ASSERT(!isNullConsBits(0x5ULL));
        TEST_ASSERT(!isNullConsBits(0x6ULL));
        TEST_ASSERT(!isNullConsBits(0x0ULL));
        // An 8-byte-aligned number, so it has the form of a heap address.
        TEST_ASSERT(!isNullConsBits(0x2468AC8ULL));

        // The low bit of `constant` is set in a null-cons word, as in True, so a test that ruled out only Empty would
        // take one for True.
        TEST_ASSERT(!alloc::isBoolConst(hpFromBits(nullConsWordFor(0))));
        TEST_ASSERT(!alloc::isBoolConst(hpFromBits(nullConsWordFor(1023))));
    });

/// Checks that the `HPointer` made from an address has the address as its word, is not a constant, and gives the
/// address back through `hpToAddr` and `Allocator::fromPointerRaw`.
///
/// The addresses are 0x8, 0x18, 0x38 and so on up to 2^43 - 8, each setting one more bit, so the last sets every bit
/// that a heap address may have.
Testing::TestCase testHPointerPointerRoundTrip(
    "a heap pointer's HPointer word equals its raw address", []() { G1SyntheticHeapScope g1Synthetic;
        for (uintptr_t a = 0x8; a < (1ULL << 43); a = (a << 1) | 0x8) {
            void* obj = reinterpret_cast<void*>(a);
            HPointer hp = AllocatorTestAccess::toPointer(obj);
            TEST_ASSERT(hpBits(hp) == static_cast<uint64_t>(a));
            TEST_ASSERT(!isConstantBits(hpBits(hp)));
            TEST_ASSERT(hpToAddr(hp) == obj);
            TEST_ASSERT(AllocatorTestAccess::fromPointer(hp) == obj);
        }
    });

/// Checks that `decodeForwardPtr` recovers the address given to `encodeForwardPtr`, for the addresses of
/// `testHPointerPointerRoundTrip`, whether its second argument is the one given to the encoder or another.
///
/// The encoded value itself is not checked, nor is the `Forward` bit-field that holds it.
Testing::TestCase testHPointerForwardPtrRoundTrip(
    "forwarding pointer encode/decode round-trips (no heap_base)", []() { G1SyntheticHeapScope g1Synthetic;
        char* dummyBase = reinterpret_cast<char*>(0x123456000ULL);
        for (uintptr_t a = 0x8; a < (1ULL << 43); a = (a << 1) | 0x8) {
            void* obj = reinterpret_cast<void*>(a);
            u64 fwd = encodeForwardPtr(obj, dummyBase);
            TEST_ASSERT(decodeForwardPtr(fwd, dummyBase) == reinterpret_cast<char*>(a));
            char* otherBase = reinterpret_cast<char*>(0x999ULL);
            TEST_ASSERT(decodeForwardPtr(fwd, otherBase) == reinterpret_cast<char*>(a));
        }
    });

/// Checks that `hpBits` undoes `hpFromBits` for null, False, True, Empty and three heap addresses, the last of them
/// the largest that fits.
Testing::TestCase testHPointerBitsRoundTrip(
    "hpBits / hpFromBits are inverse", []() { G1SyntheticHeapScope g1Synthetic;
        uint64_t words[] = {0x0, 0x4, 0x5, 0x6, 0x8, 0x2468AC8, 0x7FFFFFFFFF8ULL};
        for (uint64_t w : words) {
            TEST_ASSERT(hpBits(hpFromBits(w)) == w);
        }
    });

/// Returns the word of a `Header` whose `tag`, `unboxed` and `size` are set through its C++ fields and whose other
/// fields are 0. Only the low 6 bits of `unboxed` are kept.
static uint64_t headerWordViaBitfields(Tag tag, uint32_t unboxed, uint32_t size) {
    Header h;
    memset(&h, 0, sizeof(h));
    h.tag = tag;
    h.unboxed = unboxed;
    h.size = size;
    uint64_t w;
    memcpy(&w, &h, sizeof(w));
    return w;
}

/// Returns the header word with `tag` at bit 0, `unboxed` at bit 10 and `size` at bit 32. The arguments are not masked.
///
/// It is a copy of `composeHeader` in EcoToLLVMInternal.h, with which the code generator makes the header of an object
/// it allocates inline. The formula assumes how the compiler packs the bit-fields of `Header`, which
/// `testHeaderWordComposition` checks at run time rather than with a `static_assert`.
static constexpr uint64_t headerWordViaFormula(uint64_t tag, uint64_t unboxed,
                                               uint64_t size) {
    return tag | (unboxed << 10) | (size << 32);
}

/// Checks that a `Header` filled through its fields has the word that `headerWordViaFormula` gives, for eleven object
/// shapes and for `Tag_Forward`, the highest tag, with every bit of `unboxed` and `size` set.
///
/// It also checks the second word of a `Custom` and of a `Closure`, for one set of field values each. Those values
/// leave the top bits of every field but `ctor` and `result_kind` clear.
Testing::TestCase testHeaderWordComposition(
    "inline-alloc header formula matches the Header bitfield layout (HEAP_034)",
    []() { G1SyntheticHeapScope g1Synthetic;
        // `size` is the object's size in bytes for the first seven, and a count for the rest.
        struct Case { Tag tag; uint32_t unboxed; uint32_t size; };
        Case cases[] = {
            {Tag_Int, 0, 16},          // a boxed Int
            {Tag_Float, 0, 16},        // a boxed Float
            {Tag_Char, 0, 16},         // a boxed Char
            {Tag_Cons, 0x1, 24},       // a list cell with a raw Int head
            {Tag_Cons, 0x0, 24},       // a list cell with a boxed head
            {Tag_Tuple2, 0x9, 24},     // a pair of a raw Int and a raw Float
            {Tag_Tuple3, 0x2A, 32},    // a triple of raw Floats
            {Tag_Record, 0, 5},        // 5 fields
            {Tag_Custom, 0, 3},        // 3 fields
            {Tag_Closure, 0, 7},       // 7 value slots
            {Tag_Record, 63, 2047},    // the widest record: 2047 fields, 63 extension kind words
        };
        for (const Case& c : cases) {
            TEST_ASSERT(headerWordViaBitfields(c.tag, c.unboxed, c.size) ==
                        headerWordViaFormula(c.tag, c.unboxed, c.size));
        }
        // All 6 bits of `unboxed` and all 32 of `size` are set, so a narrower or misplaced field would show.
        TEST_ASSERT(headerWordViaBitfields(Tag_Forward, 0x3F, 0xFFFFFFFFu) ==
                    headerWordViaFormula(static_cast<uint64_t>(Tag_Forward),
                                         0x3F, 0xFFFFFFFFull));
        // A `Custom`'s second word: `ctor` in bits 0-15 and the kinds of the first 24 fields in bits 16-63.
        {
            Custom c2;
            memset(&c2, 0, sizeof(c2));
            c2.ctor = 0xABCD;
            c2.unboxed = 0x123456789ABCull;  // The highest bit set is bit 44 of the 48, so the top 3 are 0.
            uint64_t w;
            memcpy(&w, reinterpret_cast<char*>(&c2) + sizeof(Header), sizeof(w));
            TEST_ASSERT(w == (0xABCDull | (0x123456789ABCull << 16)));
        }
        // A `Closure`'s second word: `n_values` in bits 0-10, `max_values` in bits 11-21, `result_kind` in bits 22-23
        // and the kinds of the first 20 parameters in bits 24-63.
        {
            Closure cl;
            memset(&cl, 0, sizeof(cl));
            cl.n_values = 3;
            cl.max_values = 7;
            cl.result_kind = 2;
            cl.unboxed = 0x155ull;
            uint64_t w;
            memcpy(&w, reinterpret_cast<char*>(&cl) + sizeof(Header), sizeof(w));
            TEST_ASSERT(w == (3ull | (7ull << 11) | (2ull << 22) | (0x155ull << 24)));
        }
    });

/// Checks the layout of `EvaluatorDesc` and `EvalParamLayout`, which the code generator emits as static data, and the
/// size of a `Closure` without value slots.
///
/// Static assertions in Heap.hpp already check the offsets and the sizes of whole structs, so a wrong one stops the
/// build before this test can run. What the test adds is that `stage_arity` and `num_params` are 2 bytes wide, and that
/// the largest arity can be read back from the 2 bytes at offset 18.
Testing::TestCase testEvaluatorDescOffsets(
    "EvaluatorDesc offsets", []() { G1SyntheticHeapScope g1Synthetic;
        TEST_ASSERT(offsetof(EvaluatorDesc, generic) == 0);
        TEST_ASSERT(offsetof(EvaluatorDesc, kinds) == 8);
        TEST_ASSERT(offsetof(EvaluatorDesc, result_kind) == 17);
        TEST_ASSERT(offsetof(EvaluatorDesc, stage_arity) == 18);
        TEST_ASSERT(offsetof(EvaluatorDesc, sat) == 24);
        TEST_ASSERT(sizeof(EvaluatorDesc) == 24);
        TEST_ASSERT(sizeof(EvaluatorDesc{}.stage_arity) == 2);
        TEST_ASSERT(offsetof(EvalParamLayout, num_params) == 0);
        TEST_ASSERT(offsetof(EvalParamLayout, result_kind) == 2);
        TEST_ASSERT(offsetof(EvalParamLayout, kinds) == 4);
        TEST_ASSERT(sizeof(EvalParamLayout{}.num_params) == 2);
        TEST_ASSERT(sizeof(Closure) == 24);
        EvaluatorDesc d{};
        d.stage_arity = CLOSURE_MAX_ARITY;
        uint16_t raw;
        memcpy(&raw, reinterpret_cast<char*>(&d) + 18, sizeof(raw));
        TEST_ASSERT(raw == CLOSURE_MAX_ARITY);
    });
