//===- EcoBoxedStoreVerify.cpp - Boxed-slot direct-store stale-HPointer barrier ===//
//
// This pass is a debugging aid. It is there so that a stale pointer into the nursery, the part of the heap where most
// new objects are allocated, can be caught at the compiled store that writes it into a heap object, and not at some
// later read of that object. `createEcoBoxedStoreVerifyPass` in Passes.h says what a stale value is, in which builds
// the check is active and which stores it covers.
//
// The lowerings know which of their stores write a boxed value, that is, a 64-bit word that is a reference to a heap
// object or an embedded constant. In the LLVM dialect such a store looks like the store of any other i64, so the pass
// finds it by the unit attribute `eco.boxed_slot`, which some lowerings put on their stores. A boxed store without
// the tag is not checked. The pass leaves the tags in place.
//
// The check itself is the runtime function `eco_validate_nursery_hptr_bits`. Each call of it is inserted just before
// its store, in the same function and with the store's location, so that when a check fails, the call stack leads to
// the function that wrote the pointer.
//
//===----------------------------------------------------------------------===//

#include "../Passes.h"

#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/Builders.h"
#include "mlir/Pass/Pass.h"

using namespace mlir;

namespace {

/// The module pass that `createEcoBoxedStoreVerifyPass` returns.
struct EcoBoxedStoreVerifyPass
    : public PassWrapper<EcoBoxedStoreVerifyPass, OperationPass<ModuleOp>> {

    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(EcoBoxedStoreVerifyPass)

    StringRef getArgument() const override {
        return "eco-boxed-store-verify";
    }
    StringRef getDescription() const override {
        return "Insert eco_validate_nursery_hptr_bits before LLVM StoreOps "
               "marked with eco.boxed_slot (debug-only barrier on direct "
               "compiled-Elm boxed-slot stores)";
    }

    /// Inserts the calls. A module with a tagged store also gets a declaration of the validator, as `void(i64)`, if it
    /// has none.
    void runOnOperation() override {
#ifndef ECO_LOWERING_VALIDATION
        return;
#else
        ModuleOp module = getOperation();
        MLIRContext *ctx = module.getContext();
        auto i64Ty = IntegerType::get(ctx, 64);
        auto voidTy = LLVM::LLVMVoidType::get(ctx);
        StringRef fnName = "eco_validate_nursery_hptr_bits";

        // Collected first, because inserting calls during the walk would edit the IR being walked.
        SmallVector<LLVM::StoreOp> targets;
        module.walk([&](LLVM::StoreOp store) {
            if (store->hasAttr("eco.boxed_slot"))
                targets.push_back(store);
        });

        if (targets.empty())
            return;

        auto validatorFn = module.lookupSymbol<LLVM::LLVMFuncOp>(fnName);
        if (!validatorFn) {
            OpBuilder builder(module.getBodyRegion());
            builder.setInsertionPointToStart(module.getBody());
            auto fnTy = LLVM::LLVMFunctionType::get(voidTy, {i64Ty});
            validatorFn = LLVM::LLVMFuncOp::create(builder,
                module.getLoc(), fnName, fnTy);
        }

        for (auto store : targets) {
            Value value = store.getValue();
            // The lowerings put the tag only on stores of the i64 that `heapStoreValueToI64` returns. A store of
            // another type would be tagged by mistake, and is skipped without an error.
            if (!value.getType().isInteger(64))
                continue;

            OpBuilder builder(store);
            LLVM::CallOp::create(builder, store.getLoc(), validatorFn,
                                         ValueRange{value});
        }
#endif
    }
};

} // namespace

std::unique_ptr<Pass> eco::createEcoBoxedStoreVerifyPass() {
    return std::make_unique<EcoBoxedStoreVerifyPass>();
}
