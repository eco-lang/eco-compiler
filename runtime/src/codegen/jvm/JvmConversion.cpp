//===- JvmConversion.cpp - the eco -> jvm conversion pass -------------------===//

#include "JvmConversion.h"

#include "JvmSsaBuilder.h"
#include "dialect/JvmDialect.h"

#include "mlir/IR/BuiltinOps.h"

namespace eco::jvm {

namespace {

/// The pass that `createEcoToJvmPass` returns. It refers to a `ConversionResult` that it does not own and that must
/// outlive it.
class EcoToJvmPass : public mlir::PassWrapper<EcoToJvmPass, mlir::OperationPass<mlir::ModuleOp>> {
public:
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(EcoToJvmPass)

    /// Creates a pass that converts as `opts` says and reports to `result`, which must not be null. `on_class` may be
    /// empty.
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
        // The conversion reads these ops until it ends and appends the classes to the same block, so the ops to erase
        // are noted before it starts.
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
        // The verifier requires `jvm.main_class` to name a class of the module, and `on_class` may have taken that
        // class out.
        if (!on_class) {
            module->setAttr("jvm.main_class", mlir::StringAttr::get(module.getContext(), opts.main_class));
        }
    }

private:
    ConvertOptions opts;
    ConversionResult *result; ///< Receives the report. Not null, not owned, and must outlive the pass.
    std::function<void(mlir::Operation *)> on_class; ///< Called with each finished class. May be empty.
};

} // namespace

std::unique_ptr<mlir::Pass> createEcoToJvmPass(const ConvertOptions &opts, ConversionResult *result,
                                               std::function<void(mlir::Operation *)> on_class) {
    return std::make_unique<EcoToJvmPass>(opts, result, std::move(on_class));
}

} // namespace eco::jvm
