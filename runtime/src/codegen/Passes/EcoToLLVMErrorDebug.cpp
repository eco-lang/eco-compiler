//===- EcoToLLVMErrorDebug.cpp - Error and debug lowering patterns --------===//
//
// Debug printing and crashes in compiled code must become calls into the
// runtime. This file holds the patterns, part of the eco-to-LLVM dialect
// conversion, that do it for three eco operations:
//
// - `eco.dbg` prints its operands, through `eco_dbg_print_typed` when the op
//   carries one type id per operand (`arg_type_ids`), and otherwise through
//   one `eco_dbg_print*` call per operand chosen by the operand's type.
// - `eco.crash` calls `eco_crash` with its message and ends the block with
//   `llvm.unreachable`.
// - `eco.expect` splits its block: when its condition is false, control goes
//   to a new block that crashes as `eco.crash` does; otherwise it continues
//   with the passthrough value as the op's result.
//
// Every runtime function called here is declared gc-leaf by `EcoRuntime`, so
// RewriteStatepointsForGC makes none of these calls a statepoint, and nothing
// here emits a safepoint marker. That is what lets the `eco.dbg` lowering
// store a heap pointer into a stack array as a bare `ptrtoint` word: no
// collection can move the object before the call has read it.
//
// Because `eco.expect` adds blocks, an op that contains one must allow
// more than one block in its region.
//
//===----------------------------------------------------------------------===//

#include "EcoToLLVMInternal.h"
#include "../dialect/EcoDialect.h"
#include "../dialect/EcoOps.h"

#include "mlir/Dialect/ControlFlow/IR/ControlFlowOps.h"

using namespace mlir;
using namespace eco;
using namespace eco::detail;

namespace {

//===----------------------------------------------------------------------===//
// eco.dbg -> call eco_dbg_print variants
//===----------------------------------------------------------------------===//

/**
 * The pattern that lowers `eco.dbg` to calls that print its operands.
 *
 * When `arg_type_ids` has one entry per operand and there is at least one
 * operand, it emits a single `eco_dbg_print_typed(values, type_ids, count)`
 * call over two stack arrays: each i64 or ptr(1) operand as an i64 word
 * (other types are stored unconverted), and each type id truncated to i32.
 * With `arg_types` instead (CGEN_115), each type word is a 32-bit load of the
 * named descriptor's runtime id with the operand's kind or'ed into bits 31:30.
 * Otherwise it emits one call per operand: an i64 operand goes to
 * `eco_dbg_print_int`, an f64 to `eco_dbg_print_float`, an i32 (a Char) to
 * `eco_dbg_print_char`, and any other type to `eco_dbg_print` as a
 * one-element i64 array. The type tested is the operand's type before
 * conversion. An `eco.dbg` with no operands lowers to nothing.
 */
struct DbgOpLowering : public OpConversionPattern<DbgOp> {
    // The runtime declarations the call targets come from. It must outlive
    // the pattern.
    const EcoRuntime &runtime;

    // Creates the pattern; `runtime` is kept by reference.
    DbgOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                  const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    // Replaces `op` with the print calls described on the type. Always
    // succeeds.
    LogicalResult
    matchAndRewrite(DbgOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();
        auto *ctx = rewriter.getContext();

        auto ptrTy = LLVM::LLVMPointerType::get(ctx);
        auto i32Ty = IntegerType::get(ctx, 32);
        auto i64Ty = IntegerType::get(ctx, 64);

        auto origArgs = op.getArgs();
        auto args = adaptor.getArgs();

        auto argTypeIds = op.getArgTypeIds();
        // `arg_types` (CGEN_036, CGEN_115): one type descriptor symbol per operand, whose runtime id is loaded
        // from word 0 of the descriptor global; never a constant of the code (FORBID_DBG_002).
        ArrayAttr argTypes = op.getArgTypesAttr();
        const bool typed = (argTypeIds && argTypeIds->size() == args.size()) ||
                           (argTypes && argTypes.size() == args.size());
        if (typed && !args.empty()) {
            auto func = runtime.getOrCreateDbgPrintTyped(rewriter);
            uint32_t numArgs = args.size();

            auto valArrayTy = LLVM::LLVMArrayType::get(i64Ty, numArgs);
            auto typeArrayTy = LLVM::LLVMArrayType::get(i32Ty, numArgs);
            auto one = LLVM::ConstantOp::create(rewriter, loc, i32Ty, 1);
            auto valuesAlloca = LLVM::AllocaOp::create(rewriter, loc, ptrTy, valArrayTy, one);
            auto typesAlloca = LLVM::AllocaOp::create(rewriter, loc, ptrTy, typeArrayTy, one);

            for (size_t i = 0; i < numArgs; i++) {
                Value arg = args[i];

                // The operand's slot kind, from its original type (plans/primitive-boxing-elimination.md step
                // 7b): an Int (i64), Float (f64) or Char (i32) is passed raw, its kind in bits 31:30 of the type
                // id word, so the runtime prints it without a box; anything else is a boxed word (kind 0).
                Type origType = origArgs[i].getType();
                int64_t kind = 0;
                Value valAsI64;
                if (origType.isInteger(64)) {
                    kind = 1;
                    valAsI64 = arg;
                } else if (origType.isF64()) {
                    kind = 2;
                    valAsI64 = LLVM::BitcastOp::create(rewriter, loc, i64Ty, arg);
                } else if (origType.isInteger(32)) {
                    kind = 3;
                    valAsI64 = LLVM::ZExtOp::create(rewriter, loc, i64Ty, arg);
                } else {
                    // `valueToI64` turns a ptr(1) into an i64 and passes an i64 through.
                    valAsI64 = valueToI64(rewriter, loc, arg);
                }

                auto idx = LLVM::ConstantOp::create(rewriter, loc, i32Ty, (int64_t)i);
                auto zero = LLVM::ConstantOp::create(rewriter, loc, i32Ty, 0);
                auto valGep = LLVM::GEPOp::create(rewriter, loc, ptrTy, valArrayTy, valuesAlloca,
                                                          ValueRange{zero, idx});
                LLVM::StoreOp::create(rewriter, loc, valAsI64, valGep);

                Value typeIdCst;
                if (argTypes) {
                    auto sym = cast<FlatSymbolRefAttr>(argTypes[i]);
                    Value desc = LLVM::AddressOfOp::create(rewriter, loc, ptrTy, sym.getValue());
                    typeIdCst = LLVM::LoadOp::create(rewriter, loc, i32Ty, desc, /*alignment=*/8);
                    if (kind != 0) {
                        Value kindBits = LLVM::ConstantOp::create(
                            rewriter, loc, i32Ty,
                            static_cast<int64_t>(static_cast<int32_t>(static_cast<uint32_t>(kind) << 30)));
                        typeIdCst = LLVM::OrOp::create(rewriter, loc, typeIdCst, kindBits);
                    }
                } else {
                    int64_t typeId = (*argTypeIds)[i];
                    typeIdCst = LLVM::ConstantOp::create(rewriter, loc, i32Ty,
                                                         static_cast<int64_t>(static_cast<int32_t>(
                                                             (static_cast<uint32_t>(kind) << 30) |
                                                             (static_cast<uint32_t>(typeId) & 0x3FFFFFFFu))));
                }
                auto typeGep = LLVM::GEPOp::create(rewriter, loc, ptrTy, typeArrayTy, typesAlloca,
                                                           ValueRange{zero, idx});
                LLVM::StoreOp::create(rewriter, loc, typeIdCst, typeGep);
            }

            auto numArgsCst = LLVM::ConstantOp::create(rewriter, loc, i32Ty, (int64_t)numArgs);
            LLVM::CallOp::create(rewriter, loc, func, ValueRange{valuesAlloca, typesAlloca, numArgsCst});
        } else {
            for (size_t i = 0; i < args.size(); i++) {
                Type origType = origArgs[i].getType();
                Value arg = args[i];

                if (origType.isInteger(64)) {
                    auto func = runtime.getOrCreateDbgPrintInt(rewriter);
                    LLVM::CallOp::create(rewriter, loc, func, ValueRange{arg});
                } else if (origType.isF64()) {
                    auto func = runtime.getOrCreateDbgPrintFloat(rewriter);
                    LLVM::CallOp::create(rewriter, loc, func, ValueRange{arg});
                } else if (eco::isEcoCharType(origType)) {
                    auto func = runtime.getOrCreateDbgPrintChar(rewriter);
                    LLVM::CallOp::create(rewriter, loc, func, ValueRange{arg});
                } else {
                    auto func = runtime.getOrCreateDbgPrint(rewriter);

                    auto arrayTy = LLVM::LLVMArrayType::get(i64Ty, 1);
                    auto one = LLVM::ConstantOp::create(rewriter, loc, i32Ty, 1);
                    auto alloca = LLVM::AllocaOp::create(rewriter, loc, ptrTy, arrayTy, one);

                    auto zero = LLVM::ConstantOp::create(rewriter, loc, i32Ty, 0);
                    auto gep = LLVM::GEPOp::create(rewriter, loc, ptrTy, arrayTy, alloca,
                                                            ValueRange{zero, zero});
                    Value argI64 = valueToI64(rewriter, loc, arg);
                    LLVM::StoreOp::create(rewriter, loc, argI64, gep);

                    LLVM::CallOp::create(rewriter, loc, func, ValueRange{alloca, one});
                }
            }
        }

        rewriter.eraseOp(op);
        return success();
    }
};

//===----------------------------------------------------------------------===//
// eco.crash -> call eco_crash + unreachable
//===----------------------------------------------------------------------===//

/**
 * The pattern that lowers `eco.crash` to a call to `eco_crash` with the
 * message, followed by `llvm.unreachable`.
 */
struct CrashOpLowering : public OpConversionPattern<CrashOp> {
    // The runtime declarations `eco_crash` comes from. It must outlive the
    // pattern.
    const EcoRuntime &runtime;

    // Creates the pattern; `runtime` is kept by reference.
    CrashOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                    const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    // Replaces `op` with the call and the `llvm.unreachable`. Always
    // succeeds.
    LogicalResult
    matchAndRewrite(CrashOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();

        auto func = runtime.getOrCreateCrash(rewriter);

        // The converted message is a ptr(1), which is the type `eco_crash`
        // is declared to take.
        Value msg = adaptor.getMessage();

        LLVM::CallOp::create(rewriter, loc, func, ValueRange{msg});

        // `eco.crash` is a terminator, so the block needs one in its place.
        LLVM::UnreachableOp::create(rewriter, loc);

        rewriter.eraseOp(op);
        return success();
    }
};

//===----------------------------------------------------------------------===//
// eco.expect -> conditional crash with passthrough
//===----------------------------------------------------------------------===//

/**
 * The pattern that lowers `eco.expect` to a conditional branch to a crash.
 *
 * The op's block is split at the op. The first half ends in a branch on the
 * condition: true goes on to the second half, false to a new block that
 * calls `eco_crash` with the message and ends in `llvm.unreachable`. The
 * op's result is replaced by the passthrough value.
 */
struct ExpectOpLowering : public OpConversionPattern<ExpectOp> {
    // The runtime declarations `eco_crash` comes from. It must outlive the
    // pattern.
    const EcoRuntime &runtime;

    // Creates the pattern; `runtime` is kept by reference.
    ExpectOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                     const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    // Replaces `op` with the branch and crash block described on the type.
    // Always succeeds.
    LogicalResult
    matchAndRewrite(ExpectOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();

        auto func = runtime.getOrCreateCrash(rewriter);

        Block *currentBlock = op->getBlock();

        Block *continueBlock = rewriter.splitBlock(currentBlock, op->getIterator());
        Block *crashBlock = rewriter.createBlock(continueBlock);

        rewriter.setInsertionPointToStart(crashBlock);
        Value msg = adaptor.getMessage();
        LLVM::CallOp::create(rewriter, loc, func, ValueRange{msg});
        LLVM::UnreachableOp::create(rewriter, loc);

        rewriter.setInsertionPointToEnd(currentBlock);
        cf::CondBranchOp::create(rewriter, loc, adaptor.getCondition(),
                                          continueBlock, crashBlock);

        rewriter.setInsertionPointToStart(continueBlock);
        rewriter.replaceOp(op, adaptor.getPassthrough());

        return success();
    }
};

} // namespace

//===----------------------------------------------------------------------===//
// Pattern Population
//===----------------------------------------------------------------------===//

void eco::detail::populateEcoErrorDebugPatterns(
    EcoTypeConverter &typeConverter,
    RewritePatternSet &patterns,
    const EcoRuntime &runtime) {

    auto *ctx = patterns.getContext();
    patterns.add<DbgOpLowering>(typeConverter, ctx, runtime);
    patterns.add<CrashOpLowering>(typeConverter, ctx, runtime);
    patterns.add<ExpectOpLowering>(typeConverter, ctx, runtime);
}
