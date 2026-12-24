//===- EcoToLLVMErrorDebug.cpp - Error and debug lowering patterns --------===//
//
// Three eco operations report to a person or stop the program, and in native code the runtime does that work.
// This file holds the patterns, part of the eco-to-LLVM dialect conversion, that lower them to calls into the
// runtime:
//
// - `eco.dbg`, which a direct call of `Debug.log` is compiled to, prints its operands. An op that gives a type
//   for each of its operands, so that values can be printed in Elm syntax, as numeric type ids (`arg_type_ids`)
//   or as type descriptors (`arg_types`), becomes one call of `eco_dbg_print_typed`. Any other becomes one
//   `eco_dbg_print*` call per operand, chosen by the operand's type.
// - `eco.crash` calls `eco_crash` with its message and ends the block with `llvm.unreachable`.
// - `eco.expect` tests a condition. If it is false, the program crashes as with `eco.crash`; otherwise it goes on,
//   with the op's passthrough operand as the op's result.
//
// `EcoRuntime` declares every runtime function called here gc-leaf, so none of the calls is a safepoint, a place
// where a collection may run, and nothing here emits a safepoint of its own. That is what lets the `eco.dbg` lowering
// store a heap pointer into a stack array as a bare `ptrtoint` word, which the collector does not know of: no
// collection can move the object before the call has read the word.
//
// The lowering of `eco.expect` adds blocks, so the region that holds one must allow more than one block.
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

/// The pattern that lowers `eco.dbg` to calls that print its operands.
///
/// The typed form is used when `arg_type_ids` or `arg_types` has one entry per operand and there is at least one
/// operand. It is a single call `eco_dbg_print_typed(values, type_ids, count)` over two stack arrays:
///
/// - `values` holds an i64 word per operand: an i64 (Int) as it is, the bits of an f64 (Float), an i32 (Char)
///   zero-extended, or the word of a heap pointer.
/// - `type_ids` holds an i32 per operand, with the type id in bits 29:0 and the operand's slot kind in bits 31:30:
///   1 for an i64, 2 for an f64, 3 for an i32, and 0 for any other type. With `arg_type_ids` the word is a constant,
///   made from the low 30 bits of the given id. With `arg_types` the id is loaded when the program runs, from the
///   start of the type descriptor that the entry names: the runtime assigns those ids when it registers the
///   descriptors, so they cannot be constants in the code.
///
/// The untyped form is one call per operand: `eco_dbg_print_int` for an i64, `eco_dbg_print_float` for an f64,
/// `eco_dbg_print_char` for an i32, and for any other type `eco_dbg_print` with an array of one i64.
///
/// Both forms choose by the operand's type before conversion. An i1 operand is not supported, although the op allows
/// it: it would fill only one byte of its word, and the runtime would read the whole word as a heap pointer. A Bool
/// must be boxed first. An `eco.dbg` with no operands lowers to nothing.
struct DbgOpLowering : public OpConversionPattern<DbgOp> {
    /// The source of the runtime functions' declarations. Not owned; it must outlive the pattern.
    const EcoRuntime &runtime;

    /// Creates the pattern, which keeps references to `typeConverter` and `runtime`. Both must outlive it.
    DbgOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                  const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    /// Replaces `op` with the print calls that the type's comment describes. Always succeeds.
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

                // Int, Float and Char operands are passed raw. The kind tells the runtime how to read the word, so
                // that it can print them without a box.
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

/// The pattern that lowers `eco.crash` to a call of `eco_crash` with the message, followed by `llvm.unreachable`.
struct CrashOpLowering : public OpConversionPattern<CrashOp> {
    /// The source of the declaration of `eco_crash`. Not owned; it must outlive the pattern.
    const EcoRuntime &runtime;

    /// Creates the pattern, which keeps references to `typeConverter` and `runtime`. Both must outlive it.
    CrashOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                    const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    /// Replaces `op` with the call and the `llvm.unreachable`. Always succeeds.
    LogicalResult
    matchAndRewrite(CrashOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        auto loc = op.getLoc();

        auto func = runtime.getOrCreateCrash(rewriter);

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

/// The pattern that lowers `eco.expect` to a conditional branch to a crash.
///
/// The op's block is split at the op. The first half ends in a branch on the condition: true goes on to the second
/// half, and false to a new block that calls `eco_crash` with the message and ends in `llvm.unreachable`. The
/// passthrough value replaces the op's result.
struct ExpectOpLowering : public OpConversionPattern<ExpectOp> {
    /// The source of the declaration of `eco_crash`. Not owned; it must outlive the pattern.
    const EcoRuntime &runtime;

    /// Creates the pattern, which keeps references to `typeConverter` and `runtime`. Both must outlive it.
    ExpectOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                     const EcoRuntime &runtime)
        : OpConversionPattern(typeConverter, ctx), runtime(runtime) {}

    /// Replaces `op` with the branch and the crash block that the type's comment describes. Always succeeds.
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
