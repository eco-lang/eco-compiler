//===- EcoToLLVMRuntime.cpp - Runtime declarations and type converter -----===//
//
// This file defines what EcoToLLVMInternal.h only declares of `EcoTypeConverter`
// and `EcoRuntime`, and three of its free functions. The contracts are on the
// declarations in that header.
//
// Most of the file is the `getOrCreateX` members. Each writes out by hand what
// generated code assumes of one function: its symbol, its LLVM signature and
// whether it is marked gc-leaf. The functions of the runtime and the kernels are
// C++ that this file does not include, so neither the C++ compiler nor the linker
// reports a signature or a gc-leaf mark that does not fit the function.
//
// A wrong gc-leaf mark is the dangerous mistake. LLVM's statepoint rewriting
// (RS4GC) does not update live heap pointers across a call to a gc-leaf function,
// so if that function collects, the caller goes on with stale addresses. The mark
// is the only attribute given here; `attachGcLeafPassthrough` says why some
// others would be unsafe.
//
// The markers declared here, whose names begin with `__eco_`, have no function
// behind them. The comment in each member, or above a group of them, names the
// code that replaces the calls. That code finds a marker by its symbol, so the
// two spellings must stay equal. Only the slot-cast barriers take theirs from
// shared constants. Their calls are also the only ones that are replaced after
// RS4GC. The others are replaced before it, so each is marked gc-leaf even where
// the code that replaces it can collect.
//
//===----------------------------------------------------------------------===//

#include "EcoToLLVMInternal.h"
#include "../dialect/EcoDialect.h"
#include "llvm/Support/xxhash.h"

#include <cstdio>

using namespace mlir;
using namespace eco::detail;

//===----------------------------------------------------------------------===//
// EcoTypeConverter Implementation
//===----------------------------------------------------------------------===//

// Returns the options `EcoTypeConverter` passes to MLIR's converter: the defaults
// for `ctx`, with the bare-pointer calling convention on.
static LowerToLLVMOptions ecoLLVMOptions(MLIRContext *ctx) {
    LowerToLLVMOptions opts(ctx);
    // The convention is about memref arguments, and this lowering has none, so it
    // changes nothing in the output. It is set because MLIR's func-to-LLVM patterns
    // then need no symbol lookup of the callee for each call.
    opts.useBarePtrCallConv = true;
    return opts;
}

EcoTypeConverter::EcoTypeConverter(MLIRContext *ctx)
    : LLVMTypeConverter(ctx, ecoLLVMOptions(ctx)) {
    addConversion([ctx](eco::ValueType type) {
        return LLVM::LLVMPointerType::get(ctx, /*addressSpace=*/1);
    });

    // Appends the converted `elements` to `out`. Returns false, with `out` partly
    // filled, if one of them does not convert.
    auto convertElements = [this](ArrayRef<Type> elements,
                                  SmallVectorImpl<Type> &out) -> bool {
        out.reserve(elements.size());
        for (Type t : elements) {
            Type converted = convertType(t);
            if (!converted) return false;
            out.push_back(converted);
        }
        return true;
    };

    addConversion([ctx, convertElements](eco::Tuple2Type type) -> Type {
        SmallVector<Type, 2> body;
        Type elts[2] = { type.getFirst(), type.getSecond() };
        if (!convertElements(elts, body)) return Type();
        return LLVM::LLVMStructType::getLiteral(ctx, body);
    });
    addConversion([ctx, convertElements](eco::Tuple3Type type) -> Type {
        SmallVector<Type, 3> body;
        Type elts[3] = { type.getFirst(), type.getSecond(), type.getThird() };
        if (!convertElements(elts, body)) return Type();
        return LLVM::LLVMStructType::getLiteral(ctx, body);
    });
    addConversion([ctx, convertElements](eco::RecordType type) -> Type {
        SmallVector<Type, 8> body;
        if (!convertElements(type.getFields(), body)) return Type();
        return LLVM::LLVMStructType::getLiteral(ctx, body);
    });
    addConversion([ctx, convertElements](eco::CustomType type) -> Type {
        SmallVector<Type, 8> body;
        if (!convertElements(type.getFields(), body)) return Type();
        return LLVM::LLVMStructType::getLiteral(ctx, body);
    });
    addConversion([ctx, convertElements](eco::ConsType type) -> Type {
        SmallVector<Type, 2> body;
        Type elts[2] = { type.getHead(), type.getTail() };
        if (!convertElements(elts, body)) return Type();
        return LLVM::LLVMStructType::getLiteral(ctx, body);
    });
    addConversion([ctx, convertElements](eco::ClosureEnvType type) -> Type {
        SmallVector<Type, 8> body;
        if (!convertElements(type.getCaptures(), body)) return Type();
        return LLVM::LLVMStructType::getLiteral(ctx, body);
    });

    // A cursor can be carried by an `scf.while`. SpanToLLVM lowers the span ops but
    // leaves the types of such a loop, so the SCF type conversion needs this entry.
    // It must give the same types as `SpanTypeConverter` in SpanToLLVM.cpp. An array
    // or chunk cursor is two integers, not pointers, so a collection does not
    // invalidate it.
    addConversion([ctx](eco::SpanCursorType type) -> Type {
        if (type.getFamily() == eco::SpanFamily::Array || type.getFamily() == eco::SpanFamily::Chunk) {
            auto i64 = IntegerType::get(ctx, 64);
            return LLVM::LLVMStructType::getLiteral(ctx, { i64, i64 });
        }
        auto ptrType = LLVM::LLVMPointerType::get(ctx);
        return LLVM::LLVMStructType::getLiteral(ctx, { ptrType, ptrType });
    });

    // Both materializations cast exactly one value; any other count fails.
    addSourceMaterialization([](OpBuilder &builder, Type resultType,
                                ValueRange inputs, Location loc) -> Value {
        if (inputs.size() != 1)
            return nullptr;
        return UnrealizedConversionCastOp::create(builder, loc, resultType, inputs).getResult(0);
    });

    addTargetMaterialization([](OpBuilder &builder, Type resultType,
                                ValueRange inputs, Location loc) -> Value {
        if (inputs.size() != 1)
            return nullptr;
        return UnrealizedConversionCastOp::create(builder, loc, resultType, inputs).getResult(0);
    });
}

//===----------------------------------------------------------------------===//
// EcoRuntime Implementation
//===----------------------------------------------------------------------===//

LLVM::LLVMFuncOp EcoRuntime::getOrCreateFunc(
    OpBuilder &builder,
    StringRef name,
    LLVM::LLVMFunctionType funcType,
    bool gcLeaf) const {

    if (auto func = lookupSymbol<LLVM::LLVMFuncOp>(name))
        return func;
    assert(!frozen &&
           "getOrCreateFunc miss after freeze(): a runtime decl was not "
           "pre-declared by materializeAllRuntimeDecls (parallel UB)");

    OpBuilder::InsertionGuard guard(builder);
    builder.setInsertionPointToStart(module.getBody());
    auto newFunc = LLVM::LLVMFuncOp::create(builder, module.getLoc(), name, funcType);

    if (gcLeaf)
        attachGcLeafPassthrough(builder, newFunc);
    if (auto nameAttr = newFunc->getAttrOfType<mlir::StringAttr>(
            mlir::SymbolTable::getSymbolAttrName()))
        symCache[nameAttr] = newFunc;
    return newFunc;
}

// Shorthands for the LLVM types in runtime signatures. They are macros because each
// reads whatever `ctx` is in scope where it is expanded, usually `EcoRuntime::ctx`.
//
// A heap word may be an embedded constant. A result of type `HPTR_TY` is not always a
// heap word: a fast allocator returns null when it fails, and see
// `getOrCreateListHeadHybrid`.
#define I64_TY IntegerType::get(ctx, 64)              // An Int, a size or a slot's raw word, among others.
#define I32_TY IntegerType::get(ctx, 32)              // Any i32 but a Char, such as a count, an index or a tag.
#define CHAR_TY IntegerType::get(ctx, eco::kEcoCharBits)  // A Char: an i32 code point.
#define I8_TY IntegerType::get(ctx, 8)                // A byte. Unused: the members that need an i8 make their own.
#define I1_TY IntegerType::get(ctx, 1)                // An SSA Bool.
#define F64_TY Float64Type::get(ctx)                  // A Float.
#define PTR_TY LLVM::LLVMPointerType::get(ctx)        // A plain pointer, which RS4GC does not track.
#define HPTR_TY LLVM::LLVMPointerType::get(ctx, /*addressSpace=*/1)  // A heap word, which RS4GC tracks.
#define VOID_TY LLVM::LLVMVoidType::get(ctx)          // No result.

//===----------------------------------------------------------------------===//
// Allocation Functions
//
// In the signatures below `hptr` is `HPTR_TY` and `ptr` is `PTR_TY`. An argument
// whose name contains `unboxed`, and the `bitmap` of `eco_set_unboxed`, holds
// 2-bit slot kinds, not one bit per field; `head_unboxed` is the kind of a list
// cell's head.
//===----------------------------------------------------------------------===//

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAllocInt(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {I64_TY});
    return getOrCreateFunc(builder, "eco_alloc_int", funcTy);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAllocFloat(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {F64_TY});
    return getOrCreateFunc(builder, "eco_alloc_float", funcTy);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAllocChar(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {CHAR_TY});
    return getOrCreateFunc(builder, "eco_alloc_char", funcTy);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAllocCons(OpBuilder &builder) const {
    // eco_alloc_cons(head: i64, tail: hptr, head_unboxed: i32) -> hptr
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {I64_TY, HPTR_TY, I32_TY});
    return getOrCreateFunc(builder, "eco_alloc_cons", funcTy);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAllocTuple2(OpBuilder &builder) const {
    // eco_alloc_tuple2(a: i64, b: i64, unboxed_mask: i32) -> hptr
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {I64_TY, I64_TY, I32_TY});
    return getOrCreateFunc(builder, "eco_alloc_tuple2", funcTy);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAllocTuple3(OpBuilder &builder) const {
    // eco_alloc_tuple3(a: i64, b: i64, c: i64, unboxed_mask: i32) -> hptr
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {I64_TY, I64_TY, I64_TY, I32_TY});
    return getOrCreateFunc(builder, "eco_alloc_tuple3", funcTy);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAllocRecord(OpBuilder &builder) const {
    // eco_alloc_record(field_count: i32, unboxed_bitmap: i64) -> hptr
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {I32_TY, I64_TY});
    return getOrCreateFunc(builder, "eco_alloc_record", funcTy);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAllocCustom(OpBuilder &builder) const {
    // eco_alloc_custom(ctor_id: i32, field_count: i32) -> hptr
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {I32_TY, I32_TY});
    return getOrCreateFunc(builder, "eco_alloc_custom", funcTy);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAllocCustomHashSlot(OpBuilder &builder) const {
    // eco_alloc_custom_hash_slot(ctor_id: i32, field_count: i32) -> hptr
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {I32_TY, I32_TY});
    return getOrCreateFunc(builder, "eco_alloc_custom_hash_slot", funcTy);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAllocString(OpBuilder &builder) const {
    // eco_alloc_string(length: i32) -> hptr
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {I32_TY});
    return getOrCreateFunc(builder, "eco_alloc_string", funcTy);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAllocStringLiteral(OpBuilder &builder) const {
    // eco_alloc_string_literal(chars: ptr, length: i32) -> hptr
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {PTR_TY, I32_TY});
    return getOrCreateFunc(builder, "eco_alloc_string_literal", funcTy);
}

LLVM::LLVMFuncOp
EcoRuntime::getOrCreateAllocStringLiteralUtf8(OpBuilder &builder) const {
    // eco_alloc_string_literal_utf8(bytes: ptr, byteLen: i32) -> hptr
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {PTR_TY, I32_TY});
    return getOrCreateFunc(builder, "eco_alloc_string_literal_utf8", funcTy);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAllocClosure(OpBuilder &builder) const {
    // eco_alloc_closure(func_ptr: ptr, num_captures: i32) -> hptr
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {PTR_TY, I32_TY});
    return getOrCreateFunc(builder, "eco_alloc_closure", funcTy);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAllocClosureK(OpBuilder &builder) const {
    // eco_alloc_closure_k(func_ptr: ptr, num_captures: i32, result_kind: i8) -> hptr
    auto i8Ty = IntegerType::get(builder.getContext(), 8);
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {PTR_TY, I32_TY, i8Ty});
    return getOrCreateFunc(builder, "eco_alloc_closure_k", funcTy);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateInternClosure0(OpBuilder &builder) const {
    // eco_intern_closure0(func_ptr: ptr, arity: i32, packed: i64) -> hptr
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {PTR_TY, I32_TY, I64_TY});
    return getOrCreateFunc(builder, "eco_intern_closure0", funcTy);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAllocate(OpBuilder &builder) const {
    // eco_allocate(size: i64, tag: i32) -> hptr
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {I64_TY, I32_TY});
    return getOrCreateFunc(builder, "eco_allocate", funcTy);
}

//===----------------------------------------------------------------------===//
// Fast Allocation Functions (gc-leaf)
//===----------------------------------------------------------------------===//

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAllocIntFast(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {I64_TY});
    return getOrCreateFunc(builder, "eco_alloc_int_fast", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAllocFloatFast(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {F64_TY});
    return getOrCreateFunc(builder, "eco_alloc_float_fast", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAllocCharFast(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {CHAR_TY});
    return getOrCreateFunc(builder, "eco_alloc_char_fast", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAllocConsFast(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {I64_TY, HPTR_TY, I32_TY});
    return getOrCreateFunc(builder, "eco_alloc_cons_fast", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAllocTuple2Fast(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {I64_TY, I64_TY, I32_TY});
    return getOrCreateFunc(builder, "eco_alloc_tuple2_fast", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAllocTuple3Fast(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {I64_TY, I64_TY, I64_TY, I32_TY});
    return getOrCreateFunc(builder, "eco_alloc_tuple3_fast", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAllocRecordFast(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {I32_TY, I64_TY});
    return getOrCreateFunc(builder, "eco_alloc_record_fast", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAllocCustomFast(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {I32_TY, I32_TY});
    return getOrCreateFunc(builder, "eco_alloc_custom_fast", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAllocStringFast(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {I32_TY});
    return getOrCreateFunc(builder, "eco_alloc_string_fast", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAllocClosureFast(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {PTR_TY, I32_TY});
    return getOrCreateFunc(builder, "eco_alloc_closure_fast", funcTy, /*gcLeaf=*/true);
}

//===----------------------------------------------------------------------===//
// Slow Allocation Functions (not gc-leaf: they may collect)
//===----------------------------------------------------------------------===//

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAllocIntSlow(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {I64_TY});
    return getOrCreateFunc(builder, "eco_alloc_int_slow", funcTy);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAllocFloatSlow(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {F64_TY});
    return getOrCreateFunc(builder, "eco_alloc_float_slow", funcTy);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAllocCharSlow(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {CHAR_TY});
    return getOrCreateFunc(builder, "eco_alloc_char_slow", funcTy);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAllocConsSlow(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {I64_TY, HPTR_TY, I32_TY});
    return getOrCreateFunc(builder, "eco_alloc_cons_slow", funcTy);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAllocTuple2Slow(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {I64_TY, I64_TY, I32_TY});
    return getOrCreateFunc(builder, "eco_alloc_tuple2_slow", funcTy);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAllocTuple3Slow(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {I64_TY, I64_TY, I64_TY, I32_TY});
    return getOrCreateFunc(builder, "eco_alloc_tuple3_slow", funcTy);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAllocRecordSlow(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {I32_TY, I64_TY});
    return getOrCreateFunc(builder, "eco_alloc_record_slow", funcTy);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAllocCustomSlow(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {I32_TY, I32_TY});
    return getOrCreateFunc(builder, "eco_alloc_custom_slow", funcTy);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAllocStringSlow(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {I32_TY});
    return getOrCreateFunc(builder, "eco_alloc_string_slow", funcTy);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAllocClosureSlow(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {PTR_TY, I32_TY});
    return getOrCreateFunc(builder, "eco_alloc_closure_slow", funcTy);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAllocClosureGroupL(OpBuilder &builder) const {
    // eco_alloc_closure_group_l(
    //   numSiblings: i64,
    //   evaluators: ptr, arities: ptr, numCaptured: ptr,
    //   hdrKinds: ptr, extKinds: ptr, extOffsets: ptr, resultKinds: ptr,
    //   captureOffsets: ptr, captures: ptr, crossEdges: ptr,
    //   numCrossEdges: i64, outClosures: ptr
    // ) -> void
    auto funcTy = LLVM::LLVMFunctionType::get(
        LLVM::LLVMVoidType::get(builder.getContext()),
        {I64_TY, PTR_TY, PTR_TY, PTR_TY, PTR_TY, PTR_TY, PTR_TY, PTR_TY,
         PTR_TY, PTR_TY, PTR_TY, I64_TY, PTR_TY});
    return getOrCreateFunc(builder, "eco_alloc_closure_group_l", funcTy);
}

//===----------------------------------------------------------------------===//
// Region Allocation Functions
//===----------------------------------------------------------------------===//

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAllocRegionFast(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(PTR_TY, {I64_TY});
    return getOrCreateFunc(builder, "eco_gc_alloc_region_fast", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAllocRegionSlow(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(PTR_TY, {I64_TY});
    return getOrCreateFunc(builder, "eco_gc_alloc_region_slow", funcTy);
}

//===----------------------------------------------------------------------===//
// Init-at-pointer Functions (for group allocation)
//===----------------------------------------------------------------------===//

LLVM::LLVMFuncOp EcoRuntime::getOrCreateInitConsAt(OpBuilder &builder) const {
    // eco_init_cons_at(ptr: ptr, head: i64, tail: hptr, head_unboxed: i32) -> hptr
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {PTR_TY, I64_TY, HPTR_TY, I32_TY});
    return getOrCreateFunc(builder, "eco_init_cons_at", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateInitTuple2At(OpBuilder &builder) const {
    // eco_init_tuple2_at(ptr: ptr, a: i64, b: i64, unboxed_mask: i32) -> hptr
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {PTR_TY, I64_TY, I64_TY, I32_TY});
    return getOrCreateFunc(builder, "eco_init_tuple2_at", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateInitTuple3At(OpBuilder &builder) const {
    // eco_init_tuple3_at(ptr: ptr, a: i64, b: i64, c: i64, unboxed_mask: i32) -> hptr
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {PTR_TY, I64_TY, I64_TY, I64_TY, I32_TY});
    return getOrCreateFunc(builder, "eco_init_tuple3_at", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateInitRecordAt(OpBuilder &builder) const {
    // eco_init_record_at(ptr: ptr, field_count: i32, unboxed_bitmap: i64) -> hptr
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {PTR_TY, I32_TY, I64_TY});
    return getOrCreateFunc(builder, "eco_init_record_at", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateInitCustomAt(OpBuilder &builder) const {
    // eco_init_custom_at(ptr: ptr, ctor_id: i32, field_count: i32) -> hptr
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {PTR_TY, I32_TY, I32_TY});
    return getOrCreateFunc(builder, "eco_init_custom_at", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateInitStringAt(OpBuilder &builder) const {
    // eco_init_string_at(ptr: ptr, length: i32) -> hptr
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {PTR_TY, I32_TY});
    return getOrCreateFunc(builder, "eco_init_string_at", funcTy, /*gcLeaf=*/true);
}

//===----------------------------------------------------------------------===//
// Field Storage Functions
//===----------------------------------------------------------------------===//

LLVM::LLVMFuncOp EcoRuntime::getOrCreateStoreField(OpBuilder &builder) const {
    // eco_store_field(obj: hptr, index: i32, value: hptr) -> void
    auto funcTy = LLVM::LLVMFunctionType::get(VOID_TY, {HPTR_TY, I32_TY, HPTR_TY});
    return getOrCreateFunc(builder, "eco_store_field", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateStoreFieldI64(OpBuilder &builder) const {
    // eco_store_field_i64(obj: hptr, index: i32, value: i64) -> void
    auto funcTy = LLVM::LLVMFunctionType::get(VOID_TY, {HPTR_TY, I32_TY, I64_TY});
    return getOrCreateFunc(builder, "eco_store_field_i64", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateStoreFieldF64(OpBuilder &builder) const {
    // eco_store_field_f64(obj: hptr, index: i32, value: f64) -> void
    auto funcTy = LLVM::LLVMFunctionType::get(VOID_TY, {HPTR_TY, I32_TY, F64_TY});
    return getOrCreateFunc(builder, "eco_store_field_f64", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateStoreRecordField(OpBuilder &builder) const {
    // eco_store_record_field(record: hptr, index: i32, value: hptr) -> void
    auto funcTy = LLVM::LLVMFunctionType::get(VOID_TY, {HPTR_TY, I32_TY, HPTR_TY});
    return getOrCreateFunc(builder, "eco_store_record_field", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateStoreRecordFieldI64(OpBuilder &builder) const {
    // eco_store_record_field_i64(record: hptr, index: i32, value: i64) -> void
    auto funcTy = LLVM::LLVMFunctionType::get(VOID_TY, {HPTR_TY, I32_TY, I64_TY});
    return getOrCreateFunc(builder, "eco_store_record_field_i64", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateStoreRecordFieldF64(OpBuilder &builder) const {
    // eco_store_record_field_f64(record: hptr, index: i32, value: f64) -> void
    auto funcTy = LLVM::LLVMFunctionType::get(VOID_TY, {HPTR_TY, I32_TY, F64_TY});
    return getOrCreateFunc(builder, "eco_store_record_field_f64", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateSetUnboxed(OpBuilder &builder) const {
    // eco_set_unboxed(obj: hptr, bitmap: i64) -> void
    auto funcTy = LLVM::LLVMFunctionType::get(VOID_TY, {HPTR_TY, I64_TY});
    return getOrCreateFunc(builder, "eco_set_unboxed", funcTy, /*gcLeaf=*/true);
}

//===----------------------------------------------------------------------===//
// Uninitialised Allocators and Field Stores
//===----------------------------------------------------------------------===//

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAllocTuple2Uninit(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {I32_TY});
    return getOrCreateFunc(builder, "eco_alloc_tuple2_uninit", funcTy);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAllocTuple3Uninit(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {I32_TY});
    return getOrCreateFunc(builder, "eco_alloc_tuple3_uninit", funcTy);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAllocConsUninit(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {I32_TY});
    return getOrCreateFunc(builder, "eco_alloc_cons_uninit", funcTy);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateStoreTupleField(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(VOID_TY, {HPTR_TY, I32_TY, HPTR_TY});
    return getOrCreateFunc(builder, "eco_store_tuple_field", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateStoreTupleFieldI64(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(VOID_TY, {HPTR_TY, I32_TY, I64_TY});
    return getOrCreateFunc(builder, "eco_store_tuple_field_i64", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateStoreTupleFieldF64(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(VOID_TY, {HPTR_TY, I32_TY, F64_TY});
    return getOrCreateFunc(builder, "eco_store_tuple_field_f64", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateStoreConsHead(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(VOID_TY, {HPTR_TY, HPTR_TY});
    return getOrCreateFunc(builder, "eco_store_cons_head", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateStoreConsHeadI64(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(VOID_TY, {HPTR_TY, I64_TY});
    return getOrCreateFunc(builder, "eco_store_cons_head_i64", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateStoreConsHeadF64(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(VOID_TY, {HPTR_TY, F64_TY});
    return getOrCreateFunc(builder, "eco_store_cons_head_f64", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateStoreConsTail(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(VOID_TY, {HPTR_TY, HPTR_TY});
    return getOrCreateFunc(builder, "eco_store_cons_tail", funcTy, /*gcLeaf=*/true);
}

//===----------------------------------------------------------------------===//
// Closure Functions
//===----------------------------------------------------------------------===//

LLVM::LLVMFuncOp EcoRuntime::getOrCreatePapExtendL(OpBuilder &builder) const {
    // eco_pap_extend_l(closure: hptr, args: ptr, num_newargs: i32, layout: ptr) -> hptr
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {HPTR_TY, PTR_TY, I32_TY, PTR_TY});
    return getOrCreateFunc(builder, "eco_pap_extend_l", funcTy);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateClosureCallSaturated(OpBuilder &builder) const {
    // eco_closure_call_saturated(closure: hptr, new_args: ptr, num_newargs: i32, layout: ptr) -> hptr
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {HPTR_TY, PTR_TY, I32_TY, PTR_TY});
    return getOrCreateFunc(builder, "eco_closure_call_saturated", funcTy);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateClosureCallSaturatedEval(OpBuilder &builder) const {
    // eco_closure_call_saturated_eval(closure: hptr, new_args: ptr, num_newargs: i32,
    //                                  layout: ptr, result_slot: ptr, desired_kind: i8) -> void
    auto *ctx = builder.getContext();
    auto i8Ty = IntegerType::get(ctx, 8);
    auto voidTy = LLVM::LLVMVoidType::get(ctx);
    auto funcTy = LLVM::LLVMFunctionType::get(voidTy,
        {HPTR_TY, PTR_TY, I32_TY, PTR_TY, PTR_TY, i8Ty});
    return getOrCreateFunc(builder, "eco_closure_call_saturated_eval", funcTy);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateApplyClosure(OpBuilder &builder) const {
    // eco_apply_closure(closure: hptr, args: ptr, num_args: i32) -> hptr
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {HPTR_TY, PTR_TY, I32_TY});
    return getOrCreateFunc(builder, "eco_apply_closure", funcTy);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateApplyClosureTyped(OpBuilder &builder) const {
    // eco_apply_closure_typed(closure: hptr, typed_args: ptr, num_args: i32, args_layout: ptr) -> hptr
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {HPTR_TY, PTR_TY, I32_TY, PTR_TY});
    return getOrCreateFunc(builder, "eco_apply_closure_typed", funcTy);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateApplyClosureEval(OpBuilder &builder) const {
    // eco_apply_closure_eval(closure: hptr, typed_args: ptr, num_args: i32,
    //                        args_layout: ptr, result_slot: ptr, desired_kind: i8) -> void
    auto *ctx = builder.getContext();
    auto i8Ty = IntegerType::get(ctx, 8);
    auto voidTy = LLVM::LLVMVoidType::get(ctx);
    auto funcTy = LLVM::LLVMFunctionType::get(voidTy,
        {HPTR_TY, PTR_TY, I32_TY, PTR_TY, PTR_TY, i8Ty});
    return getOrCreateFunc(builder, "eco_apply_closure_eval", funcTy);
}


//===----------------------------------------------------------------------===//
// Utility Functions
//===----------------------------------------------------------------------===//

LLVM::LLVMFuncOp EcoRuntime::getOrCreateResolveHPtr(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(PTR_TY, {HPTR_TY});
    return getOrCreateFunc(builder, "eco_resolve_hptr", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateResolveFwdMarker(OpBuilder &builder) const {
    auto *ctx = builder.getContext();
    // Replaced by `expandInlineDerefs` in EcoBackend.cpp.
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {HPTR_TY});
    return getOrCreateFunc(builder, "__eco_resolve_fwd", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateFollowForward(OpBuilder &builder) const {
    auto *ctx = builder.getContext();
    // The C++ function returns `void *`. The result is declared `hptr` so that RS4GC
    // tracks it.
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {HPTR_TY});
    return getOrCreateFunc(builder, "eco_follow_forward", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateGetTag(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(I32_TY, {HPTR_TY});
    return getOrCreateFunc(builder, "eco_get_tag", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAllocInlineMarker(OpBuilder &builder) const {
    // Replaced by `expandInlineAllocs` in EcoBackend.cpp, which stops the process
    // unless the size is a constant multiple of 8 from 8 to 4096.
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {I64_TY});
    return getOrCreateFunc(builder, "__eco_alloc_inline", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateObjectStackAlloc(OpBuilder &builder) const {
    return getOrCreateFunc(builder, "__eco_object_stack_alloc", LLVM::LLVMFunctionType::get(HPTR_TY, {I64_TY}), /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateGetTagInlineMarker(OpBuilder &builder) const {
    // Replaced by `expandGetTagMarkers` in EcoBackend.cpp.
    auto funcTy = LLVM::LLVMFunctionType::get(I32_TY, {HPTR_TY});
    return getOrCreateFunc(builder, "__eco_get_tag_inline", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateConsHeadI64(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(I64_TY, {HPTR_TY});
    return getOrCreateFunc(builder, "eco_cons_head_i64", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateConsHeadF64(OpBuilder &builder) const {
    auto f64Ty = Float64Type::get(ctx);
    auto funcTy = LLVM::LLVMFunctionType::get(f64Ty, {HPTR_TY});
    return getOrCreateFunc(builder, "eco_cons_head_f64", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateConsHeadChar(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(CHAR_TY, {HPTR_TY});
    return getOrCreateFunc(builder, "eco_cons_head_char", funcTy, /*gcLeaf=*/true);
}

// The two chunked-list projection markers are replaced by `expandListProjMarkers`
// in EcoBackend.cpp.
LLVM::LLVMFuncOp EcoRuntime::getOrCreateListHeadInlineMarker(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {HPTR_TY});
    return getOrCreateFunc(builder, "__eco_list_head_inline", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateListTailInlineMarker(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {HPTR_TY});
    return getOrCreateFunc(builder, "__eco_list_tail_inline", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateListHeadHybrid(OpBuilder &builder) const {
    // The result is the head's slot word as it is, so for a list of Ints, Floats or
    // Chars the `hptr` holds a raw primitive, not a pointer.
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {HPTR_TY});
    return getOrCreateFunc(builder, "eco_list_head_hybrid", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateListTailHybrid(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {HPTR_TY});
    return getOrCreateFunc(builder, "eco_list_tail_hybrid", funcTy, /*gcLeaf=*/false);
}

// These read a Tuple2 field that is stored unboxed.
LLVM::LLVMFuncOp EcoRuntime::getOrCreateTuple2Get0I64(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(I64_TY, {HPTR_TY});
    return getOrCreateFunc(builder, "eco_tuple2_get0_i64", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateTuple2Get1I64(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(I64_TY, {HPTR_TY});
    return getOrCreateFunc(builder, "eco_tuple2_get1_i64", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateTuple2Get0F64(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(F64_TY, {HPTR_TY});
    return getOrCreateFunc(builder, "eco_tuple2_get0_f64", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateTuple2Get1F64(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(F64_TY, {HPTR_TY});
    return getOrCreateFunc(builder, "eco_tuple2_get1_f64", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateTuple2Get0Char(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(CHAR_TY, {HPTR_TY});
    return getOrCreateFunc(builder, "eco_tuple2_get0_char", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateTuple2Get1Char(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(CHAR_TY, {HPTR_TY});
    return getOrCreateFunc(builder, "eco_tuple2_get1_char", funcTy, /*gcLeaf=*/true);
}

// These read a Tuple3 field that is stored unboxed.
LLVM::LLVMFuncOp EcoRuntime::getOrCreateTuple3Get0I64(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(I64_TY, {HPTR_TY});
    return getOrCreateFunc(builder, "eco_tuple3_get0_i64", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateTuple3Get1I64(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(I64_TY, {HPTR_TY});
    return getOrCreateFunc(builder, "eco_tuple3_get1_i64", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateTuple3Get2I64(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(I64_TY, {HPTR_TY});
    return getOrCreateFunc(builder, "eco_tuple3_get2_i64", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateTuple3Get0F64(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(F64_TY, {HPTR_TY});
    return getOrCreateFunc(builder, "eco_tuple3_get0_f64", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateTuple3Get1F64(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(F64_TY, {HPTR_TY});
    return getOrCreateFunc(builder, "eco_tuple3_get1_f64", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateTuple3Get2F64(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(F64_TY, {HPTR_TY});
    return getOrCreateFunc(builder, "eco_tuple3_get2_f64", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateTuple3Get0Char(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(CHAR_TY, {HPTR_TY});
    return getOrCreateFunc(builder, "eco_tuple3_get0_char", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateTuple3Get1Char(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(CHAR_TY, {HPTR_TY});
    return getOrCreateFunc(builder, "eco_tuple3_get1_char", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateTuple3Get2Char(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(CHAR_TY, {HPTR_TY});
    return getOrCreateFunc(builder, "eco_tuple3_get2_char", funcTy, /*gcLeaf=*/true);
}

// These read a Record field that is stored unboxed.
LLVM::LLVMFuncOp EcoRuntime::getOrCreateRecordGetI64(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(I64_TY, {HPTR_TY, I32_TY});
    return getOrCreateFunc(builder, "eco_record_get_i64", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateRecordGetF64(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(F64_TY, {HPTR_TY, I32_TY});
    return getOrCreateFunc(builder, "eco_record_get_f64", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateRecordGetChar(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(CHAR_TY, {HPTR_TY, I32_TY});
    return getOrCreateFunc(builder, "eco_record_get_char", funcTy, /*gcLeaf=*/true);
}

// These read a Custom field that is stored unboxed.
LLVM::LLVMFuncOp EcoRuntime::getOrCreateCustomGetI64(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(I64_TY, {HPTR_TY, I32_TY});
    return getOrCreateFunc(builder, "eco_custom_get_i64", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateCustomGetF64(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(F64_TY, {HPTR_TY, I32_TY});
    return getOrCreateFunc(builder, "eco_custom_get_f64", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateCustomGetChar(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(CHAR_TY, {HPTR_TY, I32_TY});
    return getOrCreateFunc(builder, "eco_custom_get_char", funcTy, /*gcLeaf=*/true);
}

// These read an Array element that is stored unboxed.
LLVM::LLVMFuncOp EcoRuntime::getOrCreateArrayGetI64(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(I64_TY, {HPTR_TY, I64_TY});
    return getOrCreateFunc(builder, "eco_array_get_i64", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateArrayGetF64(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(F64_TY, {HPTR_TY, I64_TY});
    return getOrCreateFunc(builder, "eco_array_get_f64", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateArrayGetChar(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(CHAR_TY, {HPTR_TY, I64_TY});
    return getOrCreateFunc(builder, "eco_array_get_char", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateCrash(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(VOID_TY, {HPTR_TY});
    return getOrCreateFunc(builder, "eco_crash", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateGcAddRoot(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(VOID_TY, {PTR_TY});
    return getOrCreateFunc(builder, "eco_gc_add_root", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateGcStackRangePoint(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(I64_TY, {});
    return getOrCreateFunc(builder, "eco_gc_stack_range_point", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateGcPushStackRange(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(VOID_TY, {PTR_TY, I64_TY, I64_TY});
    return getOrCreateFunc(builder, "eco_gc_push_stack_range", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateGcRestoreStackRangePoint(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(VOID_TY, {I64_TY});
    return getOrCreateFunc(builder, "eco_gc_restore_stack_range_point", funcTy, /*gcLeaf=*/true);
}

// The saturated-call markers are replaced, or just removed, by `expandSatMarkers` in
// EcoBackend.cpp. They are markers rather than branches emitted here because the call
// can sit in a single-block `scf` region, where this conversion cannot create blocks.
// Both are variadic so that one declaration covers every call shape:
//   __eco_sat_begin(closure: hptr, N, KC, RC, satByteOff: i64, ...newargs) -> ptr
//   __eco_sat_end(tok: ptr, slowResult: <R>)
// `closure` has been through `__eco_resolve_fwd`. N is the number of new arguments,
// KC their packed slot kinds, RC the result's kind, and `satByteOff` the offset in
// the closure's evaluator descriptor of its entry for N arguments. `tok` is the
// result of the matching begin marker. `slowResult` is the closure call's result as
// the code between the markers produces it: either the value the call returned or one
// loaded from the stack slot the call wrote it to. <R> is its type.
LLVM::LLVMFuncOp EcoRuntime::getOrCreateSatBeginMarker(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(
        PTR_TY, {HPTR_TY, I64_TY, I64_TY, I64_TY, I64_TY}, /*isVarArg=*/true);
    return getOrCreateFunc(builder, "__eco_sat_begin", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateSatEndMarker(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(VOID_TY, {PTR_TY},
                                              /*isVarArg=*/true);
    return getOrCreateFunc(builder, "__eco_sat_end", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateRegisterTypeGraph(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(VOID_TY, {PTR_TY});
    return getOrCreateFunc(builder, "eco_register_type_graph", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateRegisterTypeDescs(OpBuilder &builder) const {
    // eco_register_type_descs(roots: ptr, n: i32) -> void
    auto funcTy = LLVM::LLVMFunctionType::get(VOID_TY, {PTR_TY, I32_TY});
    return getOrCreateFunc(builder, "eco_register_type_descs", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateDispatchStatsFast(OpBuilder &builder) const {
    // eco_dispatch_stats_fast(evaluator_fp: ptr) -> void
    auto funcTy = LLVM::LLVMFunctionType::get(VOID_TY, {PTR_TY});
    return getOrCreateFunc(builder, "eco_dispatch_stats_fast", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateCtorCensusCount(OpBuilder &builder) const {
    // eco_ctor_census_count(id: i32, which: i32) -> void
    auto funcTy = LLVM::LLVMFunctionType::get(VOID_TY, {I32_TY, I32_TY});
    return getOrCreateFunc(builder, "eco_ctor_census_count", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateCtorCensusMark(OpBuilder &builder) const {
    // eco_ctor_census_mark(obj: hptr, id: i32) -> void
    auto funcTy = LLVM::LLVMFunctionType::get(VOID_TY, {HPTR_TY, I32_TY});
    return getOrCreateFunc(builder, "eco_ctor_census_mark", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateGencallStats(OpBuilder &builder) const {
    // eco_gencall_stats(reason: i32) -> void
    auto funcTy = LLVM::LLVMFunctionType::get(VOID_TY, {I32_TY});
    return getOrCreateFunc(builder, "eco_gencall_stats", funcTy, /*gcLeaf=*/true);
}

// The slot-cast barriers outlive the other markers: `StripEcoCastBarriersPass` in
// EcoPtrIntVerify.cpp turns their calls into plain casts after RS4GC.
LLVM::LLVMFuncOp EcoRuntime::getOrCreateSlotToHPtr(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {I64_TY});
    return getOrCreateFunc(builder, kSlotToHPtrSym, funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateHPtrToSlot(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(I64_TY, {HPTR_TY});
    return getOrCreateFunc(builder, kHPtrToSlotSym, funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateIntPow(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(I64_TY, {I64_TY, I64_TY});
    return getOrCreateFunc(builder, "eco_int_pow", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateHashValue(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(I64_TY, {HPTR_TY});
    return getOrCreateFunc(builder, "eco_hash_value", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateHashString(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(I64_TY, {HPTR_TY});
    return getOrCreateFunc(builder, "eco_hash_string", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateHashI64(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(I64_TY, {I64_TY});
    return getOrCreateFunc(builder, "eco_hash_i64", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateHashF64(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(I64_TY, {Float64Type::get(ctx)});
    return getOrCreateFunc(builder, "eco_hash_f64", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateHashChar(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(I64_TY, {IntegerType::get(ctx, 32)});
    return getOrCreateFunc(builder, "eco_hash_char", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateHashMixString(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(I64_TY, {I64_TY, HPTR_TY});
    return getOrCreateFunc(builder, "eco_hash_mix_string", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateHashWalk(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(I64_TY, {I64_TY, I64_TY, HPTR_TY, I64_TY});
    return getOrCreateFunc(builder, "eco_hash_walk", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateUtilsEqual(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {HPTR_TY, HPTR_TY});
    return getOrCreateFunc(builder, "Elm_Kernel_Utils_equal", funcTy,
                           /*gcLeaf=*/kernelGcLeafEnabled());
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateValueEqMarker(OpBuilder &builder) const {
    // Replaced by `expandValueEqFastPath` in EcoBackend.cpp.
    auto funcTy = LLVM::LLVMFunctionType::get(I1_TY, {HPTR_TY, HPTR_TY});
    return getOrCreateFunc(builder, "__eco_value_eq", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateGetOrderLT(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {});
    return getOrCreateFunc(builder, "Eco_Runtime_getOrderLT", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateGetOrderEQ(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {});
    return getOrCreateFunc(builder, "Eco_Runtime_getOrderEQ", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateGetOrderGT(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {});
    return getOrCreateFunc(builder, "Eco_Runtime_getOrderGT", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateOrderFromSign(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {I64_TY});
    return getOrCreateFunc(builder, "eco_order_from_sign", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateStringCmp3(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(I64_TY, {HPTR_TY, HPTR_TY});
    return getOrCreateFunc(builder, "eco_string_cmp3", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateStringEq(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(I64_TY, {HPTR_TY, HPTR_TY});
    return getOrCreateFunc(builder, "eco_string_eq", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateStringCmpOrder(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {HPTR_TY, HPTR_TY});
    return getOrCreateFunc(builder, "eco_string_cmp_order", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateStringLenInlineMarker(OpBuilder &b) const {
    // Replaced by `expandStringLenMarkers` in EcoBackend.cpp.
    auto funcTy = LLVM::LLVMFunctionType::get(I64_TY, {HPTR_TY});
    return getOrCreateFunc(b, "__eco_string_len_inline", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateHashedHashInlineMarker(OpBuilder &b) const {
    // Replaced by `expandHashedHashMarkers` in EcoBackend.cpp.
    auto funcTy = LLVM::LLVMFunctionType::get(I32_TY, {HPTR_TY});
    return getOrCreateFunc(b, "__eco_hashed_hash_inline", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateStringLength(OpBuilder &b) const {
    auto funcTy = LLVM::LLVMFunctionType::get(I64_TY, {HPTR_TY});
    return getOrCreateFunc(b, "Elm_Kernel_String_length", funcTy);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateStringAppend(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {HPTR_TY, HPTR_TY});
    return getOrCreateFunc(builder, "eco_string_append", funcTy);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateListAppend(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {HPTR_TY, HPTR_TY});
    return getOrCreateFunc(builder, "eco_list_append", funcTy);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateUtilsCmp3(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(I64_TY, {HPTR_TY, HPTR_TY});
    return getOrCreateFunc(builder, "Elm_Kernel_Utils_cmp3", funcTy);
}

//===----------------------------------------------------------------------===//
// String Conversions
//===----------------------------------------------------------------------===//

LLVM::LLVMFuncOp EcoRuntime::getOrCreateStringFromInt(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {I64_TY});
    return getOrCreateFunc(builder, "elm_string_from_int", funcTy);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateStringFromDouble(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(HPTR_TY, {F64_TY});
    return getOrCreateFunc(builder, "elm_string_from_double", funcTy);
}

//===----------------------------------------------------------------------===//
// Debug Functions
//===----------------------------------------------------------------------===//

LLVM::LLVMFuncOp EcoRuntime::getOrCreateDbgPrint(OpBuilder &builder) const {
    // eco_dbg_print(args: ptr, num_args: i32) -> void
    auto funcTy = LLVM::LLVMFunctionType::get(VOID_TY, {PTR_TY, I32_TY});
    return getOrCreateFunc(builder, "eco_dbg_print", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateDbgPrintInt(OpBuilder &builder) const {
    // eco_dbg_print_int(value: i64) -> void
    auto funcTy = LLVM::LLVMFunctionType::get(VOID_TY, {I64_TY});
    return getOrCreateFunc(builder, "eco_dbg_print_int", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateDbgPrintFloat(OpBuilder &builder) const {
    // eco_dbg_print_float(value: f64) -> void
    auto funcTy = LLVM::LLVMFunctionType::get(VOID_TY, {F64_TY});
    return getOrCreateFunc(builder, "eco_dbg_print_float", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateDbgPrintChar(OpBuilder &builder) const {
    // eco_dbg_print_char(value: i32) -> void
    auto funcTy = LLVM::LLVMFunctionType::get(VOID_TY, {CHAR_TY});
    return getOrCreateFunc(builder, "eco_dbg_print_char", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateDbgPrintTyped(OpBuilder &builder) const {
    // eco_dbg_print_typed(values: ptr, type_ids: ptr, num_args: i32) -> void
    auto funcTy = LLVM::LLVMFunctionType::get(VOID_TY, {PTR_TY, PTR_TY, I32_TY});
    return getOrCreateFunc(builder, "eco_dbg_print_typed", funcTy, /*gcLeaf=*/true);
}

//===----------------------------------------------------------------------===//
// Libc Math Functions
//===----------------------------------------------------------------------===//

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAsin(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(F64_TY, {F64_TY});
    return getOrCreateFunc(builder, "asin", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAcos(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(F64_TY, {F64_TY});
    return getOrCreateFunc(builder, "acos", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAtan(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(F64_TY, {F64_TY});
    return getOrCreateFunc(builder, "atan", funcTy, /*gcLeaf=*/true);
}

LLVM::LLVMFuncOp EcoRuntime::getOrCreateAtan2(OpBuilder &builder) const {
    auto funcTy = LLVM::LLVMFunctionType::get(F64_TY, {F64_TY, F64_TY});
    return getOrCreateFunc(builder, "atan2", funcTy, /*gcLeaf=*/true);
}

#undef I64_TY
#undef I32_TY
#undef CHAR_TY
#undef I8_TY
#undef F64_TY
#undef PTR_TY
#undef HPTR_TY
#undef VOID_TY

//===----------------------------------------------------------------------===//
// Allocation Call
//===----------------------------------------------------------------------===//

Value eco::detail::emitAllocWithSafepoint(
    Operation *op,
    ConversionPatternRewriter &rewriter,
    const EcoRuntime &runtime,
    LLVM::LLVMFuncOp allocFunc,
    ValueRange args) {
    auto allocCall = LLVM::CallOp::create(rewriter, op->getLoc(), allocFunc, args);
    return allocCall.getResult();
}

//===----------------------------------------------------------------------===//
// String Conversion Utilities
//===----------------------------------------------------------------------===//

std::string eco::detail::stringGlobalName(StringRef utf8) {
    static const bool forceClash = [] {
        const char *e = ::getenv("ECO_TEST_STRING_NAME_CLASH");
        return e && *e && StringRef(e) != "0";
    }();
    if (forceClash)
        return "__eco_str_" + std::string(32, '0');
    const llvm::XXH128_hash_t h = llvm::xxh3_128bits(
        reinterpret_cast<const uint8_t *>(utf8.data()), utf8.size());
    char hex[33];
    std::snprintf(hex, sizeof hex, "%016llx%016llx", (unsigned long long)h.high64,
                  (unsigned long long)h.low64);
    return std::string("__eco_str_") + hex;
}

std::vector<uint16_t> eco::detail::utf8ToUtf16(StringRef utf8) {
    std::vector<uint16_t> result;
    result.reserve(utf8.size());

    const char *ptr = utf8.data();
    const char *end = ptr + utf8.size();

    while (ptr < end) {
        uint32_t codepoint;
        unsigned char c = *ptr++;

        if ((c & 0x80) == 0) {
            codepoint = c;
        } else if ((c & 0xE0) == 0xC0) {
            codepoint = (c & 0x1F) << 6;
            if (ptr < end) codepoint |= (*ptr++ & 0x3F);
        } else if ((c & 0xF0) == 0xE0) {
            codepoint = (c & 0x0F) << 12;
            if (ptr < end) codepoint |= (*ptr++ & 0x3F) << 6;
            if (ptr < end) codepoint |= (*ptr++ & 0x3F);
        } else if ((c & 0xF8) == 0xF0) {
            codepoint = (c & 0x07) << 18;
            if (ptr < end) codepoint |= (*ptr++ & 0x3F) << 12;
            if (ptr < end) codepoint |= (*ptr++ & 0x3F) << 6;
            if (ptr < end) codepoint |= (*ptr++ & 0x3F);
        } else {
            codepoint = 0xFFFD;
        }

        if (codepoint <= 0xFFFF) {
            result.push_back(static_cast<uint16_t>(codepoint));
        } else {
            codepoint -= 0x10000;
            result.push_back(static_cast<uint16_t>(0xD800 + (codepoint >> 10)));
            result.push_back(static_cast<uint16_t>(0xDC00 + (codepoint & 0x3FF)));
        }
    }

    return result;
}

// Every `getOrCreateX` member must be called here, and nothing checks that. If one is
// missing and the module does not already declare its function, a pattern that asks
// for it while the object is frozen fails an assertion or, in a build without
// assertions, changes the module while other threads may be reading it.
void EcoRuntime::materializeAllRuntimeDecls(OpBuilder &b) const {
    getOrCreateAllocInt(b); getOrCreateAllocFloat(b); getOrCreateAllocChar(b);
    getOrCreateAllocCons(b); getOrCreateAllocTuple2(b); getOrCreateAllocTuple3(b);
    getOrCreateAllocRecord(b); getOrCreateAllocCustom(b); getOrCreateAllocCustomHashSlot(b); getOrCreateAllocString(b);
    getOrCreateAllocStringLiteral(b); getOrCreateAllocStringLiteralUtf8(b);
    getOrCreateAllocClosure(b);
    getOrCreateAllocClosureK(b); getOrCreateInternClosure0(b);
    getOrCreateAllocate(b);
    getOrCreateAllocIntFast(b); getOrCreateAllocFloatFast(b); getOrCreateAllocCharFast(b);
    getOrCreateAllocConsFast(b); getOrCreateAllocTuple2Fast(b); getOrCreateAllocTuple3Fast(b);
    getOrCreateAllocRecordFast(b); getOrCreateAllocCustomFast(b); getOrCreateAllocStringFast(b);
    getOrCreateAllocClosureFast(b);
    getOrCreateAllocIntSlow(b); getOrCreateAllocFloatSlow(b); getOrCreateAllocCharSlow(b);
    getOrCreateAllocConsSlow(b); getOrCreateAllocTuple2Slow(b); getOrCreateAllocTuple3Slow(b);
    getOrCreateAllocRecordSlow(b); getOrCreateAllocCustomSlow(b); getOrCreateAllocStringSlow(b);
    getOrCreateAllocClosureSlow(b); getOrCreateAllocClosureGroupL(b);
    getOrCreateAllocRegionFast(b); getOrCreateAllocRegionSlow(b);
    getOrCreateInitConsAt(b); getOrCreateInitTuple2At(b); getOrCreateInitTuple3At(b);
    getOrCreateInitRecordAt(b); getOrCreateInitCustomAt(b); getOrCreateInitStringAt(b);
    getOrCreateStoreField(b); getOrCreateStoreFieldI64(b); getOrCreateStoreFieldF64(b);
    getOrCreateStoreRecordField(b); getOrCreateStoreRecordFieldI64(b);
    getOrCreateStoreRecordFieldF64(b); getOrCreateSetUnboxed(b);
    getOrCreateAllocTuple2Uninit(b); getOrCreateAllocTuple3Uninit(b); getOrCreateAllocConsUninit(b);
    getOrCreateStoreTupleField(b); getOrCreateStoreTupleFieldI64(b); getOrCreateStoreTupleFieldF64(b);
    getOrCreateStoreConsHead(b); getOrCreateStoreConsHeadI64(b); getOrCreateStoreConsHeadF64(b);
    getOrCreateStoreConsTail(b);
    getOrCreatePapExtendL(b); getOrCreateClosureCallSaturated(b);
    getOrCreateHashValue(b); getOrCreateHashString(b); getOrCreateHashI64(b);
    getOrCreateHashF64(b); getOrCreateHashChar(b); getOrCreateHashMixString(b); getOrCreateHashWalk(b);
    getOrCreateClosureCallSaturatedEval(b); getOrCreateApplyClosure(b);
    getOrCreateApplyClosureTyped(b); getOrCreateApplyClosureEval(b);
    getOrCreateResolveHPtr(b); getOrCreateGetTag(b);
    getOrCreateResolveFwdMarker(b); getOrCreateFollowForward(b);
    getOrCreateGetTagInlineMarker(b);
    getOrCreateAllocInlineMarker(b);
    if (module.lookupSymbol("__eco_object_stack_save")) getOrCreateObjectStackAlloc(b);   // The pass from `createEcoStackObjectsPass` ran.
    getOrCreateConsHeadI64(b); getOrCreateConsHeadF64(b); getOrCreateConsHeadChar(b);
    getOrCreateListHeadHybrid(b); getOrCreateListTailHybrid(b);
    getOrCreateListHeadInlineMarker(b); getOrCreateListTailInlineMarker(b);
    getOrCreateTuple2Get0I64(b); getOrCreateTuple2Get1I64(b);
    getOrCreateTuple2Get0F64(b); getOrCreateTuple2Get1F64(b);
    getOrCreateTuple2Get0Char(b); getOrCreateTuple2Get1Char(b);
    getOrCreateTuple3Get0I64(b); getOrCreateTuple3Get1I64(b); getOrCreateTuple3Get2I64(b);
    getOrCreateTuple3Get0F64(b); getOrCreateTuple3Get1F64(b); getOrCreateTuple3Get2F64(b);
    getOrCreateTuple3Get0Char(b); getOrCreateTuple3Get1Char(b); getOrCreateTuple3Get2Char(b);
    getOrCreateRecordGetI64(b); getOrCreateRecordGetF64(b); getOrCreateRecordGetChar(b);
    getOrCreateCustomGetI64(b); getOrCreateCustomGetF64(b); getOrCreateCustomGetChar(b);
    getOrCreateArrayGetI64(b); getOrCreateArrayGetF64(b); getOrCreateArrayGetChar(b);
    getOrCreateCrash(b); getOrCreateGcAddRoot(b); getOrCreateGcStackRangePoint(b);
    getOrCreateGcPushStackRange(b); getOrCreateGcRestoreStackRangePoint(b);
    getOrCreateSatBeginMarker(b); getOrCreateSatEndMarker(b);
    getOrCreateRegisterTypeGraph(b); getOrCreateRegisterTypeDescs(b); getOrCreateDispatchStatsFast(b); getOrCreateGencallStats(b);
    getOrCreateCtorCensusCount(b); getOrCreateCtorCensusMark(b);
    getOrCreateSlotToHPtr(b); getOrCreateHPtrToSlot(b);
    getOrCreateIntPow(b); getOrCreateUtilsEqual(b);
    getOrCreateValueEqMarker(b);
    getOrCreateGetOrderLT(b); getOrCreateGetOrderEQ(b); getOrCreateGetOrderGT(b);
    getOrCreateStringCmp3(b); getOrCreateStringCmpOrder(b); getOrCreateUtilsCmp3(b);
    getOrCreateStringEq(b);
    getOrCreateStringLenInlineMarker(b); getOrCreateStringLength(b);
    getOrCreateHashedHashInlineMarker(b);
    getOrCreateOrderFromSign(b);
    getOrCreateStringFromInt(b); getOrCreateStringFromDouble(b);
    getOrCreateStringAppend(b); getOrCreateListAppend(b);
    getOrCreateDbgPrint(b); getOrCreateDbgPrintInt(b); getOrCreateDbgPrintFloat(b);
    getOrCreateDbgPrintChar(b); getOrCreateDbgPrintTyped(b);
    getOrCreateAsin(b); getOrCreateAcos(b); getOrCreateAtan(b); getOrCreateAtan2(b);
}
