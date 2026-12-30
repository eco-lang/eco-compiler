//===- JsArrayExports.cpp - C-linkage exports for JsArray module -----------===//
//
// elm/core's `Array` is a tree of flat arrays, which it handles through the kernel module `JsArray`. This file
// defines that module's functions for native code, and the `elm_array_*` helpers, most of which they call.
// `KernelExports.h` declares them all and says what each one does and what its suffixes mean. The compiler can
// replace a call of most of these functions with inline code that does not come here, so a change of behaviour here
// may need the same change there.
//
// Elm values do not change, so a function that alters an array fills in a new one. Most of the code follows from two
// rules about that.
//
// The first rule is about the collector. An allocation is a GC point, as is a call of an Elm closure, and either may
// move the arrays and the closure being worked on. So a heap word that is needed after one is first copied into a
// rooted local, and raw addresses are taken again from the root afterwards. A copying function allocates once and
// then fills the new array with no GC point in between. The loops of `initialize`, `map` and `indexedMap` call a
// closure for each element, so the array they fill is a builder until they are done, which allows writes to it after
// a collection (`HeapHelpers.hpp`).
//
// The second rule is about element kinds. An array records one slot kind for all its elements: 0 boxed, 1 raw Int, 2
// raw Float, 3 raw Char. Code compiled for an array of Ints, Floats or Chars reads them raw, so an array that holds
// elements of such a type must have its kind. An empty array has no kind yet, whatever its header says, and the first
// element stored decides it. A boxed Int, Float or Char that is stored gives its raw value.
//
// For the results of closures it matters which form is called. A variant whose suffix names the element type, such as
// `map_Int` or `initialize_Int_Float`, asks each call for a result in that kind, and a closure that returns it boxed
// is a defect that aborts the process. The other forms take each result in the closure's own result kind, or boxed if
// it is a partial application, and unbox a boxed Int, Float or Char when they store it in an array. For
// `initialize`, `map` and `indexedMap`, the compiler uses these forms only where it does not know the elements of the
// new array to be Ints, Floats or Chars.
//
// The unsuffixed `push`, `slice` and `appendN` do the same work as `elm_array_push_box`, `elm_array_slice` and
// `elm_array_append_n`, in separate code. A change to one of a pair must be made in the other.
//
//===----------------------------------------------------------------------===//

#include "../KernelExports.h"
#include "../DirectCall.hpp"
#include "../ExportHelpers.hpp"
#include "JsArray.hpp"
#include "allocator/Heap.hpp"
#include "allocator/HeapHelpers.hpp"
#include "allocator/RuntimeExports.h"
#include <cassert>

using namespace Elm;
using namespace Elm::Kernel;

namespace {

//===----------------------------------------------------------------------===//
// Boxed Int arguments, and indices
//===----------------------------------------------------------------------===//

/// Returns the value of the boxed Int that `val` refers to, which must be an `ElmInt`. The type is not checked. An
/// embedded constant, which has no object, is caught by an assertion.
static int64_t unboxInt(HPtr val) {
    void* ptr = Export::toPtr(val.toBits());
    assert(ptr && "unboxInt: expected ElmInt HPointer, got embedded constant");
    ElmInt* obj = static_cast<ElmInt*>(ptr);
    return obj->value;
}

/// Returns whether `idx` is an index of an array of length `len`. All 64 bits of `idx` count, so 2^32 + 1 is not
/// taken for 1.
static inline bool inRange(int64_t idx, uint32_t len) {
    return idx >= 0 && static_cast<uint64_t>(idx) < len;
}

//===----------------------------------------------------------------------===//
// Calls of Elm closures
//
// A closure may take its arguments all at once or in stages, and may have some already. There are two ways to call
// one. `Elm::DirectCall` checks the closure once and then calls it cheaply for each element, but only if the arguments
// exactly fill the closure and it meets the other conditions of that class. Otherwise the functions below go through
// `eco_apply_closure_eval`, which checks the closure on each call and accepts any number of arguments.
//
// If the arguments exactly fill the closure, neither way boxes an argument that the closure takes raw or a result that
// it returns raw. In the general way an `EvalParamLayout` tells the runtime the slot kind of each argument, and the
// caller names the kind in which it wants the result. Except in a fold, that kind comes from a parameter called
// `wantedKind`: the slot kind of the elements to be stored, or `JsArray::kKeepElementKind` for the kind that
// `readClosureResultKind` gives.
//===----------------------------------------------------------------------===//

/// Returns the slot kind in which a call of the closure `closureHP` with `nArgs` more arguments gives its result.
///
/// If the arguments fill the closure, this is the closure's own result kind. That also holds for more arguments than
/// the closure has room for: it then returns a function, so its own kind is boxed. If the arguments do not fill the
/// closure, the result is a partial application, which is boxed. That happens when a closure takes more parameters at
/// once than its caller supplies: in `Array.initialize n (\i -> \x -> x + i)` the lambda may be compiled as one
/// function of two parameters. `closureHP` must refer to a closure object.
static uint8_t readClosureResultKind(HPointer closureHP, uint32_t nArgs) {
    auto* cl = static_cast<Elm::Closure*>(
        Elm::Allocator::resolveFast(closureHP));
    if (cl->n_values + nArgs < cl->max_values) return 0;
    return static_cast<uint8_t>(cl->result_kind);
}

/// Returns the slot kind to ask for when calling the closure `closureHP` with `nArgs` arguments: `wantedKind`, or for
/// `JsArray::kKeepElementKind` the kind that `readClosureResultKind` gives.
static uint8_t callResultKind(HPointer closureHP, int wantedKind, uint32_t nArgs) {
    return wantedKind == JsArray::kKeepElementKind ? readClosureResultKind(closureHP, nArgs)
                                                   : static_cast<uint8_t>(wantedKind);
}

/// The result of a closure call, as `eco_apply_closure_eval` writes it. The result's slot kind, kept separately, says
/// which member to read: `p` for 0, `i` for 1, `f` for 2 and `c` for 3. Bits outside that member are left over from
/// earlier results.
union ResultSlot {
    int64_t  i;
    double   f;
    uint32_t c;   ///< A code point. The runtime writes only these 32 bits.
    Elm::HPtr p;
    uint64_t bits;
};

/// Calls the closure `closureHP` with the raw Int `index`, writes the result to `*slot`, and returns the result's
/// slot kind, which is the one `callResultKind` gives for `wantedKind`.
///
/// If that kind is 1 to 3 and the closure returns its result boxed, the process aborts. A GC point. `closureHP` is a
/// copy, so a caller that needs the closure afterwards must keep its own `HPointer` rooted.
static uint8_t callUnaryInitClosureTyped(HPointer closureHP,
                                          int64_t index,
                                          ResultSlot* slot,
                                          int wantedKind) {
    uint8_t resultKind = callResultKind(closureHP, wantedKind, 1);
    const auto lb = Elm::makeEvalParamLayout<1>(resultKind, {1});   // (Int)
    const auto* layout = Elm::asLayout(&lb);
    uint64_t args[1] = { static_cast<uint64_t>(index) };
    Elm::HPtr cl = Elm::HPtr::fromBits(Elm::Kernel::Export::encode(closureHP));
    eco_apply_closure_eval(cl, reinterpret_cast<int64_t*>(args), 1, layout, slot, resultKind);
    return resultKind;
}

/// Appends the closure result in `slot`, whose slot kind is `result_kind`, to the array object `arrObj`.
///
/// The first element sets the array's kind, and later ones are converted to it. A boxed Int, Float or Char is stored
/// raw (`alloc::arrayPushConverted`). The array must have room, or the result is dropped, and must be a builder or
/// not yet have survived a collection. Does not allocate.
static void pushTypedResult(void* arrObj, const ResultSlot& slot,
                            uint8_t result_kind) {
    Unboxable u;
    switch (result_kind) {
        case 0:
            u.p = Elm::Kernel::Export::decode(slot.p.toBits());
            alloc::arrayPushConverted(arrObj, u, 0);
            return;
        case 1:
            u.i = slot.i;
            alloc::arrayPushConverted(arrObj, u, 1);
            return;
        case 2:
            u.f = slot.f;
            alloc::arrayPushConverted(arrObj, u, 2);
            return;
        default:
            u = alloc::unboxedChar(slot.c);
            alloc::arrayPushConverted(arrObj, u, 3);
            return;
    }
}

/// Calls the closure `closureHP` with the raw Int `index` and the element `elem`, and otherwise does what
/// `callUnaryInitClosureTyped` does.
///
/// `elemKind` is the slot kind of `elem`: 0 for an encoded `HPointer`, 1 to 3 for the raw bits of an Int, Float or
/// Char. If the closure takes the element in another form, the runtime boxes or unboxes it. Boxing aborts the process
/// unless boxes are allowed (`BoxPolicy.hpp`).
static uint8_t callBinaryIndexMapClosureTyped(HPointer closureHP,
                                              int64_t index, uint64_t elem, uint8_t elemKind,
                                              ResultSlot* slot,
                                              int wantedKind) {
    uint8_t resultKind = callResultKind(closureHP, wantedKind, 2);
    const auto lb = Elm::makeEvalParamLayout<2>(resultKind, {1, elemKind});   // (Int, a)
    const auto* layout = Elm::asLayout(&lb);
    uint64_t args[2] = { static_cast<uint64_t>(index), elem };
    Elm::HPtr cl = Elm::HPtr::fromBits(Elm::Kernel::Export::encode(closureHP));
    eco_apply_closure_eval(cl, reinterpret_cast<int64_t*>(args), 2, layout, slot, resultKind);
    return resultKind;
}

/// Calls the closure `closureHP` with the element `elem` and the accumulator `acc`, writes the result to `*slot`, and
/// returns the result's slot kind, which is the one `readClosureResultKind` gives.
///
/// `elemKind` and `accKind` are the slot kinds of `elem` and `acc`, with the meaning and the conversions that
/// `elemKind` has in `callBinaryIndexMapClosureTyped`. A GC point. The caller must root what it needs afterwards.
static uint8_t callBinaryFoldClosureTyped(HPointer closureHP,
                                          uint64_t elem, uint8_t elemKind,
                                          uint64_t acc, uint8_t accKind,
                                          ResultSlot* slot) {
    uint8_t resultKind = readClosureResultKind(closureHP, 2);
    const auto lb = Elm::makeEvalParamLayout<2>(resultKind, {elemKind, accKind});
    const auto* layout = Elm::asLayout(&lb);
    uint64_t args[2] = { elem, acc };
    Elm::HPtr cl = Elm::HPtr::fromBits(Elm::Kernel::Export::encode(closureHP));
    eco_apply_closure_eval(cl, reinterpret_cast<int64_t*>(args), 2, layout, slot, resultKind);
    return resultKind;
}

/// Calls the closure `closureHP` with the element `elem`, whose slot kind is `elemKind` as in
/// `callBinaryIndexMapClosureTyped`, and otherwise does what `callUnaryInitClosureTyped` does.
static uint8_t callUnaryMapClosureTyped(HPointer closureHP, uint64_t elem, uint8_t elemKind,
                                        ResultSlot* slot, int wantedKind) {
    uint8_t resultKind = callResultKind(closureHP, wantedKind, 1);
    const auto lb = Elm::makeEvalParamLayout<1>(resultKind, {elemKind});   // (a)
    const auto* layout = Elm::asLayout(&lb);
    uint64_t args[1] = { elem };
    Elm::HPtr cl = Elm::HPtr::fromBits(Elm::Kernel::Export::encode(closureHP));
    eco_apply_closure_eval(cl, reinterpret_cast<int64_t*>(args), 1, layout, slot, resultKind);
    return resultKind;
}

/// Returns whether `initialize`, `map` or `indexedMap` can store the results of `dc` as `wantedKind` asks, and if so
/// writes the slot kind to store them in to `storeKind`. `dc.ok()` must be true.
///
/// For `JsArray::kKeepElementKind` that is the closure's own result kind. Otherwise it is `wantedKind`, and the
/// closure must return that kind or a boxed value. A boxed value is a defect, which `directResultToSlot` reports. If
/// the result is false, `storeKind` is not written and the caller uses `eco_apply_closure_eval`.
static bool directResultFits(const Elm::DirectCall& dc, int wantedKind, uint8_t& storeKind) {
    const uint32_t rk = dc.resultKind();
    if (wantedKind == JsArray::kKeepElementKind) {
        storeKind = static_cast<uint8_t>(rk);
        return true;
    }
    if (rk == static_cast<uint32_t>(wantedKind) || rk == 0) {
        storeKind = static_cast<uint8_t>(wantedKind);
        return true;
    }
    return false;
}

/// Writes `word`, a result of a `DirectCall` whose result kind is `rk`, to `*slot` in the slot kind `storeKind`, both
/// as `directResultFits` accepted them.
///
/// Aborts the process, in every build, if `rk` is boxed and `storeKind` is not: a closure whose Elm type returns an
/// Int, Float or Char must return it raw.
static void directResultToSlot(ResultSlot* slot, uint64_t word, uint32_t rk, uint8_t storeKind) {
    if (rk == 0 && storeKind != 0) canonicalKindDefect("a closure returned an Int, Float or Char boxed", "JsArray");
    switch (storeKind) {
        case 0: slot->p = Elm::HPtr::fromBits(word); break;
        case 1: slot->i = static_cast<int64_t>(word); break;
        case 2: std::memcpy(&slot->f, &word, sizeof(double)); break;
        default: slot->c = static_cast<uint32_t>(word); break;
    }
}

/// Returns element `i` of the array `srcHP`, whose slot kind is `srcKind`, as an argument word for
/// `DirectCall::call`.
///
/// `argKind`, the kind the closure takes, must be `srcKind` or 0. The word is an encoded `HPointer` if `argKind` is
/// 0, and otherwise the raw value, with the upper 32 bits of a Char 0. Only a raw element for a boxed argument
/// allocates. It must be boxed, which is a GC point and aborts the process unless boxes are allowed
/// (`BoxPolicy.hpp`).
static uint64_t directElementArg(HPointer srcHP, uint32_t i, uint32_t srcKind, uint32_t argKind) {
    Unboxable u = static_cast<ElmArray*>(Allocator::resolveFast(srcHP))->elements[i];
    if (srcKind == 0) return Export::encode(u.p);
    if (argKind == srcKind) return (srcKind == 3) ? (static_cast<uint64_t>(u.i) & 0xFFFFFFFFu) : static_cast<uint64_t>(u.i);
    return Export::encode(alloc::boxElement(u, srcKind));
}

//===----------------------------------------------------------------------===//
// The loops of `initialize`, `map` and `indexedMap`, shared by all forms of those functions
//===----------------------------------------------------------------------===//

/// Returns the array of the results of calling `closure` with `offset`, `offset + 1` and so on, `size` calls in
/// order.
///
/// `size` must not be negative. `wantedKind` is 1, 2 or 3 to have every result stored raw in that kind, or
/// `JsArray::kKeepElementKind`. A GC point.
static HPtr initializeImpl(int64_t size, int64_t offset, HPtr closure, int wantedKind) {
    // `allocArrayBuilder` can move the closure, and the `closure` argument is not a root, so only `closureHP` is used
    // from here on.
    HPointer closureHP = Export::decode(closure.toBits());
    HPointer arr = alloc::listNil();
    StackRootGuard loopRoots(&arr, &closureHP);

    // The result is a builder until `clear`. Otherwise a collection during a closure call could promote the
    // unfinished array, and the next push would write a young reference into an old object.
    arr = alloc::allocArrayBuilder(static_cast<size_t>(size));
    alloc::BuilderGuard builderGuard(&arr);

    ResultSlot slot{};
    bool direct = false;
    {
        Elm::DirectCall dc(&closureHP, 1);
        uint8_t storeKind;
        if (dc.ok() && dc.argKind(0) == 1 && directResultFits(dc, wantedKind, storeKind)) {
            direct = true;
            for (int64_t i = 0; i < size; i++) {
                uint64_t args[1] = { static_cast<uint64_t>(offset + i) };
                directResultToSlot(&slot, dc.call(args), dc.resultKind(), storeKind);
                pushTypedResult(Allocator::resolveFast(arr), slot, storeKind);
            }
        }
    }
    for (int64_t i = 0; !direct && i < size; i++) {
        uint8_t rk = callUnaryInitClosureTyped(closureHP, offset + i, &slot, wantedKind);
        void* arrObj = Allocator::resolveFast(arr);
        pushTypedResult(arrObj, slot, rk);
    }
    builderGuard.clear();
    return HPtr::fromBits(Export::encode(arr));
}

/// Returns the array of the results of calling `closure` with each element of `array`, in order. If `indexed` is
/// true, the closure takes the element's index plus `offset` as an argument before the element; otherwise `offset` is
/// ignored.
///
/// `wantedKind` is as for `initializeImpl`. A GC point.
static HPtr mapImpl(HPtr closure, HPtr array, bool indexed, int64_t offset, int wantedKind) {
    HPointer srcHP = Export::decode(array.toBits());
    HPointer closureHP = Export::decode(closure.toBits());

    uint32_t len;
    uint32_t srcKind;
    {
        ElmArray* src0 = static_cast<ElmArray*>(Allocator::resolveFast(srcHP));
        alloc::validateArrayKind(src0, "JsArray map/fold");
        len = src0->length;
        srcKind = src0->header.unboxed & 0x3;
    }

    HPointer arr;
    {
        StackRootGuard guard(&srcHP, &closureHP);
        // A builder until `clear`, for the reason given in `initializeImpl`.
        arr = alloc::allocArrayBuilder(len);
    }

    // The closure is rooted as well as the arrays, because each call reads it again and an earlier call may have
    // moved it.
    StackRootGuard loopRoots(&srcHP, &arr, &closureHP);
    alloc::BuilderGuard builderGuard(&arr);
    ResultSlot slot{};
    bool direct = false;
    {
        // `DirectCall` converts nothing, so the closure must take the index raw, and the element in the array's kind
        // or boxed.
        Elm::DirectCall dc(&closureHP, indexed ? 2 : 1);
        const uint32_t ek = dc.ok() ? dc.argKind(indexed ? 1 : 0) : 0;
        uint8_t storeKind;
        if (dc.ok() && (!indexed || dc.argKind(0) == 1) && (ek == srcKind || ek == 0) &&
            directResultFits(dc, wantedKind, storeKind)) {
            direct = true;
            for (uint32_t i = 0; i < len; i++) {
                uint64_t elem = directElementArg(srcHP, i, srcKind, ek);
                uint64_t args[2] = { indexed ? static_cast<uint64_t>(offset + i) : elem, elem };
                directResultToSlot(&slot, dc.call(args), dc.resultKind(), storeKind);
                pushTypedResult(Allocator::resolveFast(arr), slot, storeKind);
            }
        }
    }
    for (uint32_t i = 0; !direct && i < len; i++) {
        ElmArray* src = static_cast<ElmArray*>(Allocator::resolveFast(srcHP));
        // The element goes in the array's kind. The runtime converts it if the closure takes another.
        uint64_t elem = (srcKind != 0) ? static_cast<uint64_t>(src->elements[i].i)
                                       : Export::encode(src->elements[i].p);
        uint8_t ek = static_cast<uint8_t>(srcKind);
        uint8_t rk = indexed
                         ? callBinaryIndexMapClosureTyped(closureHP, offset + i, elem, ek, &slot, wantedKind)
                         : callUnaryMapClosureTyped(closureHP, elem, ek, &slot, wantedKind);
        void* arrObj = Allocator::resolveFast(arr);
        pushTypedResult(arrObj, slot, rk);
    }
    builderGuard.clear();
    return HPtr::fromBits(Export::encode(arr));
}

/// Returns a copy of `array` that is one element longer and has the same slot kind. Writes the length of `array` to
/// `outSrcLen` and its slot kind to `outSrcKind`.
///
/// The last element, at index `outSrcLen`, is not initialised. The caller must write it before the next GC point, and
/// set the slot kind if the new element decides it. A GC point. The result is not rooted.
static HPointer copyAndExtendForPush(HPtr array, uint32_t &outSrcLen,
                                     uint32_t &outSrcKind) {
    HPointer srcHP = Export::decode(array.toBits());
    StackRootGuard guard(&srcHP);

    ElmArray* src = static_cast<ElmArray*>(Allocator::resolveFast(srcHP));
    alloc::validateArrayKind(src, "JsArray push (copyAndExtendForPush)");
    uint32_t len = src->length;
    uint32_t srcKind = src->header.unboxed & 0x3;

    HPointer result = alloc::allocArray(len + 1);
    src = static_cast<ElmArray*>(Allocator::resolveFast(srcHP));
    ElmArray* dst = static_cast<ElmArray*>(Allocator::resolveFast(result));

    for (uint32_t i = 0; i < len; i++) {
        dst->elements[i] = src->elements[i];
    }
    dst->length = len + 1;
    dst->header.unboxed = srcKind;
    outSrcLen = len;
    outSrcKind = srcKind;

#if ECO_HEAP_VALIDATE
    if (srcKind == 0) {
        for (uint32_t i = 0; i < len; i++)
            alloc::validateNurseryHPtr(dst->elements[i].p);
    }
#endif

    return result;
}

/// Returns a copy of `array` with the same length and slot kind, and writes those to `outLen` and `outKind`.
///
/// The caller may overwrite elements of the copy until the next GC point. A GC point. The result is not rooted.
static HPointer copyForUnsafeSet(HPtr array, uint32_t &outLen, uint32_t &outKind) {
    // `allocArray` can move the array, and the `array` argument is not a root.
    HPointer srcHP = Export::decode(array.toBits());
    StackRootGuard guard(&srcHP);

    ElmArray* src = static_cast<ElmArray*>(Allocator::resolveFast(srcHP));
    alloc::validateArrayKind(src, "JsArray unsafeSet (copyForUnsafeSet)");
    uint32_t len = src->length;
    uint32_t kind = src->header.unboxed & 0x3;

    HPointer result = alloc::allocArray(len);
    src = static_cast<ElmArray*>(Allocator::resolveFast(srcHP));
    void* dstPtr = Allocator::resolveFast(result);
    ElmArray* dst = static_cast<ElmArray*>(dstPtr);

    for (uint32_t i = 0; i < len; i++) {
        dst->elements[i] = src->elements[i];
    }
    dst->length = len;
    dst->header.unboxed = kind;
    outLen = len;
    outKind = kind;
    return result;
}

/// Gives `dst` the slot kind `wanted`, which is 1 (Int), 2 (Float) or 3 (Char), so that a raw value of that kind can
/// be written into it. `dst` must be a new copy, whose first `len` elements came from an array of slot kind `kind`.
///
/// If `len` is 0 the copied kind means nothing and is replaced. If `kind` is 0, every copied element must be a boxed
/// value of the wanted type, and is unboxed in place. An array should never hold such values, so that case is only a
/// safeguard. Any other mismatch would be a type error, and an assertion catches it. Does not allocate.
static void bindPrimitiveKind(ElmArray* dst, uint32_t len, uint32_t kind, uint32_t wanted) {
    if (kind == wanted) return;
    if (len != 0) {
        assert(kind == 0 && "JsArray: a primitive written into an array of another primitive kind");
        for (uint32_t i = 0; i < len; i++)
            dst->elements[i] = JsArray::unboxByKind(dst->elements[i].p, wanted);
    }
    dst->header.unboxed = wanted;
}

/// Returns a copy of `array` without the element at index `skip`, with room for `extra` more elements at the end.
/// Writes the length of `array` to `outLen` and its slot kind, which the copy shares, to `outKind`.
///
/// If `skip` is not an index of `array`, nothing is left out. The length of the copy counts only the elements copied,
/// so a caller that fills the extra room must raise it, and must do both before the next GC point. A GC point. The
/// result is not rooted.
HPointer copySkipping(HPtr array, int64_t skip, uint32_t extra, uint32_t& outLen, uint32_t& outKind) {
    HPointer srcHP = Export::decode(array.toBits());
    StackRootGuard guard(&srcHP);

    ElmArray* src = static_cast<ElmArray*>(Allocator::resolveFast(srcHP));
    alloc::validateArrayKind(src, "JsArray copySkipping");
    uint32_t len = src->length;
    uint32_t kind = src->header.unboxed & 0x3;
    bool skipping = inRange(skip, len);

    HPointer result = alloc::allocArray(len - (skipping ? 1 : 0) + extra);
    src = static_cast<ElmArray*>(Allocator::resolveFast(srcHP));
    ElmArray* dst = static_cast<ElmArray*>(Allocator::resolveFast(result));

    uint32_t j = 0;
    for (uint32_t i = 0; i < len; i++) {
        if (skipping && i == skip) continue;
        dst->elements[j++] = src->elements[i];
    }
    dst->length = j;
    dst->header.unboxed = kind;
    outLen = len;
    outKind = kind;
    return result;
}

} // anonymous namespace

extern "C" {

HPtr Elm_Kernel_JsArray_empty() {
    HPointer arr = alloc::allocArray(0);
    return HPtr::fromBits(Export::encode(arr));
}

HPtr Elm_Kernel_JsArray_singleton(HPtr value) {
    return elm_array_singleton_box(value);
}

int64_t Elm_Kernel_JsArray_length(HPtr array) {
    uint64_t array_bits = array.toBits();
    void* ptr = Export::toPtr(array_bits);
    return static_cast<int64_t>(alloc::arrayLength(ptr));
}

HPtr Elm_Kernel_JsArray_unsafeGet(HPtr index_val, HPtr array) {
    return Elm_Kernel_JsArray_unsafeGet_Int(unboxInt(index_val), array);
}

HPtr Elm_Kernel_JsArray_unsafeSet(HPtr index_val, HPtr value, HPtr array) {
    int64_t idx = unboxInt(index_val);

    // The copy may collect, so the value is rooted across it.
    HPointer valHP = Export::decode(value.toBits());
    StackRootGuard guard(&valHP);

    uint32_t len, kind;
    HPointer result = copyForUnsafeSet(array, len, kind);
    ElmArray* dst = static_cast<ElmArray*>(Allocator::resolveFast(result));
    if (inRange(idx, len)) {
        dst->elements[idx] = (kind == 0) ? alloc::boxed(valHP) : JsArray::unboxByKind(valHP, kind);
    }

#if ECO_HEAP_VALIDATE
    if (kind == 0) {
        for (uint32_t i = 0; i < len; i++)
            alloc::validateNurseryHPtr(dst->elements[i].p);
    }
#endif

    return HPtr::fromBits(Export::encode(result));
}

HPtr Elm_Kernel_JsArray_push(HPtr value, HPtr array) {

    // The copy may collect, so the value is rooted across it.
    HPointer valHP = Export::decode(value.toBits());
    StackRootGuard guard(&valHP);

    uint32_t len, kind;
    HPointer result = copyAndExtendForPush(array, len, kind);
    ElmArray* dst = static_cast<ElmArray*>(Allocator::resolveFast(result));
    // The first element of an array decides its kind. A later one takes the kind the array has.
    Unboxable v = alloc::boxed(valHP);
    u8 k = (len == 0) ? alloc::arrayKindOf(v, 0) : static_cast<u8>(kind);
    dst->elements[len] = alloc::convertToKind(v, 0, k);
    dst->header.unboxed = k;

#if ECO_HEAP_VALIDATE
    if ((dst->header.unboxed & 0x3) == 0) {
        for (uint32_t i = 0; i <= len; i++)
            alloc::validateNurseryHPtr(dst->elements[i].p);
    }
#endif

    return HPtr::fromBits(Export::encode(result));
}

HPtr Elm_Kernel_JsArray_slice(HPtr start_val, HPtr end_val, HPtr array) {
    int64_t start = unboxInt(start_val);
    int64_t end = unboxInt(end_val);

    HPointer srcHP = Export::decode(array.toBits());
    StackRootGuard guard(&srcHP);

    ElmArray* src = static_cast<ElmArray*>(Allocator::resolveFast(srcHP));
    alloc::validateArrayKind(src, "JsArray slice");
    int64_t len = static_cast<int64_t>(src->length);

    if (start < 0) start += len;
    if (end < 0) end += len;
    if (start < 0) start = 0;
    if (end > len) end = len;
    if (start > end) start = end;

    int64_t newLen = end - start;
    HPointer result = alloc::allocArray(static_cast<size_t>(newLen));
    src = static_cast<ElmArray*>(Allocator::resolveFast(srcHP));
    ElmArray* dst = static_cast<ElmArray*>(Allocator::resolveFast(result));

    for (int64_t i = 0; i < newLen; i++) {
        dst->elements[i] = src->elements[start + i];
    }
    dst->length = static_cast<uint32_t>(newLen);
    dst->header.unboxed = src->header.unboxed;

#if ECO_HEAP_VALIDATE
    if ((dst->header.unboxed & 0x3) == 0) {
        for (int64_t i = 0; i < newLen; i++)
            alloc::validateNurseryHPtr(dst->elements[i].p);
    }
#endif

    return HPtr::fromBits(Export::encode(result));
}

HPtr Elm_Kernel_JsArray_appendN(HPtr n_val, HPtr dest, HPtr source) {
    uint32_t n = static_cast<uint32_t>(unboxInt(n_val));

    HPointer destHP = Export::decode(dest.toBits());
    HPointer srcHP  = Export::decode(source.toBits());
    StackRootGuard guard(&destHP, &srcHP);

    ElmArray* destArr = static_cast<ElmArray*>(Allocator::resolveFast(destHP));
    ElmArray* srcArr  = static_cast<ElmArray*>(Allocator::resolveFast(srcHP));
    alloc::validateArrayKind(destArr, "JsArray appendN (dest)");
    alloc::validateArrayKind(srcArr, "JsArray appendN (source)");

    uint32_t destLen = destArr->length;
    uint32_t srcLen = srcArr->length;
    // Elements are taken from `source` only until the result has `n`, so `n` is not the number to take from `source`.
    uint32_t available = (destLen < n) ? (n - destLen) : 0u;
    uint32_t toCopy = (available < srcLen) ? available : srcLen;
    uint32_t newLen = destLen + toCopy;

    HPointer result = alloc::allocArray(newLen);
    destArr = static_cast<ElmArray*>(Allocator::resolveFast(destHP));
    srcArr  = static_cast<ElmArray*>(Allocator::resolveFast(srcHP));
    ElmArray* resultArr = static_cast<ElmArray*>(Allocator::resolveFast(result));

    for (uint32_t i = 0; i < destLen; i++) {
        resultArr->elements[i] = destArr->elements[i];
    }
    for (uint32_t i = 0; i < toCopy; i++) {
        resultArr->elements[destLen + i] = srcArr->elements[i];
    }
    resultArr->length = newLen;
    // The kind comes from an array that gives elements to the result. The recorded kind of an empty array means
    // nothing, and with it raw Ints could end up in an array marked boxed.
    uint32_t destKind = destArr->header.unboxed & 0x3;
    uint32_t srcKind = srcArr->header.unboxed & 0x3;
    uint32_t resultKind;
    if (destLen == 0) {
        resultKind = srcKind;
    } else if (toCopy == 0) {
        resultKind = destKind;
    } else {
        assert(destKind == srcKind &&
               "JsArray.appendN: dest and src kinds disagree");
        resultKind = destKind;
    }
    resultArr->header.unboxed = resultKind;

#if ECO_HEAP_VALIDATE
    if (resultKind == 0) {
        for (uint32_t i = 0; i < newLen; i++)
            alloc::validateNurseryHPtr(resultArr->elements[i].p);
    }
#endif

    return HPtr::fromBits(Export::encode(result));
}

//===----------------------------------------------------------------------===//
// `initializeFromList`, and the functions that call a closure for each element
//===----------------------------------------------------------------------===//

HPtr Elm_Kernel_JsArray_initialize(HPtr size_val, HPtr offset_val, HPtr closure) {
    return initializeImpl(unboxInt(size_val), unboxInt(offset_val), closure, JsArray::kKeepElementKind);
}

HPtr Elm_Kernel_JsArray_initializeFromList(HPtr max_val, HPtr list) {
    uint32_t max = static_cast<uint32_t>(unboxInt(max_val));
    HPointer result = JsArray::initializeFromList(max, Export::decode(list.toBits()));
    return HPtr::fromBits(Export::encode(result));
}

HPtr Elm_Kernel_JsArray_map(HPtr closure, HPtr array) {
    return mapImpl(closure, array, /*indexed=*/false, 0, JsArray::kKeepElementKind);
}

HPtr Elm_Kernel_JsArray_indexedMap(HPtr closure, HPtr offset_val, HPtr array) {
    return mapImpl(closure, array, /*indexed=*/true, unboxInt(offset_val), JsArray::kKeepElementKind);
}

/// Returns the result of folding `closure` over the elements of `array`, starting from the accumulator `acc`. The
/// order is first to last if `forward` is true, and last to first otherwise.
///
/// `acc` is boxed, and so is the result. In between, each call gets the accumulator in the slot kind of the previous
/// call's result. If two arguments exactly fill `closure`, and it takes and returns the accumulator raw, the
/// accumulator is boxed at most once, at the end. That box aborts the process unless boxes are allowed
/// (`BoxPolicy.hpp`). A GC point.
static HPtr foldImpl(HPtr closure, HPtr acc, HPtr array, bool forward) {
    auto& allocator = Allocator::instance();
    HPointer srcHP = Export::decode(array.toBits());
    HPointer accHP = Export::decode(acc.toBits());
    HPointer closureHP = Export::decode(closure.toBits());

    uint32_t len;
    uint32_t srcKind;
    {
        ElmArray* src0 = static_cast<ElmArray*>(Allocator::resolveFast(srcHP));
        alloc::validateArrayKind(src0, "JsArray map/fold");
        len = src0->length;
        srcKind = src0->header.unboxed & 0x3;
    }

    // `DirectCall` converts nothing. So the closure must take the element in the array's kind or boxed, and must take
    // the accumulator in the kind in which it returns it.
    {
        StackRootGuard dcRoots(&srcHP, &accHP, &closureHP);
        Elm::DirectCall dc(&closureHP, 2);
        const uint32_t ek = dc.ok() ? dc.argKind(0) : 0;
        if (dc.ok() && dc.argKind(1) == dc.resultKind() && (ek == srcKind || ek == 0)) {
            const uint32_t ak = dc.resultKind();
            uint64_t a = Elm::DirectCall::unbox(Export::encode(accHP), ak);
            for (uint32_t step = 0; step < len; ++step) {
                uint32_t idx = forward ? step : (len - 1 - step);
                uint64_t elem;
                if (srcKind == 0) {
                    elem = Export::encode(static_cast<ElmArray*>(Allocator::resolveFast(srcHP))->elements[idx].p);
                } else if (ek == srcKind) {
                    Unboxable u = static_cast<ElmArray*>(Allocator::resolveFast(srcHP))->elements[idx];
                    elem = (srcKind == 3) ? (static_cast<uint64_t>(u.i) & 0xFFFFFFFFu) : static_cast<uint64_t>(u.i);
                } else {
                    // Boxing is a GC point. A boxed accumulator is safe, because it is read from the rooted `accHP`
                    // below.
                    Unboxable u = static_cast<ElmArray*>(Allocator::resolveFast(srcHP))->elements[idx];
                    // The box aborts the process unless boxes are allowed (`BoxPolicy.hpp`).
                    elem = Export::encode(alloc::boxElement(u, srcKind));
                }
                uint64_t args[2] = { elem, ak == 0 ? Export::encode(accHP) : a };
                a = dc.call(args);
                if (ak == 0) accHP = Export::decode(a);
            }
            if (ak == 0) return HPtr::fromBits(Export::encode(accHP));
            return HPtr::fromBits(Elm::DirectCall::box(a, ak));
        }
    }

    // The accumulator and its slot kind. A boxed accumulator is also kept in `accHP`, which is rooted, and `accBits`
    // is read again from there before each call. A raw one is only in `accBits`, and `accHP` is then out of date.
    uint64_t accBits = Export::encode(accHP);
    uint8_t  accKind = 0;
    ResultSlot slot{};
    StackRootGuard loopRoots(&srcHP, &accHP, &closureHP);
    auto& rs = allocator.getRootSet();
    size_t accRoot = rs.stackRangePoint();

    for (uint32_t step = 0; step < len; ++step) {
        uint32_t idx = forward ? step : (len - 1 - step);
        ElmArray* src = static_cast<ElmArray*>(Allocator::resolveFast(srcHP));
        // The element goes in the array's kind. The runtime converts it if the closure takes another.
        uint64_t elem = (srcKind != 0) ? static_cast<uint64_t>(src->elements[idx].i)
                                       : Export::encode(src->elements[idx].p);
        if (accKind == 0) accBits = Export::encode(accHP);

        uint8_t resultKind = callBinaryFoldClosureTyped(
            closureHP, elem, static_cast<uint8_t>(srcKind), accBits, accKind, &slot);

        // Drops any root ranges pushed since `accRoot` was taken. The roots of `loopRoots` are older and stay, so
        // `accHP` is still rooted when a boxed result is stored in it.
        rs.restoreStackRangePoint(accRoot);
        accKind = resultKind;
        switch (resultKind) {
            case 0:
                accHP = Export::decode(slot.p.toBits());
                accBits = Export::encode(accHP);
                break;
            case 1: accBits = static_cast<uint64_t>(slot.i); break;
            case 2: std::memcpy(&accBits, &slot.f, sizeof(uint64_t)); break;
            default: accBits = static_cast<uint64_t>(slot.c); break;
        }
    }

    if (accKind == 0) {
        return HPtr::fromBits(accBits);
    }
    Unboxable u;
    switch (accKind) {
        case 1: u.i = static_cast<int64_t>(accBits); break;
        case 2: std::memcpy(&u.f, &accBits, sizeof(double)); break;
        default: u = alloc::unboxedChar(static_cast<u32>(accBits)); break;
    }
    // The box aborts the process unless boxes are allowed (`BoxPolicy.hpp`).
    HPointer boxed = alloc::boxElement(u, accKind);
    return HPtr::fromBits(Export::encode(boxed));
}

HPtr Elm_Kernel_JsArray_foldl(HPtr closure, HPtr acc, HPtr array) {
    return foldImpl(closure, acc, array, /*forward=*/true);
}

HPtr Elm_Kernel_JsArray_foldr(HPtr closure, HPtr acc, HPtr array) {
    return foldImpl(closure, acc, array, /*forward=*/false);
}

//===----------------------------------------------------------------------===//
// The `elm_array_*` helpers. All but `elm_array_append_n` are here; it is at the end of the file.
//===----------------------------------------------------------------------===//

HPtr elm_array_empty() {
    HPointer arr = alloc::allocArray(0);
    return HPtr::fromBits(Export::encode(arr));
}

HPtr elm_array_singleton_int(int64_t v) {
    HPointer arr = alloc::allocArray(1);
    void* arrObj = Allocator::resolveFast(arr);
    Unboxable u; u.i = v;
    alloc::arrayPushKind(arrObj, u, 1);
    return HPtr::fromBits(Export::encode(arr));
}

HPtr elm_array_singleton_float(double v) {
    HPointer arr = alloc::allocArray(1);
    void* arrObj = Allocator::resolveFast(arr);
    Unboxable u; u.f = v;
    alloc::arrayPushKind(arrObj, u, 2);
    return HPtr::fromBits(Export::encode(arr));
}

// The upper 32 bits of a Char argument are unspecified, so they are cleared here and in the other functions that take
// one (`KernelExports.h`).
HPtr elm_array_singleton_char(uint64_t v_raw) {
    HPointer arr = alloc::allocArray(1);
    void* arrObj = Allocator::resolveFast(arr);
    Unboxable u = alloc::unboxedChar(static_cast<u32>(v_raw & 0xFFFFFFFFu));
    alloc::arrayPushKind(arrObj, u, 3);
    return HPtr::fromBits(Export::encode(arr));
}

HPtr elm_array_singleton_box(HPtr value) {
    uint64_t value_bits = value.toBits();
    // The allocation may collect, so the value is rooted across it.
    HPointer hp = Export::decode(value_bits);
    StackRootGuard guard(&hp);
    HPointer arr = alloc::allocArray(1);
    void* arrObj = Allocator::resolveFast(arr);
    alloc::arrayPushConverted(arrObj, alloc::boxed(hp), 0);
    return HPtr::fromBits(Export::encode(arr));
}

// The three raw pushes set the kind of the copy with `bindPrimitiveKind`, unless `array` has elements of that kind
// already.
HPtr elm_array_push_int(int64_t v, HPtr array) {
    uint32_t len, kind;
    HPointer result = copyAndExtendForPush(array, len, kind);
    void* dstPtr = Allocator::resolveFast(result);
    ElmArray* dst = static_cast<ElmArray*>(dstPtr);
    if (kind != 1 || len == 0) bindPrimitiveKind(dst, len, kind, 1);
    dst->elements[len].i = v;
    return HPtr::fromBits(Export::encode(result));
}

HPtr elm_array_push_float(double v, HPtr array) {
    uint32_t len, kind;
    HPointer result = copyAndExtendForPush(array, len, kind);
    void* dstPtr = Allocator::resolveFast(result);
    ElmArray* dst = static_cast<ElmArray*>(dstPtr);
    if (kind != 2 || len == 0) bindPrimitiveKind(dst, len, kind, 2);
    dst->elements[len].f = v;
    return HPtr::fromBits(Export::encode(result));
}

HPtr elm_array_push_char(uint64_t v_raw, HPtr array) {
    uint32_t len, kind;
    HPointer result = copyAndExtendForPush(array, len, kind);
    void* dstPtr = Allocator::resolveFast(result);
    ElmArray* dst = static_cast<ElmArray*>(dstPtr);
    if (kind != 3 || len == 0) bindPrimitiveKind(dst, len, kind, 3);
    dst->elements[len] = alloc::unboxedChar(static_cast<u32>(v_raw & 0xFFFFFFFFu));
    return HPtr::fromBits(Export::encode(result));
}

HPtr elm_array_push_box(HPtr value, HPtr array) {
    HPointer valHP = Export::decode(value.toBits());
    HPointer srcHP = Export::decode(array.toBits());
    StackRootGuard guard(&srcHP, &valHP);

    ElmArray* src0 = static_cast<ElmArray*>(Allocator::resolveFast(srcHP));
    alloc::validateArrayKind(src0, "elm_array_push_box");
    uint32_t len = src0->length;
    HPointer result = alloc::allocArray(len + 1);
    ElmArray* src = static_cast<ElmArray*>(Allocator::resolveFast(srcHP));
    ElmArray* dst = static_cast<ElmArray*>(Allocator::resolveFast(result));
    for (uint32_t i = 0; i < len; i++) dst->elements[i] = src->elements[i];
    dst->length = len + 1;
    // The first element of an array decides its kind. A later one takes the kind the array has.
    Unboxable v = alloc::boxed(valHP);
    u8 k = (len == 0) ? alloc::arrayKindOf(v, 0) : static_cast<u8>(src->header.unboxed & 0x3);
    dst->header.unboxed = k;
    dst->elements[len] = alloc::convertToKind(v, 0, k);

#if ECO_HEAP_VALIDATE
    if (k == 0) {
        for (uint32_t i = 0; i <= len; i++)
            alloc::validateNurseryHPtr(dst->elements[i].p);
    }
#endif

    return HPtr::fromBits(Export::encode(result));
}

HPtr elm_array_slice(int64_t start, int64_t end, HPtr array) {
    HPointer srcHP = Export::decode(array.toBits());
    StackRootGuard guard(&srcHP);

    ElmArray* src = static_cast<ElmArray*>(Allocator::resolveFast(srcHP));
    alloc::validateArrayKind(src, "JsArray slice");
    int64_t len = static_cast<int64_t>(src->length);

    if (start < 0) start += len;
    if (end < 0) end += len;
    if (start < 0) start = 0;
    if (end > len) end = len;
    if (start > end) start = end;

    int64_t newLen = end - start;
    HPointer result = alloc::allocArray(static_cast<size_t>(newLen));
    src = static_cast<ElmArray*>(Allocator::resolveFast(srcHP));
    ElmArray* dst = static_cast<ElmArray*>(Allocator::resolveFast(result));

    for (int64_t i = 0; i < newLen; i++) {
        dst->elements[i] = src->elements[start + i];
    }
    dst->length = static_cast<uint32_t>(newLen);
    dst->header.unboxed = src->header.unboxed;

#if ECO_HEAP_VALIDATE
    if ((dst->header.unboxed & 0x3) == 0) {
        for (int64_t i = 0; i < newLen; i++)
            alloc::validateNurseryHPtr(dst->elements[i].p);
    }
#endif

    return HPtr::fromBits(Export::encode(result));
}

//===----------------------------------------------------------------------===//
// The suffixed variants, and the two functions that elm/core does not have
//===----------------------------------------------------------------------===//

HPtr Elm_Kernel_JsArray_singleton_Int  (int64_t  v) { return elm_array_singleton_int(v); }
HPtr Elm_Kernel_JsArray_singleton_Float(double   v) { return elm_array_singleton_float(v); }
HPtr Elm_Kernel_JsArray_singleton_Char (uint64_t v_raw) { return elm_array_singleton_char(v_raw); }

HPtr Elm_Kernel_JsArray_push_Int  (int64_t  v, HPtr array) { return elm_array_push_int(v, array); }
HPtr Elm_Kernel_JsArray_push_Float(double   v, HPtr array) { return elm_array_push_float(v, array); }
HPtr Elm_Kernel_JsArray_push_Char (uint64_t v_raw, HPtr array) { return elm_array_push_char(v_raw, array); }

HPtr Elm_Kernel_JsArray_slice_Int(int64_t start, int64_t end, HPtr array) {
    return elm_array_slice(start, end, array);
}

HPtr Elm_Kernel_JsArray_appendN_Int(int64_t n, HPtr dest, HPtr source) {
    return elm_array_append_n(n, dest, source);
}

HPtr Elm_Kernel_JsArray_unsafeGet_Int(int64_t idx, HPtr array) {
    uint64_t array_bits = array.toBits();
    void* ptr = Export::toPtr(array_bits);
    ElmArray* arr = static_cast<ElmArray*>(ptr);
    alloc::validateArrayKind(arr, "JsArray unsafeGet");
    assert(inRange(idx, arr->length) && "JsArray.unsafeGet: index out of range");
    Unboxable val = alloc::arrayGet(ptr, static_cast<size_t>(idx));

    uint32_t kind = arr->header.unboxed & 0x3;
    if (kind != 0) {
        // The box aborts the process unless boxes are allowed (`BoxPolicy.hpp`). Compiled code normally reads the
        // elements of such an array inline instead of calling this function.
        return HPtr::fromBits(Export::encode(alloc::boxElement(val, kind)));
    } else {
        return HPtr::fromBits(Export::encode(val.p));
    }
}

HPtr Elm_Kernel_JsArray_unsafeSet_Int(int64_t idx, int64_t value, HPtr array) {
    uint32_t len, kind;
    HPointer result = copyForUnsafeSet(array, len, kind);
    void* dstPtr = Allocator::resolveFast(result);
    ElmArray* dst = static_cast<ElmArray*>(dstPtr);
    bindPrimitiveKind(dst, len, kind, 1);
    if (inRange(idx, len)) dst->elements[idx].i = value;
    return HPtr::fromBits(Export::encode(result));
}

HPtr Elm_Kernel_JsArray_unsafeSet_Float(int64_t idx, double value, HPtr array) {
    uint32_t len, kind;
    HPointer result = copyForUnsafeSet(array, len, kind);
    void* dstPtr = Allocator::resolveFast(result);
    ElmArray* dst = static_cast<ElmArray*>(dstPtr);
    bindPrimitiveKind(dst, len, kind, 2);
    if (inRange(idx, len)) dst->elements[idx].f = value;
    return HPtr::fromBits(Export::encode(result));
}

HPtr Elm_Kernel_JsArray_unsafeSet_Char(int64_t idx, uint64_t value_raw, HPtr array) {
    uint32_t len, kind;
    HPointer result = copyForUnsafeSet(array, len, kind);
    void* dstPtr = Allocator::resolveFast(result);
    ElmArray* dst = static_cast<ElmArray*>(dstPtr);
    bindPrimitiveKind(dst, len, kind, 3);
    if (inRange(idx, len))
        dst->elements[idx] = alloc::unboxedChar(static_cast<u32>(value_raw & 0xFFFFFFFFu));
    return HPtr::fromBits(Export::encode(result));
}

// `unsafeInsert` and `removeIndex` serve eco/system, which edits the nodes of its hash tries with them. JavaScript
// builds use the functions in `compiler/kernel-overrides/JsArrayEdit.js` instead, which do not handle an index
// outside the array as these do. `unsafeInsert` has no variants that take the value raw.
HPtr Elm_Kernel_JsArray_unsafeInsert(int64_t index, HPtr value, HPtr array) {
    HPointer valHP = Export::decode(value.toBits());
    StackRootGuard guard(&valHP);

    uint32_t len, kind;
    HPointer result = copySkipping(array, -1, 1, len, kind);
    ElmArray* dst = static_cast<ElmArray*>(Allocator::resolveFast(result));
    uint32_t at = index < 0 ? 0 : (static_cast<uint64_t>(index) > len ? len : static_cast<uint32_t>(index));
    for (uint32_t i = len; i > at; i--) {
        dst->elements[i] = dst->elements[i - 1];
    }
    uint32_t k = (len == 0) ? alloc::arrayKindOf(alloc::boxed(valHP), 0) : kind;
    dst->elements[at] = alloc::convertToKind(alloc::boxed(valHP), 0, static_cast<u8>(k));
    dst->header.unboxed = k;
    dst->length = len + 1;

#if ECO_HEAP_VALIDATE
    if (k == 0) {
        for (uint32_t i = 0; i <= len; i++)
            alloc::validateNurseryHPtr(dst->elements[i].p);
    }
#endif

    return HPtr::fromBits(Export::encode(result));
}

HPtr Elm_Kernel_JsArray_removeIndex(int64_t index, HPtr array) {
    uint32_t len, kind;
    HPointer result = copySkipping(array, index, 0, len, kind);
    return HPtr::fromBits(Export::encode(result));
}

HPtr Elm_Kernel_JsArray_initialize_Int(int64_t size, int64_t offset, HPtr closure) {
    return initializeImpl(size, offset, closure, JsArray::kKeepElementKind);
}

HPtr Elm_Kernel_JsArray_initializeFromList_Int(int64_t max, HPtr list) {
    HPointer result = JsArray::initializeFromList(static_cast<uint32_t>(max),
                                                  Export::decode(list.toBits()));
    return HPtr::fromBits(Export::encode(result));
}

HPtr Elm_Kernel_JsArray_indexedMap_Int(HPtr closure, int64_t offset, HPtr array) {
    return mapImpl(closure, array, /*indexed=*/true, offset, JsArray::kKeepElementKind);
}

// The variants for one element type. The last argument of each call below is the slot kind of the elements: 1 Int, 2
// Float, 3 Char.
HPtr Elm_Kernel_JsArray_map_Int  (HPtr closure, HPtr array) { return mapImpl(closure, array, false, 0, 1); }
HPtr Elm_Kernel_JsArray_map_Float(HPtr closure, HPtr array) { return mapImpl(closure, array, false, 0, 2); }
HPtr Elm_Kernel_JsArray_map_Char (HPtr closure, HPtr array) { return mapImpl(closure, array, false, 0, 3); }

HPtr Elm_Kernel_JsArray_indexedMap_Int_Int(HPtr closure, int64_t offset, HPtr array) {
    return mapImpl(closure, array, true, offset, 1);
}
HPtr Elm_Kernel_JsArray_indexedMap_Int_Float(HPtr closure, int64_t offset, HPtr array) {
    return mapImpl(closure, array, true, offset, 2);
}
HPtr Elm_Kernel_JsArray_indexedMap_Int_Char(HPtr closure, int64_t offset, HPtr array) {
    return mapImpl(closure, array, true, offset, 3);
}

HPtr Elm_Kernel_JsArray_initialize_Int_Int(int64_t size, int64_t offset, HPtr closure) {
    return initializeImpl(size, offset, closure, 1);
}
HPtr Elm_Kernel_JsArray_initialize_Int_Float(int64_t size, int64_t offset, HPtr closure) {
    return initializeImpl(size, offset, closure, 2);
}
HPtr Elm_Kernel_JsArray_initialize_Int_Char(int64_t size, int64_t offset, HPtr closure) {
    return initializeImpl(size, offset, closure, 3);
}

HPtr Elm_Kernel_JsArray_initializeFromList_Int_Int(int64_t max, HPtr list) {
    return HPtr::fromBits(Export::encode(
        JsArray::initializeFromList(static_cast<uint32_t>(max), Export::decode(list.toBits()), 1)));
}
HPtr Elm_Kernel_JsArray_initializeFromList_Int_Float(int64_t max, HPtr list) {
    return HPtr::fromBits(Export::encode(
        JsArray::initializeFromList(static_cast<uint32_t>(max), Export::decode(list.toBits()), 2)));
}
HPtr Elm_Kernel_JsArray_initializeFromList_Int_Char(int64_t max, HPtr list) {
    return HPtr::fromBits(Export::encode(
        JsArray::initializeFromList(static_cast<uint32_t>(max), Export::decode(list.toBits()), 3)));
}

HPtr elm_array_append_n(int64_t n_signed, HPtr dest, HPtr source) {
    uint32_t n = static_cast<uint32_t>(n_signed);

    HPointer destHP = Export::decode(dest.toBits());
    HPointer srcHP  = Export::decode(source.toBits());
    StackRootGuard guard(&destHP, &srcHP);

    ElmArray* destArr = static_cast<ElmArray*>(Allocator::resolveFast(destHP));
    ElmArray* srcArr  = static_cast<ElmArray*>(Allocator::resolveFast(srcHP));
    alloc::validateArrayKind(destArr, "JsArray appendN (dest)");
    alloc::validateArrayKind(srcArr, "JsArray appendN (source)");

    uint32_t destLen = destArr->length;
    uint32_t srcLen = srcArr->length;
    uint32_t available = (destLen < n) ? (n - destLen) : 0u;
    uint32_t toCopy = (available < srcLen) ? available : srcLen;
    uint32_t newLen = destLen + toCopy;

    HPointer result = alloc::allocArray(newLen);
    destArr = static_cast<ElmArray*>(Allocator::resolveFast(destHP));
    srcArr  = static_cast<ElmArray*>(Allocator::resolveFast(srcHP));
    ElmArray* resultArr = static_cast<ElmArray*>(Allocator::resolveFast(result));

    for (uint32_t i = 0; i < destLen; i++) {
        resultArr->elements[i] = destArr->elements[i];
    }
    for (uint32_t i = 0; i < toCopy; i++) {
        resultArr->elements[destLen + i] = srcArr->elements[i];
    }
    resultArr->length = newLen;
    uint32_t destKind = destArr->header.unboxed & 0x3;
    uint32_t srcKind = srcArr->header.unboxed & 0x3;
    uint32_t resultKind;
    if (destLen == 0) {
        resultKind = srcKind;
    } else if (toCopy == 0) {
        resultKind = destKind;
    } else {
        assert(destKind == srcKind &&
               "elm_array_append_n: dest and src kinds disagree");
        resultKind = destKind;
    }
    resultArr->header.unboxed = resultKind;

#if ECO_HEAP_VALIDATE
    if (resultKind == 0) {
        for (uint32_t i = 0; i < newLen; i++)
            alloc::validateNurseryHPtr(resultArr->elements[i].p);
    }
#endif

    return HPtr::fromBits(Export::encode(result));
}

} // extern "C"
