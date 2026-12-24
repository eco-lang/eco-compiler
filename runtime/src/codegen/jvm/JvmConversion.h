//===- JvmConversion.h - the eco -> jvm conversion pass ---------------------===//
//
// MLIR runs the steps of a compilation as passes. This component makes the
// conversion of a program from the `eco` dialect to Java classes one of them, the
// module pass `convert-eco-to-jvm`.
//
// `convertModule` (EcoToJvmModule.h) does the conversion itself, and says what the
// module may contain. It only adds to the module: each class becomes a `jvm.class`
// op whose methods are in SSA form, after the `eco` program. Some ops in the
// methods carry marks, explained in EcoToJvmFunction.h, that tell the later pass
// `jvm-stackify` which values it may compute where they are used. When the
// conversion has succeeded, the pass erases the `eco` program from the module.
//
// There are two ways to receive the classes. They can stay in the module, whose
// attribute `jvm.main_class` then names the class the program starts in. Or a
// callback can take each class out of the module when it is finished, so that
// the classes need not all be in memory at once. The attribute must name a class
// that is in the module, so with a callback it is not set.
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

/// What one run of the pass reports besides the classes.
struct ConversionResult {
    ConvertedProgram program;
    /// Why the conversion failed. A failed conversion adds at least one message. Messages already there stay.
    std::vector<std::string> errors;
};

/// Creates the pass `convert-eco-to-jvm`, which converts a module as `opts` says.
///
/// `result` must not be null and must outlive the pass. A run replaces `result->program` and adds any errors to
/// `result->errors`. If the conversion fails, the pass fails. The module then still holds the `eco` program, and any
/// classes that were started and that `on_class` has neither taken out nor erased, some of which may be incomplete.
///
/// `on_class`, if not empty, is called with each `jvm.class` op when the class is finished, on the thread that runs
/// the pass. The op is then still in the module, and `on_class` may take it out, and so become its owner, or erase
/// it. It must not change the rest of the module. What it refers to must last until the pass has run. Calls may come
/// before an error is found, and after an error a class may be handed over without some of its methods, so the
/// classes make up the program only if the pass succeeds. If `on_class` is empty, a successful run sets the module's
/// attribute `jvm.main_class` to `opts.main_class`. Otherwise it does not.
std::unique_ptr<mlir::Pass> createEcoToJvmPass(const ConvertOptions &opts, ConversionResult *result,
                                               std::function<void(mlir::Operation *)> on_class = {});

} // namespace eco::jvm

#endif // ECO_JVM_JVMCONVERSION_H
