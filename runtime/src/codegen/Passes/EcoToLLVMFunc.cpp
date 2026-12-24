//===- EcoToLLVMFunc.cpp - Function lowering patterns ---------------------===//
//
// The standard conversion of `func.func` to `llvm.func` is wrong for two kinds of
// function that eco modules contain. This file holds a pattern for each. It also
// implements the shadow root frames that `EcoToLLVMInternal.h` declares.
//
// A kernel function carries the attribute `is_kernel`. It is implemented in C++,
// and its `func.func` is there to give its type and attributes; a body, if there
// is one, is a stub. It must become an external declaration.
//
// A function that is not a kernel function and has two or more results is called
// an sret function here, for "struct return". The standard conversion would make
// it return an LLVM struct. If the struct held a `ptr addrspace(1)`, a collection
// while the struct was live could leave that pointer stale, because LLVM's
// statepoint rewriting (RS4GC) does not relocate a pointer inside a struct. So
// the function returns `void` instead, and writes its results to a *result
// slot*, memory that the caller provides and passes a pointer to.
//
// Both patterns have a higher benefit than the default of 1, so that they are
// tried before the standard conversion, which is left with every other function.
//
//===----------------------------------------------------------------------===//

#include "EcoToLLVMInternal.h"
#include "../dialect/EcoDialect.h"
#include "../dialect/EcoOps.h"

#include "mlir/Dialect/Func/IR/FuncOps.h"

using namespace mlir;
using namespace eco;
using namespace eco::detail;

namespace {

//===----------------------------------------------------------------------===//
// Kernel func.func -> llvm.func external declaration
//===----------------------------------------------------------------------===//

/// The pattern that replaces a kernel `func.func` with an external `llvm.func`
/// declaration of the same name.
///
/// `!eco.value` parameters and results become `ptr addrspace(1)`. Every other
/// type is kept as it is; the type converter is not used. No result gives
/// `void`, one gives that type, and several give a literal LLVM struct. A stub
/// body is dropped, and so are the attributes, except that the declaration is
/// marked gc-leaf (see `EcoRuntime`) when the function carries `eco.gc_leaf` and
/// `kernelGcLeafEnabled()` is true.
///
/// If the symbol cache of the `EcoRuntime` already has an `llvm.func` of that
/// name, no declaration is made. The existing function is kept, marked gc-leaf
/// under the same condition, and its type is not compared. A new declaration is
/// added to the cache. Because the pattern reads and changes the cache, it must
/// run on one thread, before the `EcoRuntime` is frozen.
struct KernelFuncOpLowering : public OpConversionPattern<func::FuncOp> {
    /// The owner of the symbol cache. It must outlive the pattern.
    const EcoRuntime &runtime;

    /// Creates the pattern with `benefit`. It keeps references to `typeConverter`
    /// and `runtime`, which must both outlive it.
    KernelFuncOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                         const EcoRuntime &runtime, PatternBenefit benefit)
        : OpConversionPattern(typeConverter, ctx, benefit), runtime(runtime) {}

    LogicalResult
    matchAndRewrite(func::FuncOp funcOp, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        if (!funcOp->hasAttr("is_kernel"))
            return failure();

        // The cache lookup avoids a scan of the module for every declaration.
        if (auto existing =
                runtime.lookupSymbol<LLVM::LLVMFuncOp>(funcOp.getName())) {
            // `eco.gc_leaf` would be lost with the `func.func` that is erased, so
            // the function that stays is marked.
            if (kernelGcLeafEnabled() && funcOp->hasAttr("eco.gc_leaf"))
                attachGcLeafPassthrough(rewriter, existing);
            rewriter.eraseOp(funcOp);
            return success();
        }

        auto loc = funcOp.getLoc();
        auto *ctx = rewriter.getContext();

        auto funcType = funcOp.getFunctionType();
        auto hptrTy = getHPtrLLVMType(*ctx);
        SmallVector<Type> argTypes;
        for (Type t : funcType.getInputs()) {
            if (isa<ValueType>(t))
                argTypes.push_back(hptrTy);
            else
                argTypes.push_back(t);
        }

        SmallVector<Type> resultTypes;
        for (Type t : funcType.getResults()) {
            if (isa<ValueType>(t))
                resultTypes.push_back(hptrTy);
            else
                resultTypes.push_back(t);
        }

        Type llvmResultType;
        if (resultTypes.empty()) {
            llvmResultType = LLVM::LLVMVoidType::get(ctx);
        } else if (resultTypes.size() == 1) {
            llvmResultType = resultTypes[0];
        } else {
            llvmResultType = LLVM::LLVMStructType::getLiteral(ctx, resultTypes);
        }

        auto llvmFuncType = LLVM::LLVMFunctionType::get(llvmResultType, argTypes);

        auto llvmFunc = LLVM::LLVMFuncOp::create(rewriter,
            loc, funcOp.getName(), llvmFuncType);

        llvmFunc.setLinkage(LLVM::Linkage::External);

        if (kernelGcLeafEnabled() && funcOp->hasAttr("eco.gc_leaf"))
            attachGcLeafPassthrough(rewriter, llvmFunc);

        // The cache may hold the `func.func` under this name, from the lookup
        // above; this replaces that entry before the operation is erased.
        runtime.cacheSymbol(llvmFunc);

        rewriter.eraseOp(funcOp);
        return success();
    }
};

//===----------------------------------------------------------------------===//
// sret functions: multi-result func.func -> (slot ptr, args...) -> void
//===----------------------------------------------------------------------===//

/// The pattern that replaces a non-kernel `func.func` with two or more results
/// by an `llvm.func` that returns `void` and takes a pointer to the result slot,
/// in address space 0, ahead of its converted parameters.
///
/// The body is moved into the new function and its block argument types are
/// converted; the pointer becomes a new first argument of the entry block.
/// Nothing here writes or reads the slot: the lowering of `eco.return` stores the
/// results into it, and the lowering of `eco.call` allocates it and loads them.
/// The pattern does not give the pointer LLVM's `sret` attribute.
///
/// Linkage is External for a public function and Internal otherwise. Every
/// attribute except the symbol name, the function type and `sym_visibility` is
/// copied unchanged. The pattern fails if a parameter or block argument type
/// does not convert.
///
/// It looks at nothing in the module outside the function, so parts of a module
/// that have been detached from it can be converted in parallel, each with its
/// own type converter and patterns.
struct SretFuncOpLowering : public OpConversionPattern<func::FuncOp> {
    /// Creates the pattern with `benefit`. It keeps a reference to
    /// `typeConverter`, which must outlive it.
    SretFuncOpLowering(EcoTypeConverter &typeConverter, MLIRContext *ctx,
                       PatternBenefit benefit)
        : OpConversionPattern(typeConverter, ctx, benefit) {}

    LogicalResult
    matchAndRewrite(func::FuncOp funcOp, OpAdaptor,
                    ConversionPatternRewriter &rewriter) const override {
        if (funcOp->hasAttr("is_kernel") ||
            funcOp.getFunctionType().getNumResults() < 2)
            return failure();

        auto loc = funcOp.getLoc();
        auto *ctx = rewriter.getContext();
        auto ptrTy = LLVM::LLVMPointerType::get(ctx);

        auto funcType = funcOp.getFunctionType();
        SmallVector<Type> argTypes{ptrTy};
        TypeConverter::SignatureConversion sig(funcType.getNumInputs());
        sig.addInputs(ptrTy); // The slot pointer, which replaces no old argument.
        for (auto [i, t] : llvm::enumerate(funcType.getInputs())) {
            Type ct = getTypeConverter()->convertType(t);
            if (!ct)
                return failure();
            argTypes.push_back(ct);
            sig.addInputs(i, ct);
        }

        auto llvmFuncType =
            LLVM::LLVMFunctionType::get(LLVM::LLVMVoidType::get(ctx), argTypes);
        auto llvmFunc =
            LLVM::LLVMFuncOp::create(rewriter, loc, funcOp.getName(), llvmFuncType);
        llvmFunc.setLinkage(funcOp.isPublic() ? LLVM::Linkage::External
                                              : LLVM::Linkage::Internal);

        for (NamedAttribute attr : funcOp->getAttrs()) {
            StringRef n = attr.getName();
            if (n == funcOp.getSymNameAttrName() ||
                n == funcOp.getFunctionTypeAttrName() ||
                n == "sym_visibility")
                continue;
            llvmFunc->setAttr(n, attr.getValue());
        }

        rewriter.inlineRegionBefore(funcOp.getBody(), llvmFunc.getBody(),
                                    llvmFunc.end());
        if (failed(rewriter.convertRegionTypes(&llvmFunc.getBody(),
                                               *getTypeConverter(), &sig)))
            return failure();

        rewriter.eraseOp(funcOp);
        return success();
    }
};

} // namespace

//===----------------------------------------------------------------------===//
// Shadow Root Frame Implementation
//===----------------------------------------------------------------------===//

ShadowRootFrame eco::detail::installShadowRootPrologue(
    LLVM::LLVMFuncOp func,
    OpBuilder &builder,
    const EcoRuntime &runtime) {

    ShadowRootFrame frame;
    frame.savedPoint = nullptr;
    frame.basePtr = nullptr;

    Block &entryBlock = func.getBody().front();
    SmallVector<BlockArgument> gcArgs;
    for (auto arg : entryBlock.getArguments()) {
        if (isHPtrLLVMType(arg.getType()))
            gcArgs.push_back(arg);
    }

    if (gcArgs.empty())
        return frame;

    int64_t N = static_cast<int64_t>(gcArgs.size());

    auto loc = func.getLoc();
    auto *ctx = builder.getContext();
    auto i8Ty = IntegerType::get(ctx, 8);
    auto i64Ty = IntegerType::get(ctx, 64);
    auto ptrTy = LLVM::LLVMPointerType::get(ctx);

    builder.setInsertionPointToStart(&entryBlock);

    auto countConst = LLVM::ConstantOp::create(builder, loc, i64Ty, N);
    frame.basePtr = LLVM::AllocaOp::create(builder, loc, ptrTy, i64Ty, countConst);

    auto zeroVal = LLVM::ConstantOp::create(builder, loc, i8Ty, 0);
    auto bytesLen = LLVM::ConstantOp::create(builder, loc, i64Ty, N * 8);
    LLVM::MemsetOp::create(builder, loc, frame.basePtr, zeroVal, bytesLen,
                                   /*isVolatile=*/false);

    // Taken before the pushes below, so that restoring it pops them.
    auto rangePointFunc = runtime.getOrCreateGcStackRangePoint(builder);
    frame.savedPoint =
        LLVM::CallOp::create(builder, loc, rangePointFunc, ValueRange{})
            .getResult();

    for (int64_t i = 0; i < N; ++i) {
        auto idx = LLVM::ConstantOp::create(builder, loc, i64Ty, i);
        auto slot = LLVM::GEPOp::create(builder, loc, ptrTy, i64Ty,
                                                 frame.basePtr, ValueRange{idx});
        // A bare `ptrtoint`, not a call to the slot-crossing barrier
        // `__eco_hptr_to_slot`: `rewriteUsesViaShadowSlot` recognises this use
        // of the parameter by its form and leaves it alone.
        auto hp = LLVM::PtrToIntOp::create(builder, loc, i64Ty, gcArgs[i]);
        LLVM::StoreOp::create(builder, loc, hp, slot);
        frame.slotForArg[gcArgs[i]] = slot;
    }

    // Every slot holds a heap word, so every slot is a root.
    SmallVector<bool> allBoxed(static_cast<size_t>(N), true);
    emitChunkedRootPush(builder, loc, runtime, frame.basePtr, allBoxed);

    return frame;
}

Value eco::detail::loadValueFromShadowSlot(
    const ShadowRootFrame &frame,
    BlockArgument arg,
    OpBuilder &builder,
    Location loc) {

    auto it = frame.slotForArg.find(arg);
    assert(it != frame.slotForArg.end() && "arg not in shadow root frame");
    Value slot = it->second;

    auto i64Ty = IntegerType::get(builder.getContext(), 64);
    auto hptrTy = LLVM::LLVMPointerType::get(builder.getContext(), /*addressSpace=*/1);

    Value hp = LLVM::LoadOp::create(builder, loc, i64Ty, slot);
    Value v = LLVM::IntToPtrOp::create(builder, loc, hptrTy, hp);
    return v;
}

void eco::detail::rewriteUsesViaShadowSlot(
    const ShadowRootFrame &frame,
    BlockArgument arg,
    OpBuilder &builder) {

    // Collected first, because setting a use takes it off the list being walked.
    SmallVector<OpOperand*> uses;
    for (auto &use : arg.getUses())
        uses.push_back(&use);

    for (auto *use : uses) {
        Operation *user = use->getOwner();
        // This branch does nothing: a store of `arg` itself is rewritten
        // like any other use.
        if (auto storeOp = dyn_cast<LLVM::StoreOp>(user)) {
            if (storeOp.getValue() == arg) {
            }
        }
        // The prologue's own `ptrtoint` must keep using the parameter, because
        // the slot is not filled until the store it feeds.
        if (auto ptiOp = dyn_cast<LLVM::PtrToIntOp>(user)) {
            if (ptiOp.getResult().hasOneUse()) {
                auto &singleUse = *ptiOp.getResult().getUses().begin();
                if (isa<LLVM::StoreOp>(singleUse.getOwner()))
                    continue;
            }
        }

        builder.setInsertionPoint(user);
        Value reloaded = loadValueFromShadowSlot(frame, arg, builder, user->getLoc());
        use->set(reloaded);
    }
}

void eco::detail::emitShadowRootEpilogues(
    const ShadowRootFrame &frame,
    LLVM::LLVMFuncOp func,
    OpBuilder &builder,
    const EcoRuntime &runtime) {

    auto restoreFunc = runtime.getOrCreateGcRestoreStackRangePoint(builder);

    func.walk([&](LLVM::ReturnOp retOp) {
        builder.setInsertionPoint(retOp);
        LLVM::CallOp::create(builder, retOp.getLoc(), restoreFunc,
                                     ValueRange{frame.savedPoint});
    });
}

//===----------------------------------------------------------------------===//
// Pattern Population
//===----------------------------------------------------------------------===//

void eco::detail::populateEcoFuncPatterns(
    EcoTypeConverter &typeConverter,
    RewritePatternSet &patterns,
    const EcoRuntime &runtime) {

    auto *ctx = patterns.getContext();
    patterns.add<KernelFuncOpLowering>(typeConverter, ctx, runtime, /*benefit=*/10);
    patterns.add<SretFuncOpLowering>(typeConverter, ctx, /*benefit=*/10);
}
