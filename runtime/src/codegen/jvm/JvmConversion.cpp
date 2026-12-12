//===- JvmConversion.cpp - the eco -> jvm conversion pass -------------------===//
//
// See JvmConversion.h.
//
//===----------------------------------------------------------------------===//

#include "JvmConversion.h"

#include "JvmSsaBuilder.h"
#include "dialect/JvmDialect.h"

#include "mlir/IR/BuiltinOps.h"

namespace eco::jvm {

namespace {

class EcoToJvmPass : public mlir::PassWrapper<EcoToJvmPass, mlir::OperationPass<mlir::ModuleOp>> {
public:
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(EcoToJvmPass)

    EcoToJvmPass(const ConvertOptions &opts, ConversionResult *result, std::function<void(mlir::Operation *)> on_class)
        : opts(opts), result(result), on_class(std::move(on_class)) {}

    llvm::StringRef getArgument() const override { return "convert-eco-to-jvm"; }
    llvm::StringRef getDescription() const override {
        return "Lower an eco module to jvm.class ops with SSA-form methods";
    }
    void getDependentDialects(mlir::DialectRegistry &registry) const override {
        registry.insert<ir::JvmDialect>();
    }

    void runOnOperation() override {
        mlir::ModuleOp module = getOperation();
        // The eco ops lowered so far stay in the module while the classes are appended after them.
        std::vector<mlir::Operation *> eco_ops;
        for (mlir::Operation &op : module.getBody()->getOperations()) {
            eco_ops.push_back(&op);
        }
        std::unique_ptr<ModuleBuilder> builder = makeSsaModuleBuilder(module, on_class);
        if (!convertModule(module, opts, *builder, result->program, result->errors)) {
            if (result->errors.empty()) {
                result->errors.push_back("the conversion failed");
            }
            signalPassFailure();
            return;
        }
        for (mlir::Operation *op : eco_ops) {
            op->dropAllReferences();
        }
        for (mlir::Operation *op : eco_ops) {
            op->erase();
        }
        // When the classes were handed off as they were finished, the module ends empty and names
        // no main class (the verifier requires it to be a class of the module).
        if (!on_class) {
            module->setAttr("jvm.main_class", mlir::StringAttr::get(module.getContext(), opts.main_class));
        }
    }

private:
    ConvertOptions opts;     // Main class and partition.
    ConversionResult *result; // Receives the symbol map, warnings and errors.
    std::function<void(mlir::Operation *)> on_class; // Called with each complete class.
};

} // namespace

std::unique_ptr<mlir::Pass> createEcoToJvmPass(const ConvertOptions &opts, ConversionResult *result,
                                               std::function<void(mlir::Operation *)> on_class) {
    return std::make_unique<EcoToJvmPass>(opts, result, std::move(on_class));
}

} // namespace eco::jvm
