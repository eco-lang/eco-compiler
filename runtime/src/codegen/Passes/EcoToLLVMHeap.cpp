//===- EcoToLLVMHeap.cpp - Heap operation lowering patterns ---------------===//
//
// Native code builds and reads heap objects itself where it can, because a runtime call for each object and field would
// cost too much. This file holds the conversion patterns for the eco operations that box and unbox values, that
// allocate, build and read lists, tuples, records and customs, and for a few on Strings and lists. `eco.unbox` and the
// constructions and projections of lists, tuples, records and customs become such code where possible. The others are
// plain runtime calls: `eco.box` (except of a Bool, which becomes a constant), `eco.allocate`, `eco.allocate_string`,
// the append of Strings and of lists, and the conversion of an Int or Float to a String. `populateEcoHeapPatterns` adds
// the patterns. `lowerAllocGroups`, also here, is a separate step that runs before the pattern conversion.
//
// A field of an object is one 64-bit word, 8-byte aligned: a slot. An Int (i64), Float (f64) or Char (i32) is stored in
// its slot unboxed, as its own bits. Every other value is stored boxed: the slot holds a heap pointer or an embedded
// constant, a word that has the form of a pointer but names no object. A Bool is always the constant True or False. A
// tuple, record or custom records the slot kind of each field (0 boxed, 1 Int, 2 Float, 3 Char), and a cons cell that
// of its head, so that the collector knows which slots hold pointers. The tail of a cons cell is always boxed. For a
// record or custom the kinds are worked out here from the types the operands had before conversion. For a tuple or cons
// cell they are copied from an attribute that the op's verifier has checked against those types.
//
// An object is allocated in one of three ways:
//
// 1. Inline. When `inlineAllocEnabled()`, a cons cell, a tuple, and a record or custom of at most 4096 bytes that
//    `lowerAllocGroups` has not already lowered get their memory from `__eco_alloc_inline`. That is a marker, a call
//    that the backend replaces with inline code that may collect if the nursery has no room. The header word is a
//    constant and the fields are stored directly.
// 2. By an allocation function of the runtime (`eco_alloc_*`, `eco_allocate`). The call may collect. LLVM's statepoint
//    pass, RS4GC, makes it a safepoint because the function is not marked gc-leaf, the mark of a function that never
//    collects. The fields of a cons cell, tuple, record or custom are stored afterwards.
// 3. In an allocation group, a run of allocations that EcoGCPrepare has marked to be made together.
//    `lowerAllocGroups` requests one region for the members it lowers and initialises each object in its part of it.
//    Members that it leaves in place, such as those of a group in a nested block, are allocated in way 1 or 2.
//
// A fresh object, one allocated since the last call that can collect, may be written directly, as no collection has
// seen it. A field of any other object is read by a runtime call, through one of the markers `__eco_list_head_inline`
// and `__eco_list_tail_inline`, or, in most cases, inline through the `__eco_resolve_fwd` marker. The backend replaces
// `__eco_resolve_fwd` with its operand, so the read is a plain load; `inlineResolvedBase` says what the marker is for.
//
// A list, tuple, record or custom need not be a heap object. As a value-level aggregate it is an LLVM struct, and
// projecting from it is an `extractvalue`.
//
//===----------------------------------------------------------------------===//

#include "EcoToLLVMInternal.h"
#include "../dialect/EcoDialect.h"
#include "../dialect/EcoOps.h"
#include "../../allocator/Heap.hpp"

#include "mlir/Dialect/ControlFlow/IR/ControlFlowOps.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"

using namespace mlir;
using namespace eco;
using namespace eco::detail;

// The layout constants that generated code relies on are written out in EcoToLLVMInternal.h and must equal the
// runtime's in Heap.hpp. The assertions below compare many of them, but not all. Among those not compared are
// the field offsets in `layout`; `ConstantTag`, which check-ctor-tags.sh compares; and the bit positions of the header
// fields, because the packing of bit-fields is left to the compiler. HPointerLayoutTest checks the positions of the
// tag, `unboxed` and `size` at run time, against its own copy of the formula, but not of `refcount` and `builder`.
static_assert(eco::detail::value_enc::TagStringSlice == Elm::Tag_StringSlice &&
                  eco::detail::value_enc::TagStringUtf8View == Elm::Tag_StringUtf8View &&
                  eco::detail::value_enc::TagStringUtf8Leaf == Elm::Tag_StringUtf8Leaf &&
                  offsetof(Elm::ElmStringSlice, base) == 8 && offsetof(Elm::ElmStringSlice, offset) == 16 &&
                  offsetof(Elm::ElmStringSlice, hashSlot) == 20 && sizeof(Elm::ElmStringSlice) == 24 &&
                  offsetof(Elm::ElmStringUtf8View, base) == 8 && offsetof(Elm::ElmStringUtf8View, offset) == 16 &&
                  offsetof(Elm::ElmStringUtf8View, hashSlot) == 20,
              "String slice / UTF-8 view layout moved; eco.string.rest_view builds them (plans/native-vs-js-gaps.md N5)");
static_assert(eco::detail::value_enc::TagStringUtf8Leaf == Elm::Tag_StringUtf8Leaf &&
                  offsetof(Elm::ElmStringUtf8Leaf, bytes) == 8,
              "UTF-8 leaf layout moved; eco.span.alloc eco.small_u8 builds it (plans/native-vs-js-gaps.md N6)");
static_assert(eco::detail::value_enc::TagConsChunk == Elm::Tag_ConsChunk &&
                  eco::detail::value_enc::TagListBacking == Elm::Tag_ListBacking,
              "Tag_ConsChunk / Tag_ListBacking moved; the List templates build them (plans/eco-span-05)");
static_assert(offsetof(Elm::ListBacking, hd) == 8 && offsetof(Elm::ListBacking, elems) == 16 &&
                  offsetof(Elm::ConsChunk, backing) == 8 && offsetof(Elm::ConsChunk, offset) == 16 &&
                  offsetof(Elm::ConsChunk, len) == 20 && offsetof(Elm::ConsChunk, next) == 24 &&
                  sizeof(Elm::ConsChunk) == 32 && offsetof(Elm::Cons, tail) == 16,
              "a list node's layout moved; SpanToLLVM's List node lowerings read it (plans/eco-span-05)");
static_assert(eco::detail::value_enc::TagForward == Elm::Tag_Forward,
              "value_enc::TagForward out of sync with Elm::Tag_Forward");
static_assert(eco::detail::value_enc::TagBits == TAG_BITS,
              "value_enc::TagBits out of sync with TAG_BITS");
// The header words of inline cons cells and customs are composed from these tags.
static_assert(eco::detail::value_enc::TagCons == Elm::Tag_Cons,
              "value_enc::TagCons out of sync with Elm::Tag_Cons");
static_assert(eco::detail::value_enc::TagCustom == Elm::Tag_Custom,
              "value_enc::TagCustom out of sync with Elm::Tag_Custom");
// The word of a null-cons constant, which stands for a constructor without fields, is built and decoded from these.
static_assert(eco::detail::value_enc::NullConsShift == NULL_CONS_SHIFT,
              "value_enc::NullConsShift out of sync with NULL_CONS_SHIFT");
static_assert(eco::detail::value_enc::NullConsMax == NULL_CONS_MAX,
              "value_enc::NullConsMax out of sync with NULL_CONS_MAX");
static_assert(eco::detail::value_enc::NullCons == Elm::Const_NullCons,
              "value_enc::NullCons out of sync with Elm::Const_NullCons");
// The number of slot kinds in the word after the header of a custom and of a record.
static_assert(eco::detail::layout::CustomHdrSlots == Elm::CUSTOM_HDR_SLOTS);
static_assert(eco::detail::layout::RecordHdrSlots == Elm::RECORD_HDR_SLOTS);
// The size of a flat UTF-16 String without the hash-slot flag, at sample lengths. Most are around the length from which
// every such String has a 4-byte hash slot.
static_assert(eco::detail::layout::StringHashSlotMinUnits == Elm::kStringHashSlotMinUnits);
static_assert(eco::detail::layout::utf16StringByteSize(1) == Elm::flatStringByteSize(1, 2) &&
              eco::detail::layout::utf16StringByteSize(31) == Elm::flatStringByteSize(31, 2) &&
              eco::detail::layout::utf16StringByteSize(32) == Elm::flatStringByteSize(32, 2) &&
              eco::detail::layout::utf16StringByteSize(33) == Elm::flatStringByteSize(33, 2) &&
              eco::detail::layout::utf16StringByteSize(34) == Elm::flatStringByteSize(34, 2) &&
              eco::detail::layout::utf16StringByteSize(35) == Elm::flatStringByteSize(35, 2) &&
              eco::detail::layout::utf16StringByteSize(1000) == Elm::flatStringByteSize(1000, 2));
// The number of slot kinds in an extension kind word. The widest record and custom must also stay below 32 KiB, the
// size that an allocation group must stay below (`GroupLargeObjectThreshold` in EcoGCPrepare.cpp).
static_assert(eco::detail::layout::SlotsPerExtWord == Elm::SLOTS_PER_EXT_WORD);
static_assert(eco::detail::layout::recordByteSize(Elm::RECORD_MAX_FIELDS) < 32 * 1024,
              "wide records must stay below GroupLargeObjectThreshold (young, no barrier needed)");
static_assert(eco::detail::layout::customByteSize(Elm::CUSTOM_MAX_FIELDS) < 32 * 1024,
              "wide customs must stay below GroupLargeObjectThreshold (young, no barrier needed)");
// More object tags. The header words of inline allocations are composed from those of tuples, records and closures.
static_assert(eco::detail::value_enc::TagInt == Elm::Tag_Int,
              "value_enc::TagInt out of sync with Elm::Tag_Int");
static_assert(eco::detail::value_enc::TagFloat == Elm::Tag_Float,
              "value_enc::TagFloat out of sync with Elm::Tag_Float");
static_assert(eco::detail::value_enc::TagChar == Elm::Tag_Char,
              "value_enc::TagChar out of sync with Elm::Tag_Char");
static_assert(eco::detail::value_enc::TagTuple2 == Elm::Tag_Tuple2,
              "value_enc::TagTuple2 out of sync with Elm::Tag_Tuple2");
static_assert(eco::detail::value_enc::TagTuple3 == Elm::Tag_Tuple3,
              "value_enc::TagTuple3 out of sync with Elm::Tag_Tuple3");
static_assert(eco::detail::value_enc::TagRecord == Elm::Tag_Record,
              "value_enc::TagRecord out of sync with Elm::Tag_Record");
static_assert(eco::detail::value_enc::TagClosure == Elm::Tag_Closure,
              "value_enc::TagClosure out of sync with Elm::Tag_Closure");
// Object sizes from `layout`, among them those that inline allocations use.
static_assert(eco::detail::layout::Tuple2Size == sizeof(Elm::Tuple2) &&
              eco::detail::layout::Tuple3Size == sizeof(Elm::Tuple3) &&
              eco::detail::layout::ConsSize == sizeof(Elm::Cons) &&
              eco::detail::layout::BoxedPrimSize == sizeof(Elm::ElmInt) &&
              eco::detail::layout::BoxedPrimSize == sizeof(Elm::ElmFloat) &&
              eco::detail::layout::BoxedPrimSize == sizeof(Elm::ElmChar) &&
              eco::detail::layout::RecordBaseSize == sizeof(Elm::Record) &&
              eco::detail::layout::CustomBaseSize == sizeof(Elm::Custom) &&
              eco::detail::layout::ClosureBaseSize == sizeof(Elm::Closure),
              "inline-alloc layout:: sizes drifted from Heap.hpp");

namespace {

// Declared here for `ListConstructOpLowering`.
static Value widenFieldToI64(Value val, Location loc,
                             ConversionPatternRewriter &rewriter);

//===----------------------------------------------------------------------===//
// Inline heap reads
//===----------------------------------------------------------------------===//

/// Returns `hptr` passed through the `__eco_resolve_fwd` marker, for use as the base of a heap read.
///
/// `hptr` must point to a heap object, not be an embedded constant. This emits what `inlineResolvedBase` emits.
static Value emitResolvedBase(Value hptr, Location loc,
                              ConversionPatternRewriter &rewriter,
                              const EcoRuntime &runtime) {
    auto marker = runtime.getOrCreateResolveFwdMarker(rewriter);
    return LLVM::CallOp::create(rewriter, loc, marker, ValueRange{hptr})
        .getResult();
}

/// Returns a `ptr addrspace(1)` to byte `byteOffset`, an i64, of the heap object `hptr`.
static Value emitInlineFieldPtr(Value hptr, Value byteOffset, Location loc,
                                ConversionPatternRewriter &rewriter,
                                const EcoRuntime &runtime) {
    auto *ctx = rewriter.getContext();
    auto i8Ty = IntegerType::get(ctx, 8);
    auto hptrTy = getHPtrLLVMType(*ctx);
    Value base = emitResolvedBase(hptr, loc, rewriter, runtime);
    return LLVM::GEPOp::create(rewriter, loc, hptrTy, i8Ty, base,
                                        ValueRange{byteOffset});
}

/// Returns the boxed value in the slot at byte `offsetBytes` of the heap object `hptr`, as a `ptr addrspace(1)`.
static Value emitInlineBoxedLoad(Value hptr, int64_t offsetBytes, Location loc,
                                 ConversionPatternRewriter &rewriter,
                                 const EcoRuntime &runtime) {
    auto *ctx = rewriter.getContext();
    auto i64Ty = IntegerType::get(ctx, 64);
    auto offset = LLVM::ConstantOp::create(rewriter, loc, i64Ty, offsetBytes);
    Value fieldPtr = emitInlineFieldPtr(hptr, offset, loc, rewriter, runtime);
    Value loaded = LLVM::LoadOp::create(rewriter, loc, i64Ty, fieldPtr,
                                                 layout::Alignment);
    return heapLoadI64ToValue(rewriter, loc, loaded);
}

/// Returns the unboxed value in the slot at byte `offsetBytes` of the heap object `hptr`, loaded as a `primTy`: i64,
/// f64 or i32.
static Value emitInlinePrimLoad(Value hptr, int64_t offsetBytes, Type primTy,
                                Location loc,
                                ConversionPatternRewriter &rewriter,
                                const EcoRuntime &runtime) {
    auto *ctx = rewriter.getContext();
    auto i64Ty = IntegerType::get(ctx, 64);
    auto offset = LLVM::ConstantOp::create(rewriter, loc, i64Ty, offsetBytes);
    Value fieldPtr = emitInlineFieldPtr(hptr, offset, loc, rewriter, runtime);
    return LLVM::LoadOp::create(rewriter, loc, primTy, fieldPtr,
                                         layout::Alignment);
}

//===----------------------------------------------------------------------===//
// Allocation sizes for groups
//===----------------------------------------------------------------------===//

/// Returns the size in bytes, a multiple of 8, of the object that `op` allocates as a member of an allocation group, or
/// 0 for an op that cannot be a member, such as an `eco.box` or a custom with a hash slot.
///
/// The members are placed in their region by these sizes. For each op that EcoGCPrepare puts in a group of two
/// or more, the result must equal that of `getFixedAllocSizeForGrouping` in EcoGCPrepare.cpp, a separate copy.
static int64_t computeAllocSize(Operation *op) {
    if (auto allocStr = dyn_cast<eco::AllocateStringOp>(op))
        return static_cast<int64_t>(layout::utf16StringByteSize(allocStr.getLength()));
    if (isa<eco::ListConstructOp>(op)) return 24;
    if (isa<eco::Tuple2ConstructOp>(op)) return 24;
    if (isa<eco::Tuple3ConstructOp>(op)) return 32;
    // Includes the extension kind words that follow the fields of a wide record or custom.
    if (auto recOp = dyn_cast<eco::RecordConstructOp>(op))
        return static_cast<int64_t>(layout::recordByteSize(recOp.getFieldCount()));
    if (auto customOp = dyn_cast<eco::CustomConstructOp>(op))
        return customOp.getHashSlot() ? 0 : static_cast<int64_t>(layout::customByteSize(customOp.getSize()));
    return 0;
}

//===----------------------------------------------------------------------===//
// eco.box
//===----------------------------------------------------------------------===//

/// The pattern that lowers `eco.box`, which turns an Int, Float, Char or Bool into an `!eco.value`.
///
/// An Int, Float or Char becomes an object made by `eco_alloc_int`, `eco_alloc_float` or `eco_alloc_char`. It is not
/// allocated inline even when `inlineAllocEnabled()`, so that the runtime can check and count every box. A Bool
/// allocates nothing: it becomes the True or False constant. An operand of any other type is an error.
struct BoxOpLowering : public OpConversionPattern<BoxOp> {
    const EcoRuntime &runtime; ///< Declares the runtime functions and markers. Not owned.

    /// Creates the pattern. It keeps references to `typeConverter` and `runtime`, which must outlive it.
    BoxOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                  const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    LogicalResult
    matchAndRewrite(BoxOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto *ctx = rewriter.getContext();
        auto i64Ty = IntegerType::get(ctx, 64);

        Value input = adaptor.getValue();
        Type inputType = input.getType();
        Value result;

        if (op->hasAttr("eco.on_stack")) {    // Never a Bool.
            const uint64_t tag = inputType.isInteger(64) ? value_enc::TagInt : inputType.isF64() ? value_enc::TagFloat : value_enc::TagChar;
            result = emitObjectAlloc(op, rewriter, loc, runtime, layout::BoxedPrimSize,
                                     value_enc::composeHeader(tag, 0, layout::BoxedPrimSize));
            emitFreshFieldStore(rewriter, loc, result, layout::HeaderSize, input, op.getValue().getType());
            rewriter.replaceOp(op, result);
            return success();
        }

        if (inputType.isInteger(64)) {
            result = emitAllocWithSafepoint(
                op, rewriter, runtime,
                runtime.getOrCreateAllocInt(rewriter),
                ValueRange{input});
        } else if (inputType.isF64()) {
            result = emitAllocWithSafepoint(
                op, rewriter, runtime,
                runtime.getOrCreateAllocFloat(rewriter),
                ValueRange{input});
        } else if (eco::isEcoCharType(inputType)) {
            result = emitAllocWithSafepoint(
                op, rewriter, runtime,
                runtime.getOrCreateAllocChar(rewriter),
                ValueRange{input});
        } else if (inputType.isInteger(1)) {
            auto hptrTy = getHPtrLLVMType(*ctx);
            Value trueI64 = LLVM::ConstantOp::create(rewriter,
                loc, i64Ty, value_enc::encodeConstant(value_enc::True));
            Value trueCst = LLVM::IntToPtrOp::create(rewriter, loc, hptrTy, trueI64);
            Value falseI64 = LLVM::ConstantOp::create(rewriter,
                loc, i64Ty, value_enc::encodeConstant(value_enc::False));
            Value falseCst = LLVM::IntToPtrOp::create(rewriter, loc, hptrTy, falseI64);
            result = LLVM::SelectOp::create(rewriter, loc, input, trueCst, falseCst);
        } else {
            return op.emitError("unsupported type for boxing: ") << inputType;
        }

        rewriter.replaceOp(op, result);
        return success();
    }
};

//===----------------------------------------------------------------------===//
// eco.unbox
//===----------------------------------------------------------------------===//

/// The pattern that lowers `eco.unbox`, which reads an Int, Float, Char or Bool out of an `!eco.value`.
///
/// For a Bool the operand is compared with the True constant, so any other word gives false. For any other result type
/// the operand must point to a boxed object of that type, whose value is loaded from the word after the header. Nothing
/// checks this.
struct UnboxOpLowering : public OpConversionPattern<UnboxOp> {
    const EcoRuntime &runtime; ///< Declares the runtime functions and markers. Not owned.

    /// Creates the pattern. It keeps references to `typeConverter` and `runtime`, which must outlive it.
    UnboxOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                    const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    LogicalResult
    matchAndRewrite(UnboxOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto *ctx = rewriter.getContext();
        auto i64Ty = IntegerType::get(ctx, 64);
        auto i1Ty = IntegerType::get(ctx, 1);

        Value input = adaptor.getValue();
        Type resultType = getTypeConverter()->convertType(op.getResult().getType());

        if (resultType == i1Ty) {
            auto hptrTy = getHPtrLLVMType(*ctx);
            Value trueI64 = LLVM::ConstantOp::create(rewriter,
                loc, i64Ty, value_enc::encodeConstant(value_enc::True));
            Value trueConst = LLVM::IntToPtrOp::create(rewriter, loc, hptrTy, trueI64);
            Value result = LLVM::ICmpOp::create(rewriter,
                loc, LLVM::ICmpPredicate::eq, input, trueConst);
            rewriter.replaceOp(op, result);
            return success();
        }

        Value result = emitInlinePrimLoad(input, layout::HeaderSize,
                                          resultType, loc, rewriter, runtime);
        rewriter.replaceOp(op, result);
        return success();
    }
};

//===----------------------------------------------------------------------===//
// eco.allocate
//===----------------------------------------------------------------------===//

/// The pattern that lowers `eco.allocate` to a call of `eco_allocate` with the op's size and the tag Custom.
///
/// The op's `type` and `needs_root` attributes are ignored.
struct AllocateOpLowering : public OpConversionPattern<AllocateOp> {
    const EcoRuntime &runtime; ///< Declares the runtime functions and markers. Not owned.

    /// Creates the pattern. It keeps references to `typeConverter` and `runtime`, which must outlive it.
    AllocateOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                       const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    LogicalResult
    matchAndRewrite(AllocateOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto *ctx = rewriter.getContext();
        auto i32Ty = IntegerType::get(ctx, 32);

        auto size = adaptor.getSize();
        auto tag = LLVM::ConstantOp::create(rewriter, loc, i32Ty, 7);  // Tag_Custom

        Value result = emitAllocWithSafepoint(
            op, rewriter, runtime,
            runtime.getOrCreateAllocate(rewriter),
            ValueRange{size, tag});
        rewriter.replaceOp(op, result);
        return success();
    }
};

//===----------------------------------------------------------------------===//
// eco.allocate_string
//===----------------------------------------------------------------------===//

/// The pattern that lowers an `eco.allocate_string` that `lowerAllocGroups` has left in place to a call of
/// `eco_alloc_string`.
///
/// For length 0 that call returns the Empty constant, whereas `lowerAllocGroups` makes an object even then.
struct AllocateStringOpLowering : public OpConversionPattern<AllocateStringOp> {
    const EcoRuntime &runtime; ///< Declares the runtime functions and markers. Not owned.

    /// Creates the pattern. It keeps references to `typeConverter` and `runtime`, which must outlive it.
    AllocateStringOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                             const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    LogicalResult
    matchAndRewrite(AllocateStringOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto *ctx = rewriter.getContext();
        auto i32Ty = IntegerType::get(ctx, 32);

        auto length = LLVM::ConstantOp::create(rewriter,
            loc, i32Ty, static_cast<int32_t>(op.getLength()));

        Value result = emitAllocWithSafepoint(
            op, rewriter, runtime,
            runtime.getOrCreateAllocString(rewriter),
            ValueRange{length});
        rewriter.replaceOp(op, result);
        return success();
    }
};

//===----------------------------------------------------------------------===//
// eco.construct.list
//===----------------------------------------------------------------------===//

/// The pattern that lowers `eco.construct.list`, which makes a cons cell from a head and a tail.
///
/// The op's `head_kind`, the slot kind of the head, goes into the cell's header. When `inlineAllocEnabled()` the cell
/// is allocated inline and both slots are stored directly. Otherwise `eco_alloc_cons_uninit` allocates it, and gc-leaf
/// runtime calls store the head and the tail.
struct ListConstructOpLowering : public OpConversionPattern<ListConstructOp> {
    const EcoRuntime &runtime; ///< Declares the runtime functions and markers. Not owned.

    /// Creates the pattern. It keeps references to `typeConverter` and `runtime`, which must outlive it.
    ListConstructOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                            const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    LogicalResult
    matchAndRewrite(ListConstructOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto *ctx = rewriter.getContext();
        auto i32Ty = IntegerType::get(ctx, 32);

        Value headLLVM = adaptor.getHead();
        Value tailVal  = adaptor.getTail();
        uint32_t headKind = static_cast<uint32_t>(op.getHeadKind()) & 0x3;

        // The verifier ties `head_kind` to the head's type, so a store chosen by type agrees with the kind in the
        // header. Nothing can collect before both slots are stored, so the cell need not be zeroed first.
        if (inlineAllocEnabled()) {
            uint64_t header = value_enc::composeHeader(
                value_enc::TagCons, headKind, layout::ConsSize);
            Value consHPtr = emitObjectAlloc(op,
                rewriter, loc, runtime, layout::ConsSize, header);
            emitFreshFieldStore(rewriter, loc, consHPtr,
                layout::ConsHeadOffset, headLLVM, op.getHead().getType());
            emitFreshFieldStore(rewriter, loc, consHPtr,
                layout::ConsTailOffset, tailVal, op.getTail().getType());
            rewriter.replaceOp(op, consHPtr);
            return success();
        }

        auto headKindVal = LLVM::ConstantOp::create(rewriter, loc, i32Ty, headKind);

        // The call sets the head kind and zeroes both slots.
        Value consHPtr = emitAllocWithSafepoint(
            op, rewriter, runtime,
            runtime.getOrCreateAllocConsUninit(rewriter),
            ValueRange{headKindVal});

        if (headKind == 0) {
            LLVM::CallOp::create(rewriter, loc,
                runtime.getOrCreateStoreConsHead(rewriter),
                ValueRange{consHPtr, headLLVM});
        } else if (headKind == 2) {
            LLVM::CallOp::create(rewriter, loc,
                runtime.getOrCreateStoreConsHeadF64(rewriter),
                ValueRange{consHPtr, headLLVM});
        } else {
            // An Int or a Char.
            Value widened = widenFieldToI64(headLLVM, loc, rewriter);
            LLVM::CallOp::create(rewriter, loc,
                runtime.getOrCreateStoreConsHeadI64(rewriter),
                ValueRange{consHPtr, widened});
        }
        // The tail is always boxed.
        LLVM::CallOp::create(rewriter, loc,
            runtime.getOrCreateStoreConsTail(rewriter),
            ValueRange{consHPtr, tailVal});
        rewriter.replaceOp(op, consHPtr);
        return success();
    }
};

//===----------------------------------------------------------------------===//
// eco.project.list_head
//===----------------------------------------------------------------------===//

/// The pattern that lowers `eco.project.list_head`, which reads the first element of a non-empty list.
///
/// A value-level cons gives its first struct element. An Int, Float or Char is read by `eco_cons_head_i64`,
/// `eco_cons_head_f64` or `eco_cons_head_char`, which need it to be stored unboxed. A boxed element is loaded from the
/// head slot of the cell, unless `EcoRuntime::listChunks` is set. Then the list may start with a chunk view, a node
/// that stands for a run of elements in an array, and the `__eco_list_head_inline` marker reads either form.
struct ListHeadOpLowering : public OpConversionPattern<ListHeadOp> {
    const EcoRuntime &runtime; ///< Declares the runtime functions and markers. Not owned.

    /// Creates the pattern. It keeps references to `typeConverter` and `runtime`, which must outlive it.
    ListHeadOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                       const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    LogicalResult
    matchAndRewrite(ListHeadOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        Value input = adaptor.getList();

        Type origResultType = op.getResult().getType();

        if (isa<LLVM::LLVMStructType>(input.getType())) {
            Type resultType = getTypeConverter()->convertType(origResultType);
            Value result = LLVM::ExtractValueOp::create(rewriter,
                loc, resultType, input, ArrayRef<int64_t>{0});
            rewriter.replaceOp(op, result);
            return success();
        }

        if (origResultType.isInteger(64)) {
            auto helperFunc = runtime.getOrCreateConsHeadI64(rewriter);
            auto call = LLVM::CallOp::create(rewriter, loc, helperFunc, ValueRange{input});
            rewriter.replaceOp(op, call.getResult());
            return success();
        }
        if (origResultType.isF64()) {
            auto helperFunc = runtime.getOrCreateConsHeadF64(rewriter);
            auto call = LLVM::CallOp::create(rewriter, loc, helperFunc, ValueRange{input});
            rewriter.replaceOp(op, call.getResult());
            return success();
        }
        if (eco::isEcoCharType(origResultType)) {
            auto helperFunc = runtime.getOrCreateConsHeadChar(rewriter);
            auto call = LLVM::CallOp::create(rewriter, loc, helperFunc, ValueRange{input});
            rewriter.replaceOp(op, call.getResult());
            return success();
        }

        // The backend replaces the marker with an inline load for a cons cell and a gc-leaf call for a chunk view.
        if (runtime.listChunks) {
            auto markerFunc = runtime.getOrCreateListHeadInlineMarker(rewriter);
            auto call = LLVM::CallOp::create(rewriter, loc, markerFunc,
                                                      ValueRange{input});
            rewriter.replaceOp(op, call.getResult());
            return success();
        }

        rewriter.replaceOp(op, emitInlineBoxedLoad(input, layout::ConsHeadOffset,
                                                   loc, rewriter, runtime));
        return success();
    }
};

//===----------------------------------------------------------------------===//
// eco.project.list_tail
//===----------------------------------------------------------------------===//

/// The pattern that lowers `eco.project.list_tail`, which returns a non-empty list without its first element.
///
/// A value-level cons gives its second struct element. Otherwise the tail slot of the cell is loaded, unless
/// `EcoRuntime::listChunks` is set. Then the `__eco_list_tail_inline` marker is used, since the list may start with a
/// chunk view, whose tail may be a view that has to be allocated.
struct ListTailOpLowering : public OpConversionPattern<ListTailOp> {
    const EcoRuntime &runtime; ///< Declares the runtime functions and markers. Not owned.

    /// Creates the pattern. It keeps references to `typeConverter` and `runtime`, which must outlive it.
    ListTailOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                       const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    LogicalResult
    matchAndRewrite(ListTailOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        Value input = adaptor.getList();

        if (isa<LLVM::LLVMStructType>(input.getType())) {
            Type resultType = getTypeConverter()->convertType(op.getResult().getType());
            Value result = LLVM::ExtractValueOp::create(rewriter,
                loc, resultType, input, ArrayRef<int64_t>{1});
            rewriter.replaceOp(op, result);
            return success();
        }

        // The backend replaces the marker with an inline load for a cons cell and, for a chunk view, a call that may
        // collect.
        if (runtime.listChunks) {
            auto markerFunc = runtime.getOrCreateListTailInlineMarker(rewriter);
            auto call = LLVM::CallOp::create(rewriter, loc, markerFunc,
                                                      ValueRange{input});
            rewriter.replaceOp(op, call.getResult());
            return success();
        }

        rewriter.replaceOp(op, emitInlineBoxedLoad(input, layout::ConsTailOffset,
                                                   loc, rewriter, runtime));
        return success();
    }
};

//===----------------------------------------------------------------------===//
// Field widening
//===----------------------------------------------------------------------===//

/// Returns `val` as the 64-bit word that a slot holds: a boxed value through `heapStoreValueToI64`, a narrower integer
/// zero-extended, an f64 bitcast, and anything else unchanged.
///
/// The collector does not track the word of a boxed value, so it must go straight into a store or a gc-leaf call.
/// `widenFieldToI64Local` in EcoToLLVMValueAgg.cpp is a separate copy of this function; the two must change together.
static Value widenFieldToI64(Value val, Location loc,
                             ConversionPatternRewriter &rewriter) {
    auto i64Ty = IntegerType::get(rewriter.getContext(), 64);
    Type ty = val.getType();
    if (isHPtrLLVMType(ty))
        return heapStoreValueToI64(rewriter, loc, val);
    if (auto intTy = dyn_cast<IntegerType>(ty)) {
        if (intTy.getWidth() < 64)
            return LLVM::ZExtOp::create(rewriter, loc, i64Ty, val);
    } else if (ty.isF64()) {
        return LLVM::BitcastOp::create(rewriter, loc, i64Ty, val);
    }
    return val;
}

//===----------------------------------------------------------------------===//
// eco.construct.tuple2
//===----------------------------------------------------------------------===//

/// The pattern that lowers `eco.construct.tuple2`, which makes a tuple of two fields.
///
/// The op's `unboxed_bitmap`, the slot kinds at 2 bits a field, goes into the header. When `inlineAllocEnabled()` the
/// tuple is allocated inline and its fields are stored directly. Otherwise `eco_alloc_tuple2_uninit` allocates it. The
/// fields are then stored directly when `inlineDerefExtEnabled()`, and by gc-leaf runtime calls when not.
struct Tuple2ConstructOpLowering : public OpConversionPattern<Tuple2ConstructOp> {
    const EcoRuntime &runtime; ///< Declares the runtime functions and markers. Not owned.

    /// Creates the pattern. It keeps references to `typeConverter` and `runtime`, which must outlive it.
    Tuple2ConstructOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                              const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    LogicalResult
    matchAndRewrite(Tuple2ConstructOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto *ctx = rewriter.getContext();
        auto i32Ty = IntegerType::get(ctx, 32);

        // A boxed operand stays a `ptr addrspace(1)` across the allocation, so that RS4GC relocates it.
        Value aLLVM = adaptor.getA();
        Value bLLVM = adaptor.getB();
        Type aOrig = op.getA().getType();
        Type bOrig = op.getB().getType();

        int64_t unboxedMask = op.getUnboxedBitmap();

        // The size field of a tuple's header is its size in bytes.
        if (inlineAllocEnabled()) {
            uint64_t header = value_enc::composeHeader(
                value_enc::TagTuple2,
                static_cast<uint64_t>(unboxedMask) & 0xF,
                layout::Tuple2Size);
            Value tuple = emitObjectAlloc(op,
                rewriter, loc, runtime, layout::Tuple2Size, header);
            emitFreshFieldStore(rewriter, loc, tuple,
                layout::Tuple2FirstOffset, aLLVM, aOrig);
            emitFreshFieldStore(rewriter, loc, tuple,
                layout::Tuple2FirstOffset + layout::PtrSize, bLLVM, bOrig);
            rewriter.replaceOp(op, tuple);
            return success();
        }

        auto unboxedVal = LLVM::ConstantOp::create(rewriter, loc, i32Ty,
            static_cast<int32_t>(unboxedMask));

        Value tuple = emitAllocWithSafepoint(
            op, rewriter, runtime,
            runtime.getOrCreateAllocTuple2Uninit(rewriter),
            ValueRange{unboxedVal});

        auto storeFieldBoxed = runtime.getOrCreateStoreTupleField(rewriter);
        auto storeFieldI64   = runtime.getOrCreateStoreTupleFieldI64(rewriter);
        auto storeFieldF64   = runtime.getOrCreateStoreTupleFieldF64(rewriter);

        auto storeOne = [&](unsigned idx, Value v, Type origTy) {
            // The tuple is fresh, so it may be written directly.
            if (inlineDerefExtEnabled()) {
                emitFreshFieldStore(rewriter, loc, tuple,
                    layout::HeaderSize + int64_t(idx) * layout::PtrSize, v, origTy);
                return;
            }
            auto idxVal = LLVM::ConstantOp::create(rewriter, loc, i32Ty,
                static_cast<int32_t>(idx));
            if (origTy.isF64()) {
                LLVM::CallOp::create(rewriter, loc, storeFieldF64,
                    ValueRange{tuple, idxVal, v});
            } else if (origTy.isInteger(64)) {
                LLVM::CallOp::create(rewriter, loc, storeFieldI64,
                    ValueRange{tuple, idxVal, v});
            } else if (origTy.isInteger(1) || eco::isEcoCharType(origTy)) {
                Value widened = widenFieldToI64(v, loc, rewriter);
                LLVM::CallOp::create(rewriter, loc, storeFieldI64,
                    ValueRange{tuple, idxVal, widened});
            } else {
                    LLVM::CallOp::create(rewriter, loc, storeFieldBoxed,
                    ValueRange{tuple, idxVal, v});
            }
        };
        storeOne(0, aLLVM, aOrig);
        storeOne(1, bLLVM, bOrig);
        rewriter.replaceOp(op, tuple);
        return success();
    }
};

//===----------------------------------------------------------------------===//
// eco.construct.tuple3
//===----------------------------------------------------------------------===//

/// The pattern that lowers `eco.construct.tuple3`, which makes a tuple of three fields, in the way that
/// `Tuple2ConstructOpLowering` makes one of two.
struct Tuple3ConstructOpLowering : public OpConversionPattern<Tuple3ConstructOp> {
    const EcoRuntime &runtime; ///< Declares the runtime functions and markers. Not owned.

    /// Creates the pattern. It keeps references to `typeConverter` and `runtime`, which must outlive it.
    Tuple3ConstructOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                              const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    LogicalResult
    matchAndRewrite(Tuple3ConstructOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto *ctx = rewriter.getContext();
        auto i32Ty = IntegerType::get(ctx, 32);

        Value aLLVM = adaptor.getA();
        Value bLLVM = adaptor.getB();
        Value cLLVM = adaptor.getC();
        Type aOrig = op.getA().getType();
        Type bOrig = op.getB().getType();
        Type cOrig = op.getC().getType();

        int64_t unboxedMask = op.getUnboxedBitmap();

        if (inlineAllocEnabled()) {
            uint64_t header = value_enc::composeHeader(
                value_enc::TagTuple3,
                static_cast<uint64_t>(unboxedMask) & 0x3F,
                layout::Tuple3Size);
            Value tuple = emitObjectAlloc(op,
                rewriter, loc, runtime, layout::Tuple3Size, header);
            emitFreshFieldStore(rewriter, loc, tuple,
                layout::Tuple3FirstOffset, aLLVM, aOrig);
            emitFreshFieldStore(rewriter, loc, tuple,
                layout::Tuple3FirstOffset + layout::PtrSize, bLLVM, bOrig);
            emitFreshFieldStore(rewriter, loc, tuple,
                layout::Tuple3FirstOffset + 2 * layout::PtrSize, cLLVM, cOrig);
            rewriter.replaceOp(op, tuple);
            return success();
        }

        auto unboxedVal = LLVM::ConstantOp::create(rewriter, loc, i32Ty,
            static_cast<int32_t>(unboxedMask));

        Value tuple = emitAllocWithSafepoint(
            op, rewriter, runtime,
            runtime.getOrCreateAllocTuple3Uninit(rewriter),
            ValueRange{unboxedVal});

        auto storeFieldBoxed = runtime.getOrCreateStoreTupleField(rewriter);
        auto storeFieldI64   = runtime.getOrCreateStoreTupleFieldI64(rewriter);
        auto storeFieldF64   = runtime.getOrCreateStoreTupleFieldF64(rewriter);

        auto storeOne = [&](unsigned idx, Value v, Type origTy) {
            // The tuple is fresh, so it may be written directly.
            if (inlineDerefExtEnabled()) {
                emitFreshFieldStore(rewriter, loc, tuple,
                    layout::HeaderSize + int64_t(idx) * layout::PtrSize, v, origTy);
                return;
            }
            auto idxVal = LLVM::ConstantOp::create(rewriter, loc, i32Ty,
                static_cast<int32_t>(idx));
            if (origTy.isF64()) {
                LLVM::CallOp::create(rewriter, loc, storeFieldF64,
                    ValueRange{tuple, idxVal, v});
            } else if (origTy.isInteger(64)) {
                LLVM::CallOp::create(rewriter, loc, storeFieldI64,
                    ValueRange{tuple, idxVal, v});
            } else if (origTy.isInteger(1) || eco::isEcoCharType(origTy)) {
                Value widened = widenFieldToI64(v, loc, rewriter);
                LLVM::CallOp::create(rewriter, loc, storeFieldI64,
                    ValueRange{tuple, idxVal, widened});
            } else {
                LLVM::CallOp::create(rewriter, loc, storeFieldBoxed,
                    ValueRange{tuple, idxVal, v});
            }
        };
        storeOne(0, aLLVM, aOrig);
        storeOne(1, bLLVM, bOrig);
        storeOne(2, cLLVM, cOrig);
        rewriter.replaceOp(op, tuple);
        return success();
    }
};

//===----------------------------------------------------------------------===//
// eco.project.tuple2
//===----------------------------------------------------------------------===//

/// The pattern that lowers `eco.project.tuple2`, which reads field 0 or 1 of a tuple of two.
///
/// A value-level aggregate gives its struct element. Otherwise the field's slot is loaded, as an `!eco.value`, i64, f64
/// or i32. Any other result type is then an error. That includes i1, because a Bool is stored boxed.
struct Tuple2ProjectOpLowering : public OpConversionPattern<Tuple2ProjectOp> {
    const EcoRuntime &runtime; ///< Declares the runtime functions and markers. Not owned.

    /// Creates the pattern. It keeps references to `typeConverter` and `runtime`, which must outlive it.
    Tuple2ProjectOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                            const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    LogicalResult
    matchAndRewrite(Tuple2ProjectOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        Value input = adaptor.getTuple();
        int64_t field = op.getField();
        Type resultType = getTypeConverter()->convertType(op.getResult().getType());

        if (isa<LLVM::LLVMStructType>(input.getType())) {
            Value result = LLVM::ExtractValueOp::create(rewriter,
                loc, resultType, input, ArrayRef<int64_t>{field});
            rewriter.replaceOp(op, result);
            return success();
        }

        int64_t offsetBytes = layout::Tuple2FirstOffset + field * layout::PtrSize;

        if (!isHPtrLLVMType(resultType) && !resultType.isInteger(64) &&
            !resultType.isF64() && !eco::isEcoCharType(resultType))
            return op.emitOpError(
                "unsupported primitive type for eco.project.tuple2 — "
                "Bool must go through !eco.value + eco.unbox");

        Value result = isHPtrLLVMType(resultType)
            ? emitInlineBoxedLoad(input, offsetBytes, loc, rewriter, runtime)
            : emitInlinePrimLoad(input, offsetBytes, resultType, loc,
                                 rewriter, runtime);
        rewriter.replaceOp(op, result);
        return success();
    }
};

//===----------------------------------------------------------------------===//
// eco.project.tuple3
//===----------------------------------------------------------------------===//

/// The pattern that lowers `eco.project.tuple3`, which reads field 0, 1 or 2 of a tuple of three.
///
/// A value-level aggregate gives its struct element. Otherwise the field's slot is loaded, as an `!eco.value`, i64, f64
/// or i32. Any other result type is then an error. That includes i1, because a Bool is stored boxed.
struct Tuple3ProjectOpLowering : public OpConversionPattern<Tuple3ProjectOp> {
    const EcoRuntime &runtime; ///< Declares the runtime functions and markers. Not owned.

    /// Creates the pattern. It keeps references to `typeConverter` and `runtime`, which must outlive it.
    Tuple3ProjectOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                            const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    LogicalResult
    matchAndRewrite(Tuple3ProjectOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        Value input = adaptor.getTuple();
        int64_t field = op.getField();
        Type resultType = getTypeConverter()->convertType(op.getResult().getType());

        if (isa<LLVM::LLVMStructType>(input.getType())) {
            Value result = LLVM::ExtractValueOp::create(rewriter,
                loc, resultType, input, ArrayRef<int64_t>{field});
            rewriter.replaceOp(op, result);
            return success();
        }

        int64_t offsetBytes = layout::Tuple3FirstOffset + field * layout::PtrSize;

        if (!isHPtrLLVMType(resultType) && !resultType.isInteger(64) &&
            !resultType.isF64() && !eco::isEcoCharType(resultType))
            return op.emitOpError(
                "unsupported primitive type for eco.project.tuple3 — "
                "Bool must go through !eco.value + eco.unbox");

        Value result = isHPtrLLVMType(resultType)
            ? emitInlineBoxedLoad(input, offsetBytes, loc, rewriter, runtime)
            : emitInlinePrimLoad(input, offsetBytes, resultType, loc,
                                 rewriter, runtime);
        rewriter.replaceOp(op, result);
        return success();
    }
};

//===----------------------------------------------------------------------===//
// eco.construct.record
//===----------------------------------------------------------------------===//

/// The pattern that lowers `eco.construct.record`.
///
/// The slot kinds come from the types the operands had before conversion; the op's `slot_kinds` is not read. The first
/// `layout::RecordHdrSlots` kinds go in the word after the header, and the rest in extension kind words after the last
/// field.
///
/// When `inlineAllocEnabled()`, a record of at most 4096 bytes is allocated inline and all its words are stored
/// directly. Otherwise `eco_alloc_record` allocates it with the first kinds in place. The fields and extension words
/// are then stored directly when `inlineDerefExtEnabled()`, and by gc-leaf runtime calls when not.
struct RecordConstructOpLowering : public OpConversionPattern<RecordConstructOp> {
    const EcoRuntime &runtime; ///< Declares the runtime functions and markers. Not owned.

    /// Creates the pattern. It keeps references to `typeConverter` and `runtime`, which must outlive it.
    RecordConstructOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                              const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    LogicalResult
    matchAndRewrite(RecordConstructOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto *ctx = rewriter.getContext();
        auto i32Ty = IntegerType::get(ctx, 32);
        auto i64Ty = IntegerType::get(ctx, 64);

        auto storeFunc = runtime.getOrCreateStoreRecordField(rewriter);
        auto storeI64Func = runtime.getOrCreateStoreRecordFieldI64(rewriter);
        auto storeF64Func = runtime.getOrCreateStoreRecordFieldF64(rewriter);

        int64_t fieldCount = op.getFieldCount();
        PackedKinds pk = packKinds(
            slotKindsOfTypes(op.getFields().getTypes()),
            layout::RecordHdrSlots);
        const uint64_t K = pk.ext.size();
        int64_t unboxedBitmap = static_cast<int64_t>(pk.hdrBits);

        auto fields = adaptor.getFields();

        // The size field of a record's header is its number of fields, and the `unboxed` field its number of extension
        // words. 4096 bytes is the most that `__eco_alloc_inline` accepts.
        uint64_t recByteSize = layout::recordByteSize(static_cast<uint64_t>(fieldCount));
        if (inlineAllocEnabled() && recByteSize <= 4096) {
            uint64_t header = value_enc::composeHeader(
                value_enc::TagRecord, K, static_cast<uint64_t>(fieldCount));
            Value objHPtr = emitObjectAlloc(op,
                rewriter, loc, runtime, recByteSize, header);
            emitInlineAllocMetaWord(rewriter, loc, objHPtr,
                                    static_cast<uint64_t>(unboxedBitmap));
            auto origFieldsInl = op.getFields();
            for (int64_t i = 0; i < fieldCount; i++) {
                emitFreshFieldStore(rewriter, loc, objHPtr,
                    layout::RecordFieldsOffset + i * layout::PtrSize,
                    fields[i], origFieldsInl[i].getType());
            }
            emitExtKindWordStores(rewriter, loc, objHPtr, layout::RecordFieldsOffset,
                                  static_cast<uint64_t>(fieldCount), pk.ext);
            rewriter.replaceOp(op, objHPtr);
            return success();
        }

        auto fieldCountVal = LLVM::ConstantOp::create(rewriter, loc, i32Ty,
            static_cast<int32_t>(fieldCount));
        auto unboxedBitmapVal = LLVM::ConstantOp::create(rewriter, loc, i64Ty, unboxedBitmap);

        Value objHPtr = emitAllocWithSafepoint(
            op, rewriter, runtime,
            runtime.getOrCreateAllocRecord(rewriter),
            ValueRange{fieldCountVal, unboxedBitmapVal});

        auto origFields = op.getFields();
        for (int64_t i = 0; i < fieldCount; i++) {
            Type origType = origFields[i].getType();
            Value fieldVal = fields[i];
            // The record is fresh, so it may be written directly.
            if (inlineDerefExtEnabled()) {
                emitFreshFieldStore(rewriter, loc, objHPtr,
                    layout::RecordFieldsOffset + i * layout::PtrSize, fieldVal, origType);
                continue;
            }
            auto idx = LLVM::ConstantOp::create(rewriter, loc, i32Ty, static_cast<int32_t>(i));

            if (origType.isF64()) {
                LLVM::CallOp::create(rewriter, loc, storeF64Func,
                    ValueRange{objHPtr, idx, fieldVal});
            } else if (origType.isInteger(64)) {
                LLVM::CallOp::create(rewriter, loc, storeI64Func,
                    ValueRange{objHPtr, idx, fieldVal});
            } else if (origType.isInteger(1) || eco::isEcoCharType(origType)) {
                Value widened = widenFieldToI64(fieldVal, loc, rewriter);
                LLVM::CallOp::create(rewriter, loc, storeI64Func,
                    ValueRange{objHPtr, idx, widened});
            } else {
                // Passed as a `ptr addrspace(1)`, not as a word.
                LLVM::CallOp::create(rewriter, loc, storeFunc,
                    ValueRange{objHPtr, idx, fieldVal});
            }
        }
        emitExtKindWordStoresCall(rewriter, loc, objHPtr, layout::RecordFieldsOffset,
                                  static_cast<uint64_t>(fieldCount), pk.ext, storeI64Func);

        rewriter.replaceOp(op, objHPtr);
        return success();
    }
};

//===----------------------------------------------------------------------===//
// eco.project.record
//===----------------------------------------------------------------------===//

/// The pattern that lowers `eco.project.record`, which reads a field of a record by its index.
///
/// A value-level aggregate gives its struct element. Otherwise the field's slot is loaded, as an `!eco.value`, i64, f64
/// or i32. Any other result type is then an error. That includes i1, because a Bool is stored boxed.
struct RecordProjectOpLowering : public OpConversionPattern<RecordProjectOp> {
    const EcoRuntime &runtime; ///< Declares the runtime functions and markers. Not owned.

    /// Creates the pattern. It keeps references to `typeConverter` and `runtime`, which must outlive it.
    RecordProjectOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                            const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    LogicalResult
    matchAndRewrite(RecordProjectOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        Value input = adaptor.getRecord();
        int64_t index = op.getFieldIndex();
        Type resultType = getTypeConverter()->convertType(op.getResult().getType());

        if (isa<LLVM::LLVMStructType>(input.getType())) {
            Value result = LLVM::ExtractValueOp::create(rewriter,
                loc, resultType, input, ArrayRef<int64_t>{index});
            rewriter.replaceOp(op, result);
            return success();
        }

        int64_t offsetBytes = layout::RecordFieldsOffset + index * layout::PtrSize;

        if (!isHPtrLLVMType(resultType) && !resultType.isInteger(64) &&
            !resultType.isF64() && !eco::isEcoCharType(resultType))
            return op.emitOpError(
                "unsupported primitive type for eco.project.record — "
                "Bool must go through !eco.value + eco.unbox");

        Value result = isHPtrLLVMType(resultType)
            ? emitInlineBoxedLoad(input, offsetBytes, loc, rewriter, runtime)
            : emitInlinePrimLoad(input, offsetBytes, resultType, loc,
                                 rewriter, runtime);
        rewriter.replaceOp(op, result);
        return success();
    }
};

//===----------------------------------------------------------------------===//
// eco.construct.custom
//===----------------------------------------------------------------------===//

/// The pattern that lowers `eco.construct.custom`, which makes a value of a custom type from a constructor tag and at
/// least one field.
///
/// The slot kinds are found and stored as for a record, except that the word after the header holds the constructor tag
/// in its low 16 bits and the first `layout::CustomHdrSlots` kinds above them.
///
/// When `inlineAllocEnabled()`, an object of at most 4096 bytes is allocated inline, and its tag, kinds and fields are
/// stored directly. Otherwise `eco_alloc_custom` allocates it, the fields and extension words are stored as for a
/// record, and `eco_set_unboxed` writes the first kinds if any of them is not 0.
///
/// An op with `hash_slot` gets an object with one more word at the end, a cache for the value's hash, and a flag in the
/// header that says so (`eco_alloc_custom_hash_slot` is then the allocation function). The inline form does not write
/// the word; the `eco.hashed.view` that must use the result does.
///
/// An op with `_census_id` is counted by the constructor census, a debugging count by constructor class.
struct CustomConstructOpLowering : public OpConversionPattern<CustomConstructOp> {
    const EcoRuntime &runtime; ///< Declares the runtime functions and markers. Not owned.

    /// Creates the pattern. It keeps references to `typeConverter` and `runtime`, which must outlive it.
    CustomConstructOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                              const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    LogicalResult
    matchAndRewrite(CustomConstructOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto *ctx = rewriter.getContext();
        auto i32Ty = IntegerType::get(ctx, 32);
        auto i64Ty = IntegerType::get(ctx, 64);

        auto storeFunc = runtime.getOrCreateStoreField(rewriter);
        auto storeI64Func = runtime.getOrCreateStoreFieldI64(rewriter);
        auto storeF64Func = runtime.getOrCreateStoreFieldF64(rewriter);
        auto setUnboxedFunc = runtime.getOrCreateSetUnboxed(rewriter);

        int64_t opSize = op.getSize();
        PackedKinds pk = packKinds(
            slotKindsOfTypes(op.getFields().getTypes()),
            layout::CustomHdrSlots);
        const uint64_t K = pk.ext.size();

        // The census class id is also kept in the low 14 bits of the header's `refcount` field, so that the
        // collector can count the object under it when it promotes the object to the old generation.
        uint64_t censusId = 0;
        auto censusAttr = op->getAttrOfType<IntegerAttr>("_census_id");
        if (censusAttr)
            censusId = static_cast<uint64_t>(censusAttr.getInt()) & 0x3FFF;

        // The 8 bytes are the hash slot.
        const bool hashSlot = op.getHashSlot();
        uint64_t cusByteSize = layout::customByteSize(static_cast<uint64_t>(opSize)) + (hashSlot ? 8 : 0);
        if (inlineAllocEnabled() && cusByteSize <= 4096) {
            uint64_t bitmap = pk.hdrBits;
            assert((bitmap >> 48) == 0 && "Custom unboxed bitmap overflow (>48 bits)");
            uint64_t header = value_enc::composeHeader(
                value_enc::TagCustom, K, static_cast<uint64_t>(opSize))
                | (censusId << value_enc::HeaderRefcountShift)
                | (hashSlot ? value_enc::HeaderHashSlotFlag : 0);
            uint64_t meta = (static_cast<uint64_t>(op.getTag()) & 0xFFFF)
                          | (bitmap << 16);
            if (censusAttr) {
                auto idVal = LLVM::ConstantOp::create(rewriter, loc, i32Ty, static_cast<int32_t>(censusId));
                auto whichVal = LLVM::ConstantOp::create(rewriter, loc, i32Ty, 0);
                LLVM::CallOp::create(rewriter, loc, runtime.getOrCreateCtorCensusCount(rewriter),
                                     ValueRange{idVal, whichVal});
            }
            Value objHPtr = emitObjectAlloc(op,
                rewriter, loc, runtime, cusByteSize, header);
            emitInlineAllocMetaWord(rewriter, loc, objHPtr, meta);
            auto fieldsInl = adaptor.getFields();
            auto origFieldsInl = op.getFields();
            for (int64_t i = 0; i < opSize; i++) {
                emitFreshFieldStore(rewriter, loc, objHPtr,
                    layout::CustomFieldsOffset + i * layout::PtrSize,
                    fieldsInl[i], origFieldsInl[i].getType());
            }
            emitExtKindWordStores(rewriter, loc, objHPtr, layout::CustomFieldsOffset,
                                  static_cast<uint64_t>(opSize), pk.ext);
            rewriter.replaceOp(op, objHPtr);
            return success();
        }

        auto tag = LLVM::ConstantOp::create(rewriter, loc, i32Ty, static_cast<int32_t>(op.getTag()));
        auto size = LLVM::ConstantOp::create(rewriter, loc, i32Ty, static_cast<int32_t>(opSize));

        auto fields = adaptor.getFields();

        Value objHPtr = emitAllocWithSafepoint(
            op, rewriter, runtime,
            hashSlot ? runtime.getOrCreateAllocCustomHashSlot(rewriter) : runtime.getOrCreateAllocCustom(rewriter),
            ValueRange{tag, size});
        if (censusAttr) {
            auto idVal = LLVM::ConstantOp::create(rewriter, loc, i32Ty, static_cast<int32_t>(censusId));
            LLVM::CallOp::create(rewriter, loc, runtime.getOrCreateCtorCensusMark(rewriter),
                                 ValueRange{objHPtr, idVal});
        }

        auto origFields = op.getFields();
        for (int64_t i = 0; i < opSize; i++) {
            Type origType = origFields[i].getType();
            Value fieldVal = fields[i];
            // The object is fresh, so it may be written directly.
            if (inlineDerefExtEnabled()) {
                emitFreshFieldStore(rewriter, loc, objHPtr,
                    layout::CustomFieldsOffset + i * layout::PtrSize, fieldVal, origType);
                continue;
            }
            auto idx = LLVM::ConstantOp::create(rewriter, loc, i32Ty, static_cast<int32_t>(i));

            if (origType.isF64()) {
                LLVM::CallOp::create(rewriter, loc, storeF64Func,
                    ValueRange{objHPtr, idx, fieldVal});
            } else if (origType.isInteger(64)) {
                LLVM::CallOp::create(rewriter, loc, storeI64Func,
                    ValueRange{objHPtr, idx, fieldVal});
            } else if (origType.isInteger(1) || eco::isEcoCharType(origType)) {
                Value widened = widenFieldToI64(fieldVal, loc, rewriter);
                LLVM::CallOp::create(rewriter, loc, storeI64Func,
                    ValueRange{objHPtr, idx, widened});
            } else {
                // Passed as a `ptr addrspace(1)`, not as a word.
                LLVM::CallOp::create(rewriter, loc, storeFunc,
                    ValueRange{objHPtr, idx, fieldVal});
            }
        }

        emitExtKindWordStoresCall(rewriter, loc, objHPtr, layout::CustomFieldsOffset,
                                  static_cast<uint64_t>(opSize), pk.ext, storeI64Func);

        int64_t bitmap = static_cast<int64_t>(pk.hdrBits);
        if (bitmap != 0) {
            auto bitmapVal = LLVM::ConstantOp::create(rewriter, loc, i64Ty, bitmap);
            LLVM::CallOp::create(rewriter, loc, setUnboxedFunc,
                ValueRange{objHPtr, bitmapVal});
        }

        rewriter.replaceOp(op, objHPtr);
        return success();
    }
};

//===----------------------------------------------------------------------===//
// eco.project.custom
//===----------------------------------------------------------------------===//

/// The pattern that lowers `eco.project.custom`, which reads a field of a custom by its index.
///
/// A value-level aggregate gives its struct element. Otherwise the field's slot is loaded, as an `!eco.value`, i64, f64
/// or i32. Any other result type is then an error. That includes i1, because a Bool is stored boxed.
struct CustomProjectOpLowering : public OpConversionPattern<CustomProjectOp> {
    const EcoRuntime &runtime; ///< Declares the runtime functions and markers. Not owned.

    /// Creates the pattern. It keeps references to `typeConverter` and `runtime`, which must outlive it.
    CustomProjectOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                            const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    LogicalResult
    matchAndRewrite(CustomProjectOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        Value input = adaptor.getContainer();
        int64_t index = op.getFieldIndex();
        Type resultType = getTypeConverter()->convertType(op.getResult().getType());

        if (isa<LLVM::LLVMStructType>(input.getType())) {
            Value result = LLVM::ExtractValueOp::create(rewriter,
                loc, resultType, input, ArrayRef<int64_t>{index});
            rewriter.replaceOp(op, result);
            return success();
        }

        int64_t offsetBytes = layout::CustomFieldsOffset + index * layout::PtrSize;

        if (!isHPtrLLVMType(resultType) && !resultType.isInteger(64) &&
            !resultType.isF64() && !eco::isEcoCharType(resultType))
            return op.emitOpError(
                "unsupported primitive type for eco.project.custom — "
                "Bool must go through !eco.value + eco.unbox");

        Value result = isHPtrLLVMType(resultType)
            ? emitInlineBoxedLoad(input, offsetBytes, loc, rewriter, runtime)
            : emitInlinePrimLoad(input, offsetBytes, resultType, loc,
                                 rewriter, runtime);
        rewriter.replaceOp(op, result);
        return success();
    }
};

//===----------------------------------------------------------------------===//
// eco.string.append / eco.list.append
//===----------------------------------------------------------------------===//

/// The pattern that lowers `eco.string.append` to a call of `eco_string_append`, which may collect.
struct StringAppendOpLowering : public OpConversionPattern<StringAppendOp> {
    const EcoRuntime &runtime; ///< Declares the runtime functions and markers. Not owned.

    /// Creates the pattern. It keeps references to `typeConverter` and `runtime`, which must outlive it.
    StringAppendOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                           const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    LogicalResult
    matchAndRewrite(StringAppendOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto fn = runtime.getOrCreateStringAppend(rewriter);
        rewriter.replaceOpWithNewOp<LLVM::CallOp>(
            op, fn, ValueRange{adaptor.getLhs(), adaptor.getRhs()});
        return success();
    }
};

/// The pattern that lowers `eco.list.append` to a call of `eco_list_append`, which may collect.
struct ListAppendOpLowering : public OpConversionPattern<ListAppendOp> {
    const EcoRuntime &runtime; ///< Declares the runtime functions and markers. Not owned.

    /// Creates the pattern. It keeps references to `typeConverter` and `runtime`, which must outlive it.
    ListAppendOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                         const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    LogicalResult
    matchAndRewrite(ListAppendOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto fn = runtime.getOrCreateListAppend(rewriter);
        rewriter.replaceOpWithNewOp<LLVM::CallOp>(
            op, fn, ValueRange{adaptor.getLhs(), adaptor.getRhs()});
        return success();
    }
};

//===----------------------------------------------------------------------===//
// eco.string.from_int / from_float
//===----------------------------------------------------------------------===//

/// The pattern that lowers `eco.string.from_int` to a call of `elm_string_from_int`, which may collect.
struct StringFromIntOpLowering : public OpConversionPattern<StringFromIntOp> {
    const EcoRuntime &runtime; ///< Declares the runtime functions and markers. Not owned.
    /// Creates the pattern. It keeps references to `typeConverter` and `runtime`, which must outlive it.
    StringFromIntOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                            const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    LogicalResult
    matchAndRewrite(StringFromIntOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto fn = runtime.getOrCreateStringFromInt(rewriter);
        auto call = LLVM::CallOp::create(rewriter, op.getLoc(), fn,
                                                   ValueRange{adaptor.getValue()});
        rewriter.replaceOp(op, call.getResult());
        return success();
    }
};

/// The pattern that lowers `eco.string.from_float` to a call of `elm_string_from_double`, which may collect.
struct StringFromFloatOpLowering : public OpConversionPattern<StringFromFloatOp> {
    const EcoRuntime &runtime; ///< Declares the runtime functions and markers. Not owned.
    /// Creates the pattern. It keeps references to `typeConverter` and `runtime`, which must outlive it.
    StringFromFloatOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                              const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    LogicalResult
    matchAndRewrite(StringFromFloatOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto fn = runtime.getOrCreateStringFromDouble(rewriter);
        auto call = LLVM::CallOp::create(rewriter, op.getLoc(), fn,
                                                   ValueRange{adaptor.getValue()});
        rewriter.replaceOp(op, call.getResult());
        return success();
    }
};

} // namespace

//===----------------------------------------------------------------------===//
// Allocation group lowering
//===----------------------------------------------------------------------===//

/// Returns `v` as an i64: an i64 unchanged, a `ptr addrspace(1)` or an unrealized cast of one through `slotValueToI64`,
/// and anything else through a new `unrealized_conversion_cast`.
static Value castToI64(OpBuilder &builder, Location loc, Value v) {
    if (v.getType().isInteger(64))
        return v;
    if (isHPtrLLVMType(v.getType())) {
        return slotValueToI64(builder, loc, v);
    }
    if (auto castOp = v.getDefiningOp<UnrealizedConversionCastOp>()) {
        if (castOp.getNumOperands() == 1 &&
            isHPtrLLVMType(castOp.getOperand(0).getType())) {
            return slotValueToI64(builder, loc, castOp.getOperand(0));
        }
    }
    auto i64Ty = IntegerType::get(builder.getContext(), 64);
    return UnrealizedConversionCastOp::create(builder, loc, i64Ty, v)
        .getResult(0);
}

/// Returns `v` as a `ptr addrspace(1)`: one unchanged, an i64 slot word through `slotI64ToValue`, an unrealized cast of
/// a `ptr addrspace(1)` as that pointer, and anything else through a new `unrealized_conversion_cast`.
static Value castToHPtr(OpBuilder &builder, Location loc, Value v) {
    if (isHPtrLLVMType(v.getType()))
        return v;
    auto hptrTy = LLVM::LLVMPointerType::get(builder.getContext(), /*addressSpace=*/1);
    if (v.getType().isInteger(64))
        return slotI64ToValue(builder, loc, v);
    if (auto castOp = v.getDefiningOp<UnrealizedConversionCastOp>()) {
        if (castOp.getNumOperands() == 1 &&
            isHPtrLLVMType(castOp.getOperand(0).getType()))
            return castOp.getOperand(0);
    }
    return UnrealizedConversionCastOp::create(builder, loc, hptrTy, v)
        .getResult(0);
}

/// Returns `v` as the word that an `eco_init_*_at` function takes for a field: a boxed value through `slotValueToI64`,
/// a narrower integer zero-extended, an f64 bitcast, an i64 unchanged, and anything else through `castToI64`.
///
/// The collector does not track the word of a boxed value, so it must go straight into the call.
static Value widenToI64ForInit(OpBuilder &builder, Location loc, Value v) {
    auto i64Ty = IntegerType::get(builder.getContext(), 64);
    Type ty = v.getType();
    if (ty.isInteger(64)) return v;
    if (isHPtrLLVMType(ty))
        return slotValueToI64(builder, loc, v);
    if (isa<eco::ValueType>(ty)) {
        // Cast to a pointer first. A direct cast from `!eco.value` to i64 could not be resolved once the conversion
        // has replaced the `!eco.value` with a `ptr addrspace(1)`.
        Value hptr = castToHPtr(builder, loc, v);
        return slotValueToI64(builder, loc, hptr);
    }
    if (auto intTy = dyn_cast<IntegerType>(ty)) {
        if (intTy.getWidth() < 64)
            return LLVM::ZExtOp::create(builder, loc, i64Ty, v);
    }
    if (ty.isF64())
        return LLVM::BitcastOp::create(builder, loc, i64Ty, v);
    return castToI64(builder, loc, v);
}

/// Emits the gc-leaf `eco_init_*_at` call that initialises the object of the group member `op` at `objPtr`, a plain
/// pointer into the group's region, and returns the object as a `ptr addrspace(1)`.
///
/// Two kinds of object are left unfinished. The fields of a record or custom are not set, and its slot kinds may be
/// incomplete, until `emitFieldStoresForOp` has stored both, which must happen before any call that can collect. The
/// text of a String is for the code that uses it to write.
///
/// `op` must be an `eco.allocate_string` or the construction of a cons cell, tuple, record or custom; any other op
/// reaches `llvm_unreachable`.
static Value emitInitAtPtr(
    OpBuilder &builder, Location loc,
    Operation *op, Value objPtr,
    const EcoRuntime &runtime) {

    auto *ctx = builder.getContext();
    auto i32Ty = IntegerType::get(ctx, 32);
    auto i64Ty = IntegerType::get(ctx, 64);

    if (auto allocStr = dyn_cast<AllocateStringOp>(op)) {
        auto length = LLVM::ConstantOp::create(builder,
            loc, i32Ty, static_cast<int32_t>(allocStr.getLength()));
        return LLVM::CallOp::create(builder,
            loc, runtime.getOrCreateInitStringAt(builder),
            ValueRange{objPtr, length}).getResult();
    }

    if (auto listOp = dyn_cast<ListConstructOp>(op)) {
        Value head = widenToI64ForInit(builder, loc, listOp.getHead());
        Value tail = castToHPtr(builder, loc, listOp.getTail());
        uint32_t headKind = static_cast<uint32_t>(listOp.getHeadKind()) & 0x3;
        auto headUnboxedVal = LLVM::ConstantOp::create(builder, loc, i32Ty, headKind);
        return LLVM::CallOp::create(builder,
            loc, runtime.getOrCreateInitConsAt(builder),
            ValueRange{objPtr, head, tail, headUnboxedVal}).getResult();
    }

    if (auto tuple2Op = dyn_cast<Tuple2ConstructOp>(op)) {
        Value a = widenToI64ForInit(builder, loc, tuple2Op.getA());
        Value b = widenToI64ForInit(builder, loc, tuple2Op.getB());
        auto unboxed = LLVM::ConstantOp::create(builder,
            loc, i32Ty, static_cast<int32_t>(tuple2Op.getUnboxedBitmap()));
        return LLVM::CallOp::create(builder,
            loc, runtime.getOrCreateInitTuple2At(builder),
            ValueRange{objPtr, a, b, unboxed}).getResult();
    }

    if (auto tuple3Op = dyn_cast<Tuple3ConstructOp>(op)) {
        Value a = widenToI64ForInit(builder, loc, tuple3Op.getA());
        Value b = widenToI64ForInit(builder, loc, tuple3Op.getB());
        Value c = widenToI64ForInit(builder, loc, tuple3Op.getC());
        auto unboxed = LLVM::ConstantOp::create(builder,
            loc, i32Ty, static_cast<int32_t>(tuple3Op.getUnboxedBitmap()));
        return LLVM::CallOp::create(builder,
            loc, runtime.getOrCreateInitTuple3At(builder),
            ValueRange{objPtr, a, b, c, unboxed}).getResult();
    }

    if (auto recOp = dyn_cast<RecordConstructOp>(op)) {
        auto fieldCount = LLVM::ConstantOp::create(builder,
            loc, i32Ty, static_cast<int32_t>(recOp.getFieldCount()));
        // The call zeroes the extension words but not the fields.
        const uint64_t hdrBits = packKinds(
            slotKindsOfTypes(recOp.getFields().take_front(recOp.getFieldCount()).getTypes()),
            layout::RecordHdrSlots).hdrBits;
        auto unboxedBitmap = LLVM::ConstantOp::create(builder,
            loc, i64Ty, static_cast<int64_t>(hdrBits));
        return LLVM::CallOp::create(builder,
            loc, runtime.getOrCreateInitRecordAt(builder),
            ValueRange{objPtr, fieldCount, unboxedBitmap}).getResult();
    }

    if (auto customOp = dyn_cast<CustomConstructOp>(op)) {
        auto tag = LLVM::ConstantOp::create(builder,
            loc, i32Ty, static_cast<int32_t>(customOp.getTag()));
        auto size = LLVM::ConstantOp::create(builder,
            loc, i32Ty, static_cast<int32_t>(customOp.getSize()));
        return LLVM::CallOp::create(builder,
            loc, runtime.getOrCreateInitCustomAt(builder),
            ValueRange{objPtr, tag, size}).getResult();
    }

    llvm_unreachable("unsupported op kind in emitInitAtPtr");
}

/// Emits a call of the gc-leaf `storeI64Func` for each non-zero extension kind word in `ext`, to store word `j` in slot
/// `n + j` of the record or custom `hptr`, which has `n` fields.
///
/// The object's extension words must already be zero, as an `eco_init_*_at` call leaves them.
static void storeNonZeroExtWords(OpBuilder &builder, Location loc, Value hptr,
                                 int64_t n, llvm::ArrayRef<uint64_t> ext,
                                 LLVM::LLVMFuncOp storeI64Func) {
    auto i32Ty = builder.getI32Type();
    auto i64Ty = builder.getI64Type();
    for (size_t j = 0; j < ext.size(); ++j) {
        if (ext[j] == 0) continue;
        auto idx = LLVM::ConstantOp::create(builder, loc, i32Ty, static_cast<int32_t>(n + j));
        auto w = LLVM::ConstantOp::create(builder, loc, i64Ty, static_cast<int64_t>(ext[j]));
        LLVM::CallOp::create(builder, loc, storeI64Func, ValueRange{hptr, idx, w});
    }
}

/// Emits gc-leaf calls that complete the object `hptr` of the group member `op` if it is a record or custom: they store
/// the fields, the non-zero extension kind words and, for a custom, the other slot kinds if any is not 0. A custom with
/// `_census_id` is counted by the constructor census here as well. For any other op nothing is emitted.
///
/// A field that is a key of `memberResultMap`, which maps the members' results to their objects, is stored as that
/// object. EcoGCPrepare forms no group in which a member uses another's result, so this should not arise.
static void emitFieldStoresForOp(
    OpBuilder &builder, Location loc,
    Operation *op, Value hptr,
    const llvm::DenseMap<Value, Value> &memberResultMap,
    const EcoRuntime &runtime) {

    auto *ctx = builder.getContext();
    auto i32Ty = IntegerType::get(ctx, 32);
    auto i64Ty = IntegerType::get(ctx, 64);

    if (auto recOp = dyn_cast<RecordConstructOp>(op)) {
        auto storeFunc = runtime.getOrCreateStoreRecordField(builder);
        auto storeI64Func = runtime.getOrCreateStoreRecordFieldI64(builder);
        auto storeF64Func = runtime.getOrCreateStoreRecordFieldF64(builder);
        int64_t fieldCount = recOp.getFieldCount();
        auto fields = recOp.getFields();

        for (int64_t i = 0; i < fieldCount; i++) {
            auto idx = LLVM::ConstantOp::create(builder, loc, i32Ty, static_cast<int32_t>(i));
            Value fieldVal = fields[i];
            Type origType = fieldVal.getType();

            auto it = memberResultMap.find(fieldVal);
            if (it != memberResultMap.end()) {
                LLVM::CallOp::create(builder, loc, storeFunc,
                    ValueRange{hptr, idx, it->second});
                continue;
            }

            if (origType.isF64()) {
                LLVM::CallOp::create(builder, loc, storeF64Func,
                    ValueRange{hptr, idx, fieldVal});
            } else if (origType.isInteger(1) || eco::isEcoCharType(origType)) {
                auto extended = LLVM::ZExtOp::create(builder, loc, i64Ty, fieldVal);
                LLVM::CallOp::create(builder, loc, storeI64Func,
                    ValueRange{hptr, idx, extended});
            } else if (origType.isInteger(64)) {
                LLVM::CallOp::create(builder, loc, storeI64Func,
                    ValueRange{hptr, idx, fieldVal});
            } else {
                Value valHPtr = castToHPtr(builder, loc, fieldVal);
                LLVM::CallOp::create(builder, loc, storeFunc,
                    ValueRange{hptr, idx, valHPtr});
            }
        }
        storeNonZeroExtWords(builder, loc, hptr, fieldCount,
            packKinds(slotKindsOfTypes(fields.take_front(fieldCount).getTypes()),
                      layout::RecordHdrSlots).ext,
            storeI64Func);
        return;
    }

    if (auto customOp = dyn_cast<CustomConstructOp>(op)) {
        auto storeFunc = runtime.getOrCreateStoreField(builder);
        auto storeI64Func = runtime.getOrCreateStoreFieldI64(builder);
        auto storeF64Func = runtime.getOrCreateStoreFieldF64(builder);
        auto setUnboxedFunc = runtime.getOrCreateSetUnboxed(builder);
        int64_t opSize = customOp.getSize();
        auto fields = customOp.getFields();

        // The call counts the allocation and puts the class id in the object's header.
        if (auto idAttr = customOp->getAttrOfType<IntegerAttr>("_census_id")) {
            auto idVal = LLVM::ConstantOp::create(builder, loc, i32Ty,
                                                  static_cast<int32_t>(idAttr.getInt() & 0x3FFF));
            LLVM::CallOp::create(builder, loc, runtime.getOrCreateCtorCensusMark(builder),
                                 ValueRange{hptr, idVal});
        }

        for (int64_t i = 0; i < opSize; i++) {
            auto idx = LLVM::ConstantOp::create(builder, loc, i32Ty, static_cast<int32_t>(i));
            Value fieldVal = fields[i];
            Type origType = fieldVal.getType();

            auto it = memberResultMap.find(fieldVal);
            if (it != memberResultMap.end()) {
                LLVM::CallOp::create(builder, loc, storeFunc,
                    ValueRange{hptr, idx, it->second});
                continue;
            }

            if (origType.isF64()) {
                LLVM::CallOp::create(builder, loc, storeF64Func,
                    ValueRange{hptr, idx, fieldVal});
            } else if (origType.isInteger(1) || eco::isEcoCharType(origType)) {
                auto extended = LLVM::ZExtOp::create(builder, loc, i64Ty, fieldVal);
                LLVM::CallOp::create(builder, loc, storeI64Func,
                    ValueRange{hptr, idx, extended});
            } else if (origType.isInteger(64)) {
                LLVM::CallOp::create(builder, loc, storeI64Func,
                    ValueRange{hptr, idx, fieldVal});
            } else {
                Value valHPtr = castToHPtr(builder, loc, fieldVal);
                LLVM::CallOp::create(builder, loc, storeFunc,
                    ValueRange{hptr, idx, valHPtr});
            }
        }

        PackedKinds pk = packKinds(slotKindsOfTypes(fields.take_front(opSize).getTypes()),
                                   layout::CustomHdrSlots);
        storeNonZeroExtWords(builder, loc, hptr, opSize, pk.ext, storeI64Func);
        int64_t bitmap = static_cast<int64_t>(pk.hdrBits);
        if (bitmap != 0) {
            auto bitmapVal = LLVM::ConstantOp::create(builder, loc, i64Ty, bitmap);
            LLVM::CallOp::create(builder, loc, setUnboxedFunc,
                ValueRange{hptr, bitmapVal});
        }
        return;
    }
}

/// Replaces the allocation group `group`, the leader and the members after it in order, with one allocation of their
/// total size and the initialisation of each object in it. The ops in `group` are erased, so its pointers dangle.
///
/// The leader's block is split before the leader:
///
/// - The first part calls the gc-leaf `eco_gc_alloc_region_fast` and branches on whether the result is null.
/// - The fast block, for a non-null result, initialises the objects in that region.
/// - The slow block does the same in a region from `eco_gc_alloc_region_slow`, which may collect.
/// - The merge block takes the objects as arguments, stores the fields of records and customs, and goes on with the ops
///   from the leader onwards. The fields are stored there so that the code for it is emitted once, not on both paths.
///
/// No member may use another member's result, because the objects are initialised before the merge block that defines
/// the results. EcoGCPrepare ends a group at such a use.
static void lowerOneAllocGroup(
    SmallVectorImpl<Operation*> &group,
    const EcoRuntime &runtime) {

    Operation *leader = group.front();
    auto loc = leader->getLoc();
    auto *ctx = leader->getContext();
    auto i64Ty = IntegerType::get(ctx, 64);
    auto i8Ty = IntegerType::get(ctx, 8);
    auto ptrTy = LLVM::LLVMPointerType::get(ctx);
    size_t groupSize = group.size();

    int64_t totalBytes = 0;
    SmallVector<int64_t, 8> offsets;
    for (auto *op : group) {
        offsets.push_back(totalBytes);
        totalBytes += computeAllocSize(op);
    }

    Block *origBlock = leader->getBlock();
    Region *parentRegion = origBlock->getParent();

    // `afterBlock` only holds the ops from the leader onwards until they move to the merge block.
    Block *afterBlock = origBlock->splitBlock(leader);

    Block *fastBlock = new Block();
    Block *slowBlock = new Block();
    Block *mergeBlock = new Block();
    parentRegion->getBlocks().insertAfter(Region::iterator(origBlock), fastBlock);
    parentRegion->getBlocks().insertAfter(Region::iterator(fastBlock), slowBlock);
    parentRegion->getBlocks().insertAfter(Region::iterator(slowBlock), mergeBlock);

    auto hptrTy = LLVM::LLVMPointerType::get(ctx, /*addressSpace=*/1);
    for (size_t i = 0; i < groupSize; i++)
        mergeBlock->addArgument(hptrTy, loc);

    mergeBlock->getOperations().splice(
        mergeBlock->end(), afterBlock->getOperations());
    afterBlock->erase();

    OpBuilder builder(ctx);

    builder.setInsertionPointToEnd(origBlock);

    auto totalBytesVal = LLVM::ConstantOp::create(builder, loc, i64Ty, totalBytes);
    auto baseFastCall = LLVM::CallOp::create(builder,
        loc, runtime.getOrCreateAllocRegionFast(builder),
        ValueRange{totalBytesVal});
    Value baseFastPtr = baseFastCall.getResult();

    auto nullPtr = LLVM::ZeroOp::create(builder, loc, ptrTy);
    auto isNull = LLVM::ICmpOp::create(builder,
        loc, LLVM::ICmpPredicate::eq, baseFastPtr, nullPtr);

    cf::CondBranchOp::create(builder,
        loc, isNull, slowBlock, ValueRange{},
        fastBlock, ValueRange{});

    builder.setInsertionPointToEnd(fastBlock);
    SmallVector<Value, 8> fastHPtrs;
    for (size_t i = 0; i < groupSize; i++) {
        Value offsetVal = LLVM::ConstantOp::create(builder, loc, i64Ty, offsets[i]);
        Value objPtr = LLVM::GEPOp::create(builder,
            loc, ptrTy, i8Ty, baseFastPtr, ValueRange{offsetVal});
        Value hptr = emitInitAtPtr(builder, loc, group[i], objPtr, runtime);
        fastHPtrs.push_back(hptr);
    }
    cf::BranchOp::create(builder, loc, mergeBlock, fastHPtrs);

    builder.setInsertionPointToEnd(slowBlock);

    auto totalBytesValSlow = LLVM::ConstantOp::create(builder, loc, i64Ty, totalBytes);
    auto baseSlowCall = LLVM::CallOp::create(builder,
        loc, runtime.getOrCreateAllocRegionSlow(builder),
        ValueRange{totalBytesValSlow});
    Value baseSlowPtr = baseSlowCall.getResult();

    SmallVector<Value, 8> slowHPtrs;
    for (size_t i = 0; i < groupSize; i++) {
        Value offsetVal = LLVM::ConstantOp::create(builder, loc, i64Ty, offsets[i]);
        Value objPtr = LLVM::GEPOp::create(builder,
            loc, ptrTy, i8Ty, baseSlowPtr, ValueRange{offsetVal});
        Value hptr = emitInitAtPtr(builder, loc, group[i], objPtr, runtime);
        slowHPtrs.push_back(hptr);
    }
    cf::BranchOp::create(builder, loc, mergeBlock, slowHPtrs);

    builder.setInsertionPointToStart(mergeBlock);

    llvm::DenseMap<Value, Value> memberResultMap;
    auto ecoValueTy = eco::ValueType::get(ctx);
    SmallVector<Value, 8> ecoResults;

    for (size_t i = 0; i < groupSize; i++) {
        Value mergeArg = mergeBlock->getArgument(i);
        memberResultMap[group[i]->getResult(0)] = mergeArg;

        Value ecoVal = UnrealizedConversionCastOp::create(builder,
            loc, ecoValueTy, mergeArg).getResult(0);
        ecoResults.push_back(ecoVal);
    }

    for (size_t i = 0; i < groupSize; i++) {
        Value hptr = mergeBlock->getArgument(i);
        emitFieldStoresForOp(builder, loc, group[i], hptr,
                             memberResultMap, runtime);
    }

    for (size_t i = 0; i < groupSize; i++)
        group[i]->getResult(0).replaceAllUsesWith(ecoResults[i]);

    for (auto it = group.rbegin(); it != group.rend(); ++it)
        (*it)->erase();
}

void eco::detail::lowerAllocGroups(ModuleOp module, const EcoRuntime &runtime) {
    // Every group is found before any is lowered, because lowering one splits blocks.
    SmallVector<SmallVector<Operation*, 4>> allGroups;

    for (auto funcOp : module.getOps<func::FuncOp>()) {
        if (funcOp.isExternal()) continue;

        for (auto &region : funcOp->getRegions()) {
            for (auto &block : region) {
                for (auto &op : block) {
                    auto groupSizeAttr = op.getAttrOfType<IntegerAttr>("eco.gc_group_size");
                    if (!groupSizeAttr || op.hasAttr("eco.gc_group_member"))
                        continue;
                    int64_t groupSize = groupSizeAttr.getInt();
                    if (groupSize <= 1) continue;

                    // The members follow the leader, but SpanToLLVM, which runs between EcoGCPrepare and this lowering,
                    // may have put an `unrealized_conversion_cast` of a member's result after that member. The cast is
                    // skipped. It ends up after the merge block's field stores and reads the member's replaced result,
                    // so its operand is still defined before it. Any other op, or a member that reads a skipped cast,
                    // cuts the group: the members before the cut are lowered together if there are at least two, and
                    // all others are left to the patterns.
                    SmallVector<Operation*, 4> group;
                    group.push_back(&op);
                    llvm::SmallPtrSet<Operation*, 4> skipped;
                    auto isGroupResult = [&](Value v) {
                        Operation *d = v.getDefiningOp();
                        return d && llvm::is_contained(group, d);
                    };
                    Operation *next = op.getNextNode();
                    while (static_cast<int64_t>(group.size()) < groupSize && next) {
                        if (next->hasAttr("eco.gc_group_member")) {
                            bool readsSkipped = llvm::any_of(next->getOperands(), [&](Value v) {
                                Operation *d = v.getDefiningOp();
                                return d && skipped.contains(d);
                            });
                            if (readsSkipped) break;
                            group.push_back(next);
                        } else if (isa<UnrealizedConversionCastOp>(next) &&
                                   llvm::all_of(next->getOperands(), isGroupResult)) {
                            skipped.insert(next);
                        } else {
                            break;
                        }
                        next = next->getNextNode();
                    }
                    if (static_cast<int64_t>(group.size()) < groupSize) {
                        int64_t orphans = groupSize - static_cast<int64_t>(group.size());
                        for (Operation *o = next; o && orphans > 0; o = o->getNextNode()) {
                            if (o->hasAttr("eco.gc_group_member")) {
                                o->removeAttr("eco.gc_group_member");
                                --orphans;
                            }
                        }
                        op.setAttr("eco.gc_group_size",
                                   IntegerAttr::get(IntegerType::get(op.getContext(), 64), group.size()));
                        if (group.size() <= 1) continue;
                    }
                    allGroups.push_back(std::move(group));
                }
            }
        }
    }

    for (auto &group : allGroups) {
        lowerOneAllocGroup(group, runtime);
    }
}

//===----------------------------------------------------------------------===//
// GC pointers in value-level aggregate types
//===----------------------------------------------------------------------===//

bool eco::detail::containsGCPointer(Type t) {
    if (isa<eco::ValueType>(t))
        return true;
    if (auto tup2 = dyn_cast<eco::Tuple2Type>(t))
        return containsGCPointer(tup2.getFirst()) ||
               containsGCPointer(tup2.getSecond());
    if (auto tup3 = dyn_cast<eco::Tuple3Type>(t))
        return containsGCPointer(tup3.getFirst()) ||
               containsGCPointer(tup3.getSecond()) ||
               containsGCPointer(tup3.getThird());
    if (auto rec = dyn_cast<eco::RecordType>(t)) {
        for (Type f : rec.getFields())
            if (containsGCPointer(f)) return true;
        return false;
    }
    if (auto cus = dyn_cast<eco::CustomType>(t)) {
        for (Type f : cus.getFields())
            if (containsGCPointer(f)) return true;
        return false;
    }
    if (auto cons = dyn_cast<eco::ConsType>(t))
        return containsGCPointer(cons.getHead()) ||
               containsGCPointer(cons.getTail());
    return false;
}

//===----------------------------------------------------------------------===//
// Pattern Population
//===----------------------------------------------------------------------===//

void eco::detail::populateEcoHeapPatterns(
    EcoTypeConverter &typeConverter,
    RewritePatternSet &patterns,
    const EcoRuntime &runtime) {

    auto *ctx = patterns.getContext();
    patterns.add<BoxOpLowering>(typeConverter, ctx, runtime);
    patterns.add<UnboxOpLowering>(typeConverter, ctx, runtime);
    patterns.add<AllocateOpLowering>(typeConverter, ctx, runtime);
    patterns.add<AllocateStringOpLowering>(typeConverter, ctx, runtime);
    patterns.add<ListConstructOpLowering>(typeConverter, ctx, runtime);
    patterns.add<ListHeadOpLowering>(typeConverter, ctx, runtime);
    patterns.add<ListTailOpLowering>(typeConverter, ctx, runtime);
    patterns.add<Tuple2ConstructOpLowering>(typeConverter, ctx, runtime);
    patterns.add<Tuple3ConstructOpLowering>(typeConverter, ctx, runtime);
    patterns.add<Tuple2ProjectOpLowering>(typeConverter, ctx, runtime);
    patterns.add<Tuple3ProjectOpLowering>(typeConverter, ctx, runtime);
    patterns.add<RecordConstructOpLowering>(typeConverter, ctx, runtime);
    patterns.add<RecordProjectOpLowering>(typeConverter, ctx, runtime);
    patterns.add<CustomConstructOpLowering>(typeConverter, ctx, runtime);
    patterns.add<CustomProjectOpLowering>(typeConverter, ctx, runtime);
    patterns.add<StringFromIntOpLowering>(typeConverter, ctx, runtime);
    patterns.add<StringFromFloatOpLowering>(typeConverter, ctx, runtime);
    patterns.add<StringAppendOpLowering>(typeConverter, ctx, runtime);
    patterns.add<ListAppendOpLowering>(typeConverter, ctx, runtime);
}
