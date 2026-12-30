//===- UtilsExports.cpp - C-linkage exports for Utils module ---------------===//
//
// `KernelExports.h` says what each of these functions does. Most of those that take Elm values as words turn the words
// into addresses with `Export::toPtr` and leave the work to `Utils.hpp`, `StringOps` or `ListOps`. Two things are
// decided here.
//
// Constants. `Export::toPtr` gives null for every embedded constant, so the functions of `Utils.hpp` cannot tell one
// constant from another. `==` and `/=` must, so `equalRespectingConstants` looks at the words first. The ordering
// functions need not: the only constants of a comparable type are `""` and `[]`, and one type has at most one of them.
//
// Collection. Native code calls some of these functions as gc-leaf, which means with no provision for a collection
// during the call. The String and Order functions named `eco_string_cmp*`, `eco_order_*` and `Eco_Runtime_*` are always
// called so, and `==` and other comparisons can be. None of the functions here except the three that append allocates
// on the Elm heap, and one called as gc-leaf must not start to.
//
//===----------------------------------------------------------------------===//

#include "../KernelExports.h"
#include "../ExportHelpers.hpp"
#include "Utils.hpp"
#include "allocator/StringOps.hpp"
#include "allocator/ListOps.hpp"

using namespace Elm;
using namespace Elm::Kernel;

extern "C" {

HPtr Elm_Kernel_Utils_compare(HPtr a, HPtr b) {
    HPointer result = Utils::compare(Export::toPtr(a.toBits()), Export::toPtr(b.toBits()));
    return HPtr::fromBits(Export::encode(result));
}

// The result must stay an `int64_t`, here and in `eco_string_cmp3`. The caller declares it as a 64-bit integer, and
// an `int` result would leave the upper 32 bits of the return register unspecified on SysV x86-64. Returning
// `int64_t` makes the compiler sign-extend the `int` that the comparison gives.
int64_t Elm_Kernel_Utils_cmp3(HPtr a, HPtr b) {
    return Utils::cmp3(Export::toPtr(a.toBits()), Export::toPtr(b.toBits()));
}

int64_t eco_string_cmp3(HPtr a, HPtr b) {
    void* pa = Export::toPtr(a.toBits());
    void* pb = Export::toPtr(b.toBits());
    // Two nulls are both `""`, the only String constant. The two tests after this one are needed because
    // `StringOps::compare` orders null before every String, even one of length 0.
    if (pa == pb) return 0;
    if (!pa) return alloc::isZeroLengthString(pb) ? 0 : -1;
    if (!pb) return alloc::isZeroLengthString(pa) ? 0 : 1;
    return StringOps::compare(pa, pb);
}

HPtr eco_order_from_sign(int64_t sign) {
    uint64_t enc = (sign < 0) ? Utils::getOrderLT()
                 : (sign > 0) ? Utils::getOrderGT()
                              : Utils::getOrderEQ();
    return HPtr::fromBits(enc);
}

HPtr eco_string_cmp_order(HPtr a, HPtr b) {
    return eco_order_from_sign(eco_string_cmp3(a, b));
}

HPtr Elm_Kernel_Utils_compare_Int(int64_t a, int64_t b) {
    uint64_t enc = (a < b) ? Utils::getOrderLT()
                 : (a > b) ? Utils::getOrderGT()
                           : Utils::getOrderEQ();
    return HPtr::fromBits(enc);
}

// `Utils::compareFloat` is used because the C++ operators, which the Float `lt`, `le`, `gt` and `ge` below use, give
// no order for a NaN.
HPtr Elm_Kernel_Utils_compare_Float(double a, double b) {
    const int c = Utils::compareFloat(a, b);
    uint64_t enc = (c < 0)  ? Utils::getOrderLT()
                 : (c == 0) ? Utils::getOrderEQ()
                            : Utils::getOrderGT();
    return HPtr::fromBits(enc);
}

// The caller does not promise to zero-extend a Char, so only the low 32 bits are read.
HPtr Elm_Kernel_Utils_compare_Char(uint64_t a_raw, uint64_t b_raw) {
    const uint32_t a = static_cast<uint32_t>(a_raw & 0xFFFFFFFFu);
    const uint32_t b = static_cast<uint32_t>(b_raw & 0xFFFFFFFFu);
    const int c = a < b ? -1 : (a > b ? 1 : 0);
    uint64_t enc = (c < 0) ? Utils::getOrderLT()
                 : (c > 0) ? Utils::getOrderGT()
                           : Utils::getOrderEQ();
    return HPtr::fromBits(enc);
}

/// Returns whether the words `aBits` and `bBits` are equal Elm values. They must be of one Elm type.
///
/// If either is an embedded constant, the words decide. Two constants are equal when their words are. A constant and
/// a heap value are unequal, except that `""` equals a String object of length 0, also when both carry the same
/// constructor index. If neither is a constant, words with different constructor indices are unequal, and otherwise
/// `Utils::equal` decides. If either is a `Hash.Hashed` held as a view, the two are unequal if their hashes differ, and
/// otherwise both are first replaced by the values they hold.
///
/// The words must be looked at before `Export::toPtr` is used: it gives null for every constant, and `Utils::equal`
/// takes two nulls for equal, which would make True equal False.
static bool equalRespectingConstants(uint64_t aBits, uint64_t bBits) {
    // At least one is a view, so both are `Hashed` values. If their hashes agree, `unwrapHashedViews` replaces both
    // words by those of the values they hold.
    if (__builtin_expect(isViewBits(aBits | bBits), 0)) {
        if (aBits == bBits) return true;
        if (!Utils::unwrapHashedViews(aBits, bBits)) return false;
    }
    // Comparing whole words is enough because both values are of one type, and no type has two different constants
    // with the same word.
    const bool aConst = isConstantBits(aBits);
    const bool bConst = isConstantBits(bBits);
    if (aConst || bConst) {
        if (aBits == bBits) return true;
        if (aConst == bConst) return false;
        // In a tagged union, `A ""` can be the word of `""` with the index of `A` in the tag bits, and must equal `A`
        // of a String object of length 0, whose word has the same index. The tags must therefore agree. A spare word,
        // which stands for a constructor without fields, has the same form as a tagged `""`. It does not match a
        // String of the same type, because its level is an index that no String of that type has: otherwise the spare
        // word and that constructor's `""` would be one word.
        return wordTag(aBits) == wordTag(bBits) &&
               isExactEmptyBits((aConst ? aBits : bBits) & ~WORD_TAG_MASK) &&
               alloc::isZeroLengthString(Export::toPtr(aConst ? bBits : aBits));
    }
    // In a tagged union, two constructors can hold the same object, so the words can differ in the index alone.
    if (wordTag(aBits) != wordTag(bBits)) return false;
    return Utils::equal(Export::toPtr(aBits), Export::toPtr(bBits));
}

HPtr Elm_Kernel_Utils_equal(HPtr a, HPtr b) {
    return HPtr::fromBits(Export::encodeBoxedBool(equalRespectingConstants(a.toBits(), b.toBits())));
}

HPtr Elm_Kernel_Utils_notEqual(HPtr a, HPtr b) {
    return HPtr::fromBits(Export::encodeBoxedBool(!equalRespectingConstants(a.toBits(), b.toBits())));
}

HPtr Elm_Kernel_Utils_lt(HPtr a, HPtr b) {
    return HPtr::fromBits(Export::encodeBoxedBool(Utils::lt(Export::toPtr(a.toBits()), Export::toPtr(b.toBits()))));
}

HPtr Elm_Kernel_Utils_le(HPtr a, HPtr b) {
    return HPtr::fromBits(Export::encodeBoxedBool(Utils::le(Export::toPtr(a.toBits()), Export::toPtr(b.toBits()))));
}

HPtr Elm_Kernel_Utils_gt(HPtr a, HPtr b) {
    return HPtr::fromBits(Export::encodeBoxedBool(Utils::gt(Export::toPtr(a.toBits()), Export::toPtr(b.toBits()))));
}

HPtr Elm_Kernel_Utils_ge(HPtr a, HPtr b) {
    return HPtr::fromBits(Export::encodeBoxedBool(Utils::ge(Export::toPtr(a.toBits()), Export::toPtr(b.toBits()))));
}

// The C++ operators on `double` follow IEEE 754, as Elm's Float comparisons do. The Char variants compare the low 32
// bits, for the reason given at `Elm_Kernel_Utils_compare_Char`.
HPtr Elm_Kernel_Utils_equal_Int   (int64_t  a, int64_t  b) { return HPtr::fromBits(Export::encodeBoxedBool(a == b)); }
HPtr Elm_Kernel_Utils_equal_Float (double   a, double   b) { return HPtr::fromBits(Export::encodeBoxedBool(a == b)); }
HPtr Elm_Kernel_Utils_equal_Char  (uint64_t a, uint64_t b) { return HPtr::fromBits(Export::encodeBoxedBool((a & 0xFFFFFFFFu) == (b & 0xFFFFFFFFu))); }

HPtr Elm_Kernel_Utils_notEqual_Int  (int64_t  a, int64_t  b) { return HPtr::fromBits(Export::encodeBoxedBool(a != b)); }
HPtr Elm_Kernel_Utils_notEqual_Float(double   a, double   b) { return HPtr::fromBits(Export::encodeBoxedBool(a != b)); }
HPtr Elm_Kernel_Utils_notEqual_Char (uint64_t a, uint64_t b) { return HPtr::fromBits(Export::encodeBoxedBool((a & 0xFFFFFFFFu) != (b & 0xFFFFFFFFu))); }

HPtr Elm_Kernel_Utils_lt_Int  (int64_t  a, int64_t  b) { return HPtr::fromBits(Export::encodeBoxedBool(a < b)); }
HPtr Elm_Kernel_Utils_lt_Float(double   a, double   b) { return HPtr::fromBits(Export::encodeBoxedBool(a < b)); }
HPtr Elm_Kernel_Utils_lt_Char (uint64_t a, uint64_t b) { return HPtr::fromBits(Export::encodeBoxedBool((a & 0xFFFFFFFFu) < (b & 0xFFFFFFFFu))); }

HPtr Elm_Kernel_Utils_le_Int  (int64_t  a, int64_t  b) { return HPtr::fromBits(Export::encodeBoxedBool(a <= b)); }
HPtr Elm_Kernel_Utils_le_Float(double   a, double   b) { return HPtr::fromBits(Export::encodeBoxedBool(a <= b)); }
HPtr Elm_Kernel_Utils_le_Char (uint64_t a, uint64_t b) { return HPtr::fromBits(Export::encodeBoxedBool((a & 0xFFFFFFFFu) <= (b & 0xFFFFFFFFu))); }

HPtr Elm_Kernel_Utils_gt_Int  (int64_t  a, int64_t  b) { return HPtr::fromBits(Export::encodeBoxedBool(a > b)); }
HPtr Elm_Kernel_Utils_gt_Float(double   a, double   b) { return HPtr::fromBits(Export::encodeBoxedBool(a > b)); }
HPtr Elm_Kernel_Utils_gt_Char (uint64_t a, uint64_t b) { return HPtr::fromBits(Export::encodeBoxedBool((a & 0xFFFFFFFFu) > (b & 0xFFFFFFFFu))); }

HPtr Elm_Kernel_Utils_ge_Int  (int64_t  a, int64_t  b) { return HPtr::fromBits(Export::encodeBoxedBool(a >= b)); }
HPtr Elm_Kernel_Utils_ge_Float(double   a, double   b) { return HPtr::fromBits(Export::encodeBoxedBool(a >= b)); }
HPtr Elm_Kernel_Utils_ge_Char (uint64_t a, uint64_t b) { return HPtr::fromBits(Export::encodeBoxedBool((a & 0xFFFFFFFFu) >= (b & 0xFFFFFFFFu))); }

HPtr Elm_Kernel_Utils_append(HPtr a, HPtr b) {
    uint64_t a_bits = a.toBits();
    uint64_t b_bits = b.toBits();
    void* ptrA = Export::toPtr(a_bits);
    void* ptrB = Export::toPtr(b_bits);
    // Both are `""` or both are `[]`, so either word will do. `Utils::append` does not accept two nulls.
    if (!ptrA && !ptrB) return a;
    HPointer result = Utils::append(ptrA, ptrB);
    return HPtr::fromBits(Export::encode(result));
}

// `eco_string_append` and `eco_list_append` call the functions that `Utils::append` calls, so they take every form of
// String or list that it takes. Both may collect. Neither roots its operands, because nothing here allocates before
// that call, and the function called roots what it needs.
HPtr eco_string_append(HPtr a, HPtr b) {
    void* pa = Export::toPtr(a.toBits());
    void* pb = Export::toPtr(b.toBits());
    if (!pa && !pb) return a;
    HPointer result = StringOps::append(pa, pb);
    return HPtr::fromBits(Export::encode(result));
}

HPtr eco_list_append(HPtr a, HPtr b) {
    void* pa = Export::toPtr(a.toBits());
    void* pb = Export::toPtr(b.toBits());
    // `[]` is an embedded constant, so its address is null.
    if (!pa) return b;
    if (!pb) return a;
    auto& allocator = Allocator::instance();
    // `ListOps::append` may move the objects, so `pa`, `pb`, `la` and `lb` must not be used after it.
    HPointer la = allocator.wrap(pa);
    HPointer lb = allocator.wrap(pb);
    HPointer result = ListOps::append(la, lb);
    return HPtr::fromBits(Export::encode(result));
}

// ============================================================================
// Order Constants
// ============================================================================

HPtr Eco_Runtime_getOrderLT() { return HPtr::fromBits(Utils::getOrderLT()); }
HPtr Eco_Runtime_getOrderEQ() { return HPtr::fromBits(Utils::getOrderEQ()); }
HPtr Eco_Runtime_getOrderGT() { return HPtr::fromBits(Utils::getOrderGT()); }

void Eco_Kernel_Order_register_gc_roots() {
    Utils::initOrderSingletons();
}

} // extern "C"
