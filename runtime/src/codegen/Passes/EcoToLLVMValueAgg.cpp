//===- EcoToLLVMValueAgg.cpp - Value-aggregate lowering patterns ----------===//
//
// The native lowering can keep a tuple, record, custom value, cons cell or closure environment in SSA registers
// instead of on the heap. Such a value is a *value aggregate*. This file lowers the operations that build value
// aggregates and that move them to and from the heap.
//
// A value aggregate has an eco aggregate type, such as `!eco.tuple2` or `!eco.closure_env`, which the type
// converter turns into an LLVM struct with one element per field. Building one (`eco.make.*`, other than
// `eco.make.closure`) is a chain of `insertvalue`s, and reading a slot of a closure environment
// (`eco.project.closure`) is one `extractvalue`. The projections from the other value aggregates are lowered in
// EcoToLLVMHeap.cpp, and `eco.project.closure` on a heap closure in EcoToLLVMClosures.cpp.
//
// Most of this file is the three operations that touch the heap:
//
// - `eco.to_heap` allocates a heap object and stores the fields of a value aggregate into it.
// - `eco.from_heap` loads the fields of a heap object into a value aggregate.
// - `eco.make.closure` allocates a Closure and stores the captures of a closure environment into it.
//
// Two facts shape them. The first is that an allocation may run a collection, which can move heap objects.
// RS4GC, the LLVM pass that makes generated code pick up the new addresses, updates a pointer held as a value
// of its own but not one inside a struct. `eco.to_heap` therefore takes every field out of the struct before it
// allocates. `eco.make.closure` takes the captures out afterwards and relies on a later step:
// `EcoPtrIntVerify.h` describes a fold, run before RS4GC, that replaces an `extractvalue` by the value that was
// put into the struct. The fold can do so only where the environment is built in the same function and does not
// pass through a block argument. Elsewhere a boxed capture would be left with its old address, so the
// `eco-to-llvm` pass rejects an environment with a boxed capture that is a function argument or result, a block
// argument, or a result of an op with regions.
//
// The second is that a heap object records the kinds of its slots: 0 for a boxed value, 1 for a raw Int, 2 for a raw
// Float, 3 for a raw Char. The tail of a cons cell is the exception: it is always boxed, and no kind is recorded for
// it. The kind of a stored field comes from its type before conversion (`slotKindOf`), not from an attribute, except
// that for a cons cell's head the op's `head_kind` is used if it is not 0. A closure also records a kind for each
// parameter not yet supplied, always 0, and the kind of its result, which is an attribute.
//
// An object is allocated in one of two ways. When `inlineAllocEnabled()` holds and the object is at most 4096
// bytes, the allocation is inline, the header is a constant, and the fields are stored directly. Otherwise an
// `eco_alloc_*` function is called. After such a call the fields of a tuple, record or custom value are stored
// directly when `inlineDerefExtEnabled()` holds and by calls of `eco_store_*` functions when it does not. A cons
// cell's are then always stored by calls, and a closure's captures always directly.
//
//===----------------------------------------------------------------------===//

#include "EcoToLLVMInternal.h"
#include "../dialect/EcoDialect.h"
#include "../dialect/EcoOps.h"

using namespace mlir;
using namespace eco;
using namespace eco::detail;

namespace {

//===----------------------------------------------------------------------===//
// Helpers
//===----------------------------------------------------------------------===//

/// Emits the `insertvalue`s that build a value of the LLVM struct type `structTy` whose field i is `elements[i]`, and
/// returns that value. A field past the end of `elements` is left undefined.
static Value buildStruct(ConversionPatternRewriter &rewriter, Location loc,
                         Type structTy, ValueRange elements) {
    Value agg = LLVM::UndefOp::create(rewriter, loc, structTy);
    for (auto [i, e] : llvm::enumerate(elements)) {
        agg = LLVM::InsertValueOp::create(rewriter,
            loc, agg, e, ArrayRef<int64_t>{static_cast<int64_t>(i)});
    }
    return agg;
}

/// Returns `val` as the i64 word that a heap slot holds: a boxed value through `heapStoreValueToI64`, a narrower
/// integer zero-extended, an f64 bitcast, and anything else, an i64 included, unchanged.
///
/// The collector does not track the word of a boxed value, so the caller must use it at once, in a store or as an
/// argument of a gc-leaf call. `widenFieldToI64` in EcoToLLVMHeap.cpp is a separate copy of this function, and the two
/// must change together.
static Value widenFieldToI64Local(Value val, Location loc,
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

/// Returns the slot kinds of `elements`, as `slotKindOf` gives them, packed 2 bits each into one word with the first
/// in the lowest bits. There must be at most 32 elements; this is asserted.
static int64_t kindBitmapFor(ArrayRef<Type> elements) {
    assert(elements.size() <= 32 && "kindBitmapFor: more kinds than one word");
    SmallVector<uint8_t> kinds;
    for (Type t : elements)
        kinds.push_back(slotKindOf(t));
    return static_cast<int64_t>(kindsWord(kinds, 0, elements.size()));
}

/// Emits an `extractvalue` of field `index` of the struct value `agg`, and returns it. `fieldTy` must be the field's
/// LLVM type.
static Value extractField(ConversionPatternRewriter &rewriter, Location loc,
                          Value agg, int64_t index, Type fieldTy) {
    return LLVM::ExtractValueOp::create(rewriter,
        loc, fieldTy, agg, ArrayRef<int64_t>{index});
}

//===----------------------------------------------------------------------===//
// eco.make.* -> insertvalue chain
//===----------------------------------------------------------------------===//

/// The lowering of `eco.make.tuple2` to an LLVM struct of its operands, in order.
struct Tuple2MakeOpLowering : public OpConversionPattern<Tuple2MakeOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(Tuple2MakeOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        Type structTy = getTypeConverter()->convertType(op.getResult().getType());
        if (!structTy) return failure();
        Value result = buildStruct(rewriter, op.getLoc(), structTy,
                                   {adaptor.getA(), adaptor.getB()});
        rewriter.replaceOp(op, result);
        return success();
    }
};

/// The lowering of `eco.make.tuple3` to an LLVM struct of its operands, in order.
struct Tuple3MakeOpLowering : public OpConversionPattern<Tuple3MakeOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(Tuple3MakeOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        Type structTy = getTypeConverter()->convertType(op.getResult().getType());
        if (!structTy) return failure();
        Value result = buildStruct(rewriter, op.getLoc(), structTy,
                                   {adaptor.getA(), adaptor.getB(), adaptor.getC()});
        rewriter.replaceOp(op, result);
        return success();
    }
};

/// The lowering of `eco.make.record` to an LLVM struct of its operands, in order.
struct RecordMakeOpLowering : public OpConversionPattern<RecordMakeOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(RecordMakeOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        Type structTy = getTypeConverter()->convertType(op.getResult().getType());
        if (!structTy) return failure();
        Value result = buildStruct(rewriter, op.getLoc(), structTy,
                                   adaptor.getFields());
        rewriter.replaceOp(op, result);
        return success();
    }
};

/// The lowering of `eco.make.custom` to an LLVM struct of its operands, in order. The constructor tag is not part of
/// the struct.
///
/// An op with a `_census_id` attribute also gets a call of `eco_ctor_census_count`, which counts, each time it runs,
/// one construction in registers for that id.
struct CustomMakeOpLowering : public OpConversionPattern<CustomMakeOp> {
    const EcoRuntime &runtime; ///< Must outlive the pattern.

    /// Creates the pattern, which keeps references to `typeConverter` and `runtime`. Both must outlive it.
    CustomMakeOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                         const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    LogicalResult
    matchAndRewrite(CustomMakeOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        Type structTy = getTypeConverter()->convertType(op.getResult().getType());
        if (!structTy) return failure();
        if (auto idAttr = op->getAttrOfType<IntegerAttr>("_census_id")) {
            auto i32Ty = rewriter.getI32Type();
            auto idVal = LLVM::ConstantOp::create(rewriter, op.getLoc(), i32Ty,
                                                  static_cast<int32_t>(idAttr.getInt() & 0x7FFF));
            auto whichVal = LLVM::ConstantOp::create(rewriter, op.getLoc(), i32Ty, 1);
            LLVM::CallOp::create(rewriter, op.getLoc(), runtime.getOrCreateCtorCensusCount(rewriter),
                                 ValueRange{idVal, whichVal});
        }
        Value result = buildStruct(rewriter, op.getLoc(), structTy,
                                   adaptor.getFields());
        rewriter.replaceOp(op, result);
        return success();
    }
};

/// The lowering of `eco.make.cons` to an LLVM struct of its operands, in order.
struct ConsMakeOpLowering : public OpConversionPattern<ConsMakeOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(ConsMakeOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        Type structTy = getTypeConverter()->convertType(op.getResult().getType());
        if (!structTy) return failure();
        Value result = buildStruct(rewriter, op.getLoc(), structTy,
                                   {adaptor.getHead(), adaptor.getTail()});
        rewriter.replaceOp(op, result);
        return success();
    }
};

/// The lowering of `eco.make.closure_env` to an LLVM struct of its operands, in order.
struct ClosureEnvMakeOpLowering : public OpConversionPattern<ClosureEnvMakeOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(ClosureEnvMakeOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        Type structTy = getTypeConverter()->convertType(op.getResult().getType());
        if (!structTy) return failure();
        Value result = buildStruct(rewriter, op.getLoc(), structTy,
                                   adaptor.getCaptures());
        rewriter.replaceOp(op, result);
        return success();
    }
};

//===----------------------------------------------------------------------===//
// eco.to_heap
//===----------------------------------------------------------------------===//

/// The lowering of `eco.to_heap`, which allocates the heap object for a tuple, record, custom value or cons cell held
/// in a struct, and stores its fields.
///
/// The object is laid out as the matching `eco.construct.*` lowering in EcoToLLVMHeap.cpp lays it out, except that a
/// custom value gets no constructor-census id and no hash slot, which `eco.construct.custom` can add. For a closure
/// environment the match fails; `eco.make.closure` is the operation that puts one on the heap.
///
/// Nothing between the allocation and the last store can collect. That matters because the payload of an inline
/// allocation is not zeroed by default, so until then a slot may hold anything.
struct ToHeapOpLowering : public OpConversionPattern<ToHeapOp> {
    const EcoRuntime &runtime; ///< Must outlive the pattern.

    /// Creates the pattern, which keeps references to `typeConverter` and `runtime`. Both must outlive it.
    ToHeapOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                     const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    LogicalResult
    matchAndRewrite(ToHeapOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto *ctx = rewriter.getContext();
        auto i32Ty = IntegerType::get(ctx, 32);
        auto i64Ty = IntegerType::get(ctx, 64);

        Type srcTy = op.getValue().getType();
        Value agg = adaptor.getValue();

        // -------- Tuple2 ---------------------------------------------------
        if (auto tup2 = dyn_cast<eco::Tuple2Type>(srcTy)) {
            Type elts[2] = { tup2.getFirst(), tup2.getSecond() };
            Type llvmElts[2] = {
                getTypeConverter()->convertType(elts[0]),
                getTypeConverter()->convertType(elts[1])
            };
            // Extracted before the allocation, so that RS4GC can relocate a boxed field across it.
            Value a = extractField(rewriter, loc, agg, 0, llvmElts[0]);
            Value b = extractField(rewriter, loc, agg, 1, llvmElts[1]);

            int64_t mask = kindBitmapFor(elts);

            if (inlineAllocEnabled()) {
                uint64_t header = value_enc::composeHeader(
                    value_enc::TagTuple2,
                    static_cast<uint64_t>(mask) & 0xF, layout::Tuple2Size);
                Value tuple = emitInlineAllocWithHeader(
                    rewriter, loc, runtime, layout::Tuple2Size, header);
                emitFreshFieldStore(rewriter, loc, tuple,
                    layout::Tuple2FirstOffset, a, elts[0]);
                emitFreshFieldStore(rewriter, loc, tuple,
                    layout::Tuple2FirstOffset + layout::PtrSize, b, elts[1]);
                rewriter.replaceOp(op, tuple);
                return success();
            }

            auto unboxedVal = LLVM::ConstantOp::create(rewriter,
                loc, i32Ty, static_cast<int32_t>(mask));

            Value tuple = emitAllocWithSafepoint(
                op, rewriter, runtime,
                runtime.getOrCreateAllocTuple2Uninit(rewriter),
                ValueRange{unboxedVal});

            auto storeFieldBoxed = runtime.getOrCreateStoreTupleField(rewriter);
            auto storeFieldI64   = runtime.getOrCreateStoreTupleFieldI64(rewriter);
            auto storeFieldF64   = runtime.getOrCreateStoreTupleFieldF64(rewriter);

            auto storeOne = [&](unsigned idx, Value v, Type origTy) {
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
                    Value widened = widenFieldToI64Local(v, loc, rewriter);
                    LLVM::CallOp::create(rewriter, loc, storeFieldI64,
                        ValueRange{tuple, idxVal, widened});
                } else {
                    LLVM::CallOp::create(rewriter, loc, storeFieldBoxed,
                        ValueRange{tuple, idxVal, v});
                }
            };
            storeOne(0, a, elts[0]);
            storeOne(1, b, elts[1]);
            rewriter.replaceOp(op, tuple);
            return success();
        }

        // -------- Tuple3 ---------------------------------------------------
        if (auto tup3 = dyn_cast<eco::Tuple3Type>(srcTy)) {
            Type elts[3] = { tup3.getFirst(), tup3.getSecond(), tup3.getThird() };
            Type llvmElts[3] = {
                getTypeConverter()->convertType(elts[0]),
                getTypeConverter()->convertType(elts[1]),
                getTypeConverter()->convertType(elts[2])
            };
            Value a = extractField(rewriter, loc, agg, 0, llvmElts[0]);
            Value b = extractField(rewriter, loc, agg, 1, llvmElts[1]);
            Value c = extractField(rewriter, loc, agg, 2, llvmElts[2]);

            int64_t mask = kindBitmapFor(elts);

            if (inlineAllocEnabled()) {
                uint64_t header = value_enc::composeHeader(
                    value_enc::TagTuple3,
                    static_cast<uint64_t>(mask) & 0x3F, layout::Tuple3Size);
                Value tuple = emitInlineAllocWithHeader(
                    rewriter, loc, runtime, layout::Tuple3Size, header);
                emitFreshFieldStore(rewriter, loc, tuple,
                    layout::Tuple3FirstOffset, a, elts[0]);
                emitFreshFieldStore(rewriter, loc, tuple,
                    layout::Tuple3FirstOffset + layout::PtrSize, b, elts[1]);
                emitFreshFieldStore(rewriter, loc, tuple,
                    layout::Tuple3FirstOffset + 2 * layout::PtrSize, c, elts[2]);
                rewriter.replaceOp(op, tuple);
                return success();
            }

            auto unboxedVal = LLVM::ConstantOp::create(rewriter,
                loc, i32Ty, static_cast<int32_t>(mask));

            Value tuple = emitAllocWithSafepoint(
                op, rewriter, runtime,
                runtime.getOrCreateAllocTuple3Uninit(rewriter),
                ValueRange{unboxedVal});

            auto storeFieldBoxed = runtime.getOrCreateStoreTupleField(rewriter);
            auto storeFieldI64   = runtime.getOrCreateStoreTupleFieldI64(rewriter);
            auto storeFieldF64   = runtime.getOrCreateStoreTupleFieldF64(rewriter);

            auto storeOne = [&](unsigned idx, Value v, Type origTy) {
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
                    Value widened = widenFieldToI64Local(v, loc, rewriter);
                    LLVM::CallOp::create(rewriter, loc, storeFieldI64,
                        ValueRange{tuple, idxVal, widened});
                } else {
                    LLVM::CallOp::create(rewriter, loc, storeFieldBoxed,
                        ValueRange{tuple, idxVal, v});
                }
            };
            storeOne(0, a, elts[0]);
            storeOne(1, b, elts[1]);
            storeOne(2, c, elts[2]);
            rewriter.replaceOp(op, tuple);
            return success();
        }

        // -------- Record ---------------------------------------------------
        if (auto rec = dyn_cast<eco::RecordType>(srcTy)) {
            ArrayRef<Type> fields = rec.getFields();
            int64_t fieldCount = static_cast<int64_t>(fields.size());
            // The kinds of the first 32 fields go in the word after the header, and the rest in K extension kind
            // words after the last field.
            PackedKinds pk = packKinds(slotKindsOfTypes(fields), layout::RecordHdrSlots);
            const uint64_t K = pk.ext.size();
            const int64_t mask = static_cast<int64_t>(pk.hdrBits);

            // Extracted before the allocation, as for a tuple.
            SmallVector<Value, 8> extracted;
            extracted.reserve(fieldCount);
            for (int64_t i = 0; i < fieldCount; ++i) {
                Type llvmElt = getTypeConverter()->convertType(fields[i]);
                extracted.push_back(extractField(rewriter, loc, agg, i, llvmElt));
            }

            uint64_t recByteSize = layout::recordByteSize(static_cast<uint64_t>(fieldCount));
            if (inlineAllocEnabled() && recByteSize <= 4096) {
                uint64_t header = value_enc::composeHeader(
                    value_enc::TagRecord, K, static_cast<uint64_t>(fieldCount));
                Value objHPtr = emitInlineAllocWithHeader(
                    rewriter, loc, runtime, recByteSize, header);
                emitInlineAllocMetaWord(rewriter, loc, objHPtr,
                                        static_cast<uint64_t>(mask));
                for (int64_t i = 0; i < fieldCount; ++i) {
                    emitFreshFieldStore(rewriter, loc, objHPtr,
                        layout::RecordFieldsOffset + i * layout::PtrSize,
                        extracted[i], fields[i]);
                }
                emitExtKindWordStores(rewriter, loc, objHPtr, layout::RecordFieldsOffset,
                                      static_cast<uint64_t>(fieldCount), pk.ext);
                rewriter.replaceOp(op, objHPtr);
                return success();
            }

            auto fieldCountVal = LLVM::ConstantOp::create(rewriter,
                loc, i32Ty, static_cast<int32_t>(fieldCount));
            auto unboxedBitmapVal = LLVM::ConstantOp::create(rewriter,
                loc, i64Ty, mask);

            Value objHPtr = emitAllocWithSafepoint(
                op, rewriter, runtime,
                runtime.getOrCreateAllocRecord(rewriter),
                ValueRange{fieldCountVal, unboxedBitmapVal});

            auto storeFunc    = runtime.getOrCreateStoreRecordField(rewriter);
            auto storeI64Func = runtime.getOrCreateStoreRecordFieldI64(rewriter);
            auto storeF64Func = runtime.getOrCreateStoreRecordFieldF64(rewriter);

            for (int64_t i = 0; i < fieldCount; ++i) {
                Type origTy = fields[i];
                Value fieldVal = extracted[i];
                if (inlineDerefExtEnabled()) {
                    emitFreshFieldStore(rewriter, loc, objHPtr,
                        layout::RecordFieldsOffset + i * layout::PtrSize, fieldVal, origTy);
                    continue;
                }
                auto idx = LLVM::ConstantOp::create(rewriter,
                    loc, i32Ty, static_cast<int32_t>(i));
                if (origTy.isF64()) {
                    LLVM::CallOp::create(rewriter, loc, storeF64Func,
                        ValueRange{objHPtr, idx, fieldVal});
                } else if (origTy.isInteger(64)) {
                    LLVM::CallOp::create(rewriter, loc, storeI64Func,
                        ValueRange{objHPtr, idx, fieldVal});
                } else if (origTy.isInteger(1) || eco::isEcoCharType(origTy)) {
                    Value widened = widenFieldToI64Local(fieldVal, loc, rewriter);
                    LLVM::CallOp::create(rewriter, loc, storeI64Func,
                        ValueRange{objHPtr, idx, widened});
                } else {
                    LLVM::CallOp::create(rewriter, loc, storeFunc,
                        ValueRange{objHPtr, idx, fieldVal});
                }
            }
            emitExtKindWordStoresCall(rewriter, loc, objHPtr, layout::RecordFieldsOffset,
                                      static_cast<uint64_t>(fieldCount), pk.ext, storeI64Func);
            rewriter.replaceOp(op, objHPtr);
            return success();
        }

        // -------- Custom ---------------------------------------------------
        if (auto cus = dyn_cast<eco::CustomType>(srcTy)) {
            ArrayRef<Type> fields = cus.getFields();
            int64_t fieldCount = static_cast<int64_t>(fields.size());
            // As for a record, but the word after the header holds the kinds of only 24 fields.
            PackedKinds pk = packKinds(slotKindsOfTypes(fields), layout::CustomHdrSlots);
            const uint64_t K = pk.ext.size();
            const int64_t mask = static_cast<int64_t>(pk.hdrBits);

            // Extracted before the allocation, as for a tuple.
            SmallVector<Value, 8> extracted;
            extracted.reserve(fieldCount);
            for (int64_t i = 0; i < fieldCount; ++i) {
                Type llvmElt = getTypeConverter()->convertType(fields[i]);
                extracted.push_back(extractField(rewriter, loc, agg, i, llvmElt));
            }

            // The constructor tag (bits 0 to 15) and the kinds (the bits above) share the word after the header. The
            // inline path stores it whole; the other path sets the kinds with `eco_set_unboxed`.
            uint64_t cusByteSize = layout::customByteSize(static_cast<uint64_t>(fieldCount));
            if (inlineAllocEnabled() && cusByteSize <= 4096) {
                uint64_t bitmap = static_cast<uint64_t>(mask);
                assert((bitmap >> 48) == 0 &&
                       "Custom unboxed bitmap overflow (>48 bits)");
                uint64_t header = value_enc::composeHeader(
                    value_enc::TagCustom, K, static_cast<uint64_t>(fieldCount));
                uint64_t meta = (static_cast<uint64_t>(op.getTag()) & 0xFFFF)
                              | (bitmap << 16);
                Value objHPtr = emitInlineAllocWithHeader(
                    rewriter, loc, runtime, cusByteSize, header);
                emitInlineAllocMetaWord(rewriter, loc, objHPtr, meta);
                for (int64_t i = 0; i < fieldCount; ++i) {
                    emitFreshFieldStore(rewriter, loc, objHPtr,
                        layout::CustomFieldsOffset + i * layout::PtrSize,
                        extracted[i], fields[i]);
                }
                emitExtKindWordStores(rewriter, loc, objHPtr, layout::CustomFieldsOffset,
                                      static_cast<uint64_t>(fieldCount), pk.ext);
                rewriter.replaceOp(op, objHPtr);
                return success();
            }

            auto tagVal = LLVM::ConstantOp::create(rewriter,
                loc, i32Ty, static_cast<int32_t>(op.getTag()));
            auto sizeVal = LLVM::ConstantOp::create(rewriter,
                loc, i32Ty, static_cast<int32_t>(fieldCount));

            Value objHPtr = emitAllocWithSafepoint(
                op, rewriter, runtime,
                runtime.getOrCreateAllocCustom(rewriter),
                ValueRange{tagVal, sizeVal});

            auto storeFunc    = runtime.getOrCreateStoreField(rewriter);
            auto storeI64Func = runtime.getOrCreateStoreFieldI64(rewriter);
            auto storeF64Func = runtime.getOrCreateStoreFieldF64(rewriter);
            auto setUnboxed   = runtime.getOrCreateSetUnboxed(rewriter);

            for (int64_t i = 0; i < fieldCount; ++i) {
                Type origTy = fields[i];
                Value fieldVal = extracted[i];
                if (inlineDerefExtEnabled()) {
                    emitFreshFieldStore(rewriter, loc, objHPtr,
                        layout::CustomFieldsOffset + i * layout::PtrSize, fieldVal, origTy);
                    continue;
                }
                auto idx = LLVM::ConstantOp::create(rewriter,
                    loc, i32Ty, static_cast<int32_t>(i));
                if (origTy.isF64()) {
                    LLVM::CallOp::create(rewriter, loc, storeF64Func,
                        ValueRange{objHPtr, idx, fieldVal});
                } else if (origTy.isInteger(64)) {
                    LLVM::CallOp::create(rewriter, loc, storeI64Func,
                        ValueRange{objHPtr, idx, fieldVal});
                } else if (origTy.isInteger(1) || eco::isEcoCharType(origTy)) {
                    Value widened = widenFieldToI64Local(fieldVal, loc, rewriter);
                    LLVM::CallOp::create(rewriter, loc, storeI64Func,
                        ValueRange{objHPtr, idx, widened});
                } else {
                    LLVM::CallOp::create(rewriter, loc, storeFunc,
                        ValueRange{objHPtr, idx, fieldVal});
                }
            }
            emitExtKindWordStoresCall(rewriter, loc, objHPtr, layout::CustomFieldsOffset,
                                      static_cast<uint64_t>(fieldCount), pk.ext, storeI64Func);
            // `eco_alloc_custom` leaves these kinds 0, so there is nothing to set when every one is 0.
            if (mask != 0) {
                auto bitmapVal = LLVM::ConstantOp::create(rewriter,
                    loc, i64Ty, mask);
                LLVM::CallOp::create(rewriter, loc, setUnboxed,
                    ValueRange{objHPtr, bitmapVal});
            }
            rewriter.replaceOp(op, objHPtr);
            return success();
        }

        // -------- Cons -----------------------------------------------------
        if (auto cons = dyn_cast<eco::ConsType>(srcTy)) {
            Type llvmHead = getTypeConverter()->convertType(cons.getHead());
            Type llvmTail = getTypeConverter()->convertType(cons.getTail());
            // Extracted before the allocation, as for a tuple.
            Value head = extractField(rewriter, loc, agg, 0, llvmHead);
            Value tail = extractField(rewriter, loc, agg, 1, llvmTail);

            // The head kind is the op's `head_kind`. When that is 0, which is also its default, the kind comes from
            // the head type.
            uint32_t kind = static_cast<uint32_t>(op.getHeadKind()) & 0x3;
            if (kind == 0 && op.getHeadUnboxed()) {
                Type ht = cons.getHead();
                if (ht.isInteger(64)) kind = 1;
                else if (ht.isF64())  kind = 2;
                else if (eco::isEcoCharType(ht)) kind = 3;
            }
            if (kind == 0 && !isa<eco::ValueType>(cons.getHead())) {
                Type ht = cons.getHead();
                if (ht.isInteger(64)) kind = 1;
                else if (ht.isF64())  kind = 2;
                else if (eco::isEcoCharType(ht)) kind = 3;
            }
            // `emitFreshFieldStore` chooses the word from the head type, not from `kind`. The op's verifier rejects a
            // `head_kind` that names an unboxed kind other than the head type's, but it accepts an `i1` head, for which
            // the two disagree: `kind` is 0 (boxed) and the word stored is a raw 0 or 1.
            if (inlineAllocEnabled()) {
                uint64_t header = value_enc::composeHeader(
                    value_enc::TagCons, kind, layout::ConsSize);
                Value consHPtr = emitInlineAllocWithHeader(
                    rewriter, loc, runtime, layout::ConsSize, header);
                emitFreshFieldStore(rewriter, loc, consHPtr,
                    layout::ConsHeadOffset, head, cons.getHead());
                emitFreshFieldStore(rewriter, loc, consHPtr,
                    layout::ConsTailOffset, tail, cons.getTail());
                rewriter.replaceOp(op, consHPtr);
                return success();
            }

            auto kindVal = LLVM::ConstantOp::create(rewriter, loc, i32Ty,
                static_cast<int32_t>(kind));

            Value consHPtr = emitAllocWithSafepoint(
                op, rewriter, runtime,
                runtime.getOrCreateAllocConsUninit(rewriter),
                ValueRange{kindVal});

            if (kind == 0) {
                LLVM::CallOp::create(rewriter, loc,
                    runtime.getOrCreateStoreConsHead(rewriter),
                    ValueRange{consHPtr, head});
            } else if (kind == 2) {
                LLVM::CallOp::create(rewriter, loc,
                    runtime.getOrCreateStoreConsHeadF64(rewriter),
                    ValueRange{consHPtr, head});
            } else {
                // Int or Char.
                Value widened = widenFieldToI64Local(head, loc, rewriter);
                LLVM::CallOp::create(rewriter, loc,
                    runtime.getOrCreateStoreConsHeadI64(rewriter),
                    ValueRange{consHPtr, widened});
            }
            LLVM::CallOp::create(rewriter, loc,
                runtime.getOrCreateStoreConsTail(rewriter),
                ValueRange{consHPtr, tail});
            rewriter.replaceOp(op, consHPtr);
            return success();
        }

        return rewriter.notifyMatchFailure(op,
            "eco.to_heap: unsupported aggregate kind (closure_env was rejected by verifier; "
            "every other aggregate is handled above)");
    }
};

//===----------------------------------------------------------------------===//
// eco.from_heap
//===----------------------------------------------------------------------===//

/// The lowering of `eco.from_heap`, which reads every field of a heap tuple, record, custom value or cons cell into an
/// LLVM struct.
///
/// The result type alone decides which object is expected and how each slot is read. The generated code does not check
/// that the object has the expected tag or slot kinds, so the operand must be the address of an object of that shape.
/// An embedded constant is not one, and neither is the list node that views a chunk of elements (`ConsChunk`) where a
/// cons cell is expected. For a closure environment the match fails.
struct FromHeapOpLowering : public OpConversionPattern<FromHeapOp> {
    const EcoRuntime &runtime; ///< Must outlive the pattern.

    /// Creates the pattern, which keeps references to `typeConverter` and `runtime`. Both must outlive it.
    FromHeapOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                       const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    /// Emits a load of the slot at `offsetBytes` in the object at `ptr`, and returns it as a value of the LLVM type
    /// `elemTy`.
    ///
    /// `ptr` is a `ptr addrspace(1)` or a pointer in address space 0, and the slot is addressed in the same space. The
    /// slot is loaded as an i64, which is then returned as it is, turned into a boxed value, bitcast to f64 or
    /// truncated to a narrower integer, as `elemTy` requires. For any other `elemTy` a value of that type is loaded
    /// from the slot's address.
    Value loadFieldAt(ConversionPatternRewriter &rewriter, Location loc,
                      Value ptr, int64_t offsetBytes, Type elemTy) const {
        auto *ctx = rewriter.getContext();
        auto i64Ty = IntegerType::get(ctx, 64);
        auto i8Ty = IntegerType::get(ctx, 8);
        auto ptrTy = LLVM::LLVMPointerType::get(ctx);

        auto offset = LLVM::ConstantOp::create(rewriter, loc, i64Ty, offsetBytes);
        Type gepTy = isHPtrLLVMType(ptr.getType())
                         ? static_cast<Type>(getHPtrLLVMType(*ctx))
                         : static_cast<Type>(ptrTy);
        auto fieldPtr = LLVM::GEPOp::create(rewriter, loc, gepTy, i8Ty, ptr,
                                                     ValueRange{offset});
        if (isHPtrLLVMType(elemTy)) {
            Value loaded = LLVM::LoadOp::create(rewriter, loc, i64Ty, fieldPtr);
            return heapLoadI64ToValue(rewriter, loc, loaded);
        }
        Value slot = LLVM::LoadOp::create(rewriter, loc, i64Ty, fieldPtr);
        if (elemTy.isInteger(64)) return slot;
        if (elemTy.isF64())
            return LLVM::BitcastOp::create(rewriter, loc, elemTy, slot);
        if (auto intTy = dyn_cast<IntegerType>(elemTy)) {
            if (intTy.getWidth() < 64)
                return LLVM::TruncOp::create(rewriter, loc, elemTy, slot);
        }
        return LLVM::LoadOp::create(rewriter, loc, elemTy, fieldPtr);
    }

    LogicalResult
    matchAndRewrite(FromHeapOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        Type resTy = op.getResult().getType();
        Type structTy = getTypeConverter()->convertType(resTy);
        if (!structTy) return failure();

        Value ptr;
        if (inlineDerefExtEnabled()) {
            ptr = inlineResolvedBase(rewriter, loc, adaptor.getValue(), runtime);
        } else {
            auto resolveFunc = runtime.getOrCreateResolveHPtr(rewriter);
            auto resolveCall = LLVM::CallOp::create(rewriter,
                loc, resolveFunc, ValueRange{adaptor.getValue()});
            ptr = resolveCall.getResult();
        }

        SmallVector<Value, 8> fields;

        if (auto tup2 = dyn_cast<eco::Tuple2Type>(resTy)) {
            Type a = getTypeConverter()->convertType(tup2.getFirst());
            Type b = getTypeConverter()->convertType(tup2.getSecond());
            fields.push_back(loadFieldAt(rewriter, loc, ptr,
                layout::Tuple2FirstOffset + 0 * layout::PtrSize, a));
            fields.push_back(loadFieldAt(rewriter, loc, ptr,
                layout::Tuple2FirstOffset + 1 * layout::PtrSize, b));
        } else if (auto tup3 = dyn_cast<eco::Tuple3Type>(resTy)) {
            Type a = getTypeConverter()->convertType(tup3.getFirst());
            Type b = getTypeConverter()->convertType(tup3.getSecond());
            Type c = getTypeConverter()->convertType(tup3.getThird());
            fields.push_back(loadFieldAt(rewriter, loc, ptr,
                layout::Tuple3FirstOffset + 0 * layout::PtrSize, a));
            fields.push_back(loadFieldAt(rewriter, loc, ptr,
                layout::Tuple3FirstOffset + 1 * layout::PtrSize, b));
            fields.push_back(loadFieldAt(rewriter, loc, ptr,
                layout::Tuple3FirstOffset + 2 * layout::PtrSize, c));
        } else if (auto rec = dyn_cast<eco::RecordType>(resTy)) {
            ArrayRef<Type> elts = rec.getFields();
            for (int64_t i = 0; i < static_cast<int64_t>(elts.size()); ++i) {
                Type llvmElt = getTypeConverter()->convertType(elts[i]);
                fields.push_back(loadFieldAt(rewriter, loc, ptr,
                    layout::RecordFieldsOffset + i * layout::PtrSize, llvmElt));
            }
        } else if (auto cus = dyn_cast<eco::CustomType>(resTy)) {
            ArrayRef<Type> elts = cus.getFields();
            for (int64_t i = 0; i < static_cast<int64_t>(elts.size()); ++i) {
                Type llvmElt = getTypeConverter()->convertType(elts[i]);
                fields.push_back(loadFieldAt(rewriter, loc, ptr,
                    layout::CustomFieldsOffset + i * layout::PtrSize, llvmElt));
            }
        } else if (auto cons = dyn_cast<eco::ConsType>(resTy)) {
            Type llvmHead = getTypeConverter()->convertType(cons.getHead());
            Type llvmTail = getTypeConverter()->convertType(cons.getTail());
            fields.push_back(loadFieldAt(rewriter, loc, ptr,
                layout::ConsHeadOffset, llvmHead));
            fields.push_back(loadFieldAt(rewriter, loc, ptr,
                layout::ConsTailOffset, llvmTail));
        } else {
            return rewriter.notifyMatchFailure(op,
                "eco.from_heap: unsupported aggregate kind (closure_env "
                "was rejected by verifier)");
        }

        Value result = buildStruct(rewriter, loc, structTy, fields);
        rewriter.replaceOp(op, result);
        return success();
    }
};

//===----------------------------------------------------------------------===//
// eco.make.closure
//===----------------------------------------------------------------------===//

/// The lowering of `eco.make.closure`, which allocates a Closure of the op's arity for the op's function and stores the
/// captures of a closure environment into its first value slots.
///
/// The closure's evaluator is the descriptor of the function itself (see `emitEvalDescAddrForFuncSymbol`). No wrapper
/// is made, so the function must already take its arguments as one array.
///
/// The closure records the kind of each parameter up to the arity: those of the captures come from their types, and the
/// rest are boxed. The first 20 kinds go in the closure's packed word and the others in extension kind words after the
/// value slots. The closure's result kind is the op's `_result_kind` attribute, or boxed if there is none. The runtime
/// takes the result kind from the closure, not from the descriptor, whose own result kind may differ.
///
/// The value slots of the parameters not yet supplied are left unwritten by default, so they may hold anything. The
/// collector looks for references in only as many slots as there are captures.
struct MakeClosureOpLowering : public OpConversionPattern<MakeClosureOp> {
    const EcoRuntime &runtime; ///< Must outlive the pattern.

    /// Creates the pattern, which keeps references to `typeConverter` and `runtime`. Both must outlive it.
    MakeClosureOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                          const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    LogicalResult
    matchAndRewrite(MakeClosureOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto *ctx = rewriter.getContext();
        auto i8Ty = IntegerType::get(ctx, 8);
        auto i32Ty = IntegerType::get(ctx, 32);
        auto i64Ty = IntegerType::get(ctx, 64);
        auto f64Ty = Float64Type::get(ctx);
        auto ptrTy = LLVM::LLVMPointerType::get(ctx);

        auto envTy = cast<eco::ClosureEnvType>(op.getEnv().getType());
        ArrayRef<Type> captures = envTy.getCaptures();
        int64_t numCaptured = static_cast<int64_t>(captures.size());
        int64_t arity = op.getArity();

        Value envAgg = adaptor.getEnv();

        Value funcPtr = eco::detail::emitEvalDescAddrForFuncSymbol(
            rewriter, loc, runtime, op.getFunction());

        SmallVector<uint8_t> capKinds;
        for (Type t : captures)
            capKinds.push_back(slotKindOf(t));
        capKinds.resize(static_cast<size_t>(arity), 0);
        PackedKinds pk = packKinds(capKinds, layout::ClosureHdrSlots);
        const int64_t numExt = static_cast<int64_t>(pk.ext.size());

        Value closureHPtr;
        uint64_t cloByteSize = layout::ClosureBaseSize +
            static_cast<uint64_t>(arity + numExt) * layout::PtrSize;
        if (inlineAllocEnabled() && cloByteSize <= 4096) {
            // The packed word, at offset 8, is stored below for both paths.
            uint64_t header = value_enc::composeHeader(
                value_enc::TagClosure, 0, static_cast<uint64_t>(arity + numExt));
            closureHPtr = emitInlineAllocWithHeader(
                rewriter, loc, runtime, cloByteSize, header);
            auto evOff = LLVM::ConstantOp::create(rewriter, loc, i64Ty,
                static_cast<int64_t>(layout::ClosureEvaluatorOffset));
            auto evSlot = LLVM::GEPOp::create(rewriter,
                loc, getHPtrLLVMType(*ctx), i8Ty, closureHPtr,
                ValueRange{evOff});
            LLVM::StoreOp::create(rewriter, loc, funcPtr, evSlot,
                                           /*alignment=*/8);
        } else {
            auto arityConst = LLVM::ConstantOp::create(rewriter,
                loc, i32Ty, static_cast<int32_t>(arity));
            closureHPtr = emitAllocWithSafepoint(
                op, rewriter, runtime,
                runtime.getOrCreateAllocClosure(rewriter),
                ValueRange{funcPtr, arityConst});
        }

        // Nothing between the allocation and the last store below can collect, so the closure is written directly.
        Value closurePtr;
        Type storeGepTy;
        if (inlineDerefExtEnabled()) {
            closurePtr = closureHPtr;
            storeGepTy = getHPtrLLVMType(*ctx);
        } else {
            auto resolveFunc = runtime.getOrCreateResolveHPtr(rewriter);
            auto resolveCall = LLVM::CallOp::create(rewriter,
                loc, resolveFunc, ValueRange{closureHPtr});
            closurePtr = resolveCall.getResult();
            storeGepTy = ptrTy;
        }

        // After `eco_alloc_closure` this replaces the packed word it wrote, which has no captures and only boxed kinds.
        // After an inline allocation it is the first.
        uint8_t resultKind = 0;
        if (auto a = op->getAttrOfType<IntegerAttr>("_result_kind"))
            resultKind = static_cast<uint8_t>(a.getInt() & 3);
        uint64_t packed = packClosureWord(
            static_cast<uint32_t>(numCaptured), static_cast<uint32_t>(arity),
            resultKind, pk.hdrBits);
        auto packedConst = LLVM::ConstantOp::create(rewriter,
            loc, i64Ty, rewriter.getI64IntegerAttr(static_cast<int64_t>(packed)));
        auto offset8 = LLVM::ConstantOp::create(rewriter,
            loc, i64Ty, rewriter.getI64IntegerAttr(layout::ClosurePackedOffset));
        auto packedPtr = LLVM::GEPOp::create(rewriter,
            loc, storeGepTy, i8Ty, closurePtr, ValueRange{offset8});
        LLVM::StoreOp::create(rewriter, loc, packedConst, packedPtr);

        for (int64_t i = 0; i < numCaptured; ++i) {
            Type llvmElt = getTypeConverter()->convertType(captures[i]);
            // Extracted after the allocation, unlike the fields in `eco.to_heap`; see the file comment.
            Value cap = extractField(rewriter, loc, envAgg, i, llvmElt);

            if (auto intTy = dyn_cast<IntegerType>(cap.getType());
                intTy && intTy.getWidth() < 64) {
                cap = LLVM::ZExtOp::create(rewriter, loc, i64Ty, cap);
            } else if (cap.getType() == f64Ty) {
                cap = LLVM::BitcastOp::create(rewriter, loc, i64Ty, cap);
            } else if (isa<LLVM::LLVMPointerType>(cap.getType())) {
                cap = closureStoreValueToI64(rewriter, loc, cap);
            }

            int64_t off = layout::ClosureValuesOffset + i * layout::PtrSize;
            auto offConst = LLVM::ConstantOp::create(rewriter,
                loc, i64Ty, rewriter.getI64IntegerAttr(off));
            auto slotPtr = LLVM::GEPOp::create(rewriter,
                loc, storeGepTy, i8Ty, closurePtr, ValueRange{offConst});
            LLVM::StoreOp::create(rewriter, loc, cap, slotPtr);
        }

        // Zero words are stored too, because by default an inline allocation does not zero its payload.
        for (int64_t j = 0; j < numExt; ++j) {
            int64_t off = layout::ClosureValuesOffset + (arity + j) * layout::PtrSize;
            auto offConst = LLVM::ConstantOp::create(rewriter,
                loc, i64Ty, rewriter.getI64IntegerAttr(off));
            auto slotPtr = LLVM::GEPOp::create(rewriter,
                loc, storeGepTy, i8Ty, closurePtr, ValueRange{offConst});
            auto w = LLVM::ConstantOp::create(rewriter,
                loc, i64Ty, rewriter.getI64IntegerAttr(static_cast<int64_t>(pk.ext[j])));
            LLVM::StoreOp::create(rewriter, loc, w, slotPtr);
        }

        rewriter.replaceOp(op, closureHPtr);
        return success();
    }
};

//===----------------------------------------------------------------------===//
// eco.project.closure on a closure environment
//===----------------------------------------------------------------------===//

/// The lowering of `eco.project.closure` on a closure environment, to an `extractvalue`.
///
/// The match fails for an operand that did not convert to a struct, which leaves a heap closure to the lowering in
/// EcoToLLVMClosures.cpp. This pattern has benefit 2, so it is tried before that one.
struct ProjectClosureFromEnvLowering
    : public OpConversionPattern<ProjectClosureOp> {

    /// Creates the pattern, which keeps a reference to `typeConverter`. The converter must outlive it.
    ProjectClosureFromEnvLowering(EcoTypeConverter &typeConverter,
                                  MLIRContext *ctx)
        : OpConversionPattern<ProjectClosureOp>(typeConverter, ctx,
                                                /*benefit=*/2) {}

    LogicalResult
    matchAndRewrite(ProjectClosureOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        Value env = adaptor.getClosure();
        if (!isa<LLVM::LLVMStructType>(env.getType()))
            return failure();

        // The op's verifier checks that the index is in range and that the result has the capture's type.
        Type resultLLVMTy = getTypeConverter()->convertType(op.getResult().getType());
        if (!resultLLVMTy)
            return failure();
        Value result = LLVM::ExtractValueOp::create(rewriter,
            op.getLoc(), resultLLVMTy, env,
            ArrayRef<int64_t>{static_cast<int64_t>(op.getIndex())});
        rewriter.replaceOp(op, result);
        return success();
    }
};

} // namespace

//===----------------------------------------------------------------------===//
// Pattern Population
//===----------------------------------------------------------------------===//

void eco::detail::populateEcoValueAggPatterns(
    EcoTypeConverter &typeConverter,
    RewritePatternSet &patterns,
    const EcoRuntime &runtime) {

    auto *ctx = patterns.getContext();
    patterns.add<Tuple2MakeOpLowering>(typeConverter, ctx);
    patterns.add<Tuple3MakeOpLowering>(typeConverter, ctx);
    patterns.add<RecordMakeOpLowering>(typeConverter, ctx);
    patterns.add<CustomMakeOpLowering>(typeConverter, ctx, runtime);
    patterns.add<ConsMakeOpLowering>(typeConverter, ctx);
    patterns.add<ClosureEnvMakeOpLowering>(typeConverter, ctx);
    patterns.add<ToHeapOpLowering>(typeConverter, ctx, runtime);
    patterns.add<FromHeapOpLowering>(typeConverter, ctx, runtime);
    patterns.add<MakeClosureOpLowering>(typeConverter, ctx, runtime);
    patterns.add<ProjectClosureFromEnvLowering>(typeConverter, ctx);
}
