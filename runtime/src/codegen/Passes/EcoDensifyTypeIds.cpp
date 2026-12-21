//===- EcoDensifyTypeIds.cpp - Stable type keys to type-table indices -----===//
//
// The `eco-densify-type-ids` module pass: `eco::densifyTypeIds` (dialect/EcoTypeKeys.h) as the first pass of every
// native pipeline (`eco::buildEcoToEcoPipeline`), before any canonicalization or CSE could fold a constant marked
// `eco.type_key` together with an unmarked one. A no-op on a module whose type table has no `type_keys`.
//
// The `eco-type-descs-to-table` module pass: `eco::lowerTypeDescsToTable` (the same header), which turns a module's
// `eco.type_desc` ops into the equivalent `eco.type_table` with compile-time ranks (CGEN_109). It runs just before
// densification, under the --type-descs=table fallback only (CGEN_110). A no-op on a module without descriptors.
//
//===----------------------------------------------------------------------===//

#include "mlir/IR/BuiltinOps.h"
#include "mlir/Pass/Pass.h"

#include "../Passes.h"
#include "../dialect/EcoTypeKeys.h"

using namespace mlir;

namespace {

/**
 * The `eco-densify-type-ids` module pass, whose contract is on `eco::createEcoDensifyTypeIdsPass` in `Passes.h`.
 */
struct EcoDensifyTypeIdsPass : public PassWrapper<EcoDensifyTypeIdsPass, OperationPass<ModuleOp>> {
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(EcoDensifyTypeIdsPass)

    StringRef getArgument() const override { return "eco-densify-type-ids"; }

    StringRef getDescription() const override {
        return "Rewrite stable type keys outside eco.type_table to type-table indices";
    }

    void runOnOperation() override {
        if (failed(eco::densifyTypeIds(getOperation())))
            signalPassFailure();
    }
};

/**
 * The `eco-type-descs-to-table` module pass, whose contract is on `eco::createEcoTypeDescsToTablePass` in
 * `Passes.h`.
 */
struct EcoTypeDescsToTablePass : public PassWrapper<EcoTypeDescsToTablePass, OperationPass<ModuleOp>> {
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(EcoTypeDescsToTablePass)

    StringRef getArgument() const override { return "eco-type-descs-to-table"; }

    StringRef getDescription() const override {
        return "Replace eco.type_desc ops by the equivalent eco.type_table, and their uses by ranks";
    }

    void runOnOperation() override {
        if (failed(eco::lowerTypeDescsToTable(getOperation())))
            signalPassFailure();
    }
};

} // namespace

std::unique_ptr<Pass> eco::createEcoDensifyTypeIdsPass() { return std::make_unique<EcoDensifyTypeIdsPass>(); }

std::unique_ptr<Pass> eco::createEcoTypeDescsToTablePass() { return std::make_unique<EcoTypeDescsToTablePass>(); }
