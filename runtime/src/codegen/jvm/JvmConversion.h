//===- JvmConversion.h - the eco -> jvm conversion pass ---------------------===//
//
// `convert-eco-to-jvm` (plans/jvm-phase3-05-conversion.md): a module pass that
// turns an eco-dialect module (func.func, eco.global, eco.type_table) into a
// module of jvm.class ops whose methods are in SSA form. It builds the symbol
// map (JvmSymbols.h), creates the classes, fields and methods in their final
// order (EcoToJvmModule.h), and converts each function through the per-op
// conversions (EcoToJvmFunction.h) into the SSA builder (JvmSsaBuilder.h). Then
// it erases the eco ops and sets jvm.main_class.
//
// The SSA form defines each eco value once, where its op stands; constants and
// a wide function's argument reads carry `jvm.remat`, projections used once in
// their eco block `jvm.sink`, for jvm-stackify (dialect/JvmStackify.h).
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JVM_JVMCONVERSION_H
#define ECO_JVM_JVMCONVERSION_H

#include "EcoToJvmModule.h"

#include "mlir/Pass/Pass.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace eco::jvm {

/**
 * What the conversion reports besides the module.
 */
struct ConversionResult {
    ConvertedProgram program;        // The symbol map and the warnings.
    std::vector<std::string> errors; // Why it failed.
};

// The pass. `result` (owned by the caller, outliving the pass) receives the symbol map, the
// warnings and any errors. `on_class`, when given, is called with each class as soon as it is
// complete; it may take it out of the module (the streaming pipeline of EcoJvmDriver.cpp).
std::unique_ptr<mlir::Pass> createEcoToJvmPass(const ConvertOptions &opts, ConversionResult *result,
                                               std::function<void(mlir::Operation *)> on_class = {});

} // namespace eco::jvm

#endif // ECO_JVM_JVMCONVERSION_H
