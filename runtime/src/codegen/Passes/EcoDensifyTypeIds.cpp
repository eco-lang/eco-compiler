//===- EcoDensifyTypeIds.cpp - Stable type names to table indices ------===//
//
// The front end can name an Elm type in a form that does not depend on the rest of the program. The functions in
// `dialect/EcoTypeKeys.h` replace such names by indices into the module's table of types, and this file makes each of
// them available as a pass, so that a pass manager can run it. One pass uses the table that the module has. The other
// is for a module that describes its types in `eco.type_desc` ops instead, and builds the table from them.
//
// The passes add nothing of their own. `dialect/EcoTypeKeys.h` and the factories in `Passes.h` describe what is
// rewritten, when that fails, and which passes must run later.
//
//===----------------------------------------------------------------------===//

#include "mlir/IR/BuiltinOps.h"
#include "mlir/Pass/Pass.h"

#include "../Passes.h"
#include "../dialect/EcoTypeKeys.h"

using namespace mlir;

namespace {

/// The pass made by `eco::createEcoDensifyTypeIdsPass`.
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

/// The pass made by `eco::createEcoTypeDescsToTablePass`.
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
