//===- JvmPeephole.h - jvm-peephole: local simplifications on SSA form ------===//
//
// `jvm-peephole` (plans/jvm-phase3-06-switch-over.md item 3), per SSA-form
// method, in parallel; run before jvm-stackify:
//
//   * box/unbox cancellation: Rt.unboxInt(Rt.boxInt(x)) is x (also Float,
//     Char, Bool), so a value boxed for a seam and unboxed again does not
//     allocate;
//   * redundant checkcast: a checkcast to the operand's own type, or to
//     java/lang/Object, is its operand;
//   * dead pure ops: an op without uses that cannot throw or touch memory (ODS
//     Pure), an unused Rt.box* call (an allocation nobody sees) and an unused
//     unbox of its matching box (which cannot throw) go.
//
//   * kernel twins (design_docs/jvm-backend/closures-and-calls.md §14.5; phase 4 G11),
//     when a twin table is given: an invokestatic of a kernel method whose
//     Object argument is an Rt.boxInt/boxFloat/boxChar used only there, or
//     whose Object result is used only by an Rt.unboxInt/unboxFloat/unboxChar
//     (or Closure.resultJ/D/C) of one kind, calls the twin of the table whose
//     changed positions are all so cancellable (most changed positions first,
//     then twin name), with the raw values; the boxes die, the unbox goes; an
//     argument that is the result of another such call with a twin returning
//     its kind is cancellable too (a chain: Array.foldl's two JsArray folds). A
//     box is pure and used only by the call, so dropping it moves nothing
//     observable; the twin equals unbox(original) wherever the unbox would
//     accept the original's result (the only inputs the twin is asked about,
//     the compiler's types make the other case unreachable). A twin is never
//     selected for an owner defined in the module (kernels are external).
//
// Each rewrite keeps every use typed as before or more precisely (a narrower
// reference stays assignable where the wider one was accepted).
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JVM_DIALECT_JVMPEEPHOLE_H
#define ECO_JVM_DIALECT_JVMPEEPHOLE_H

#include "JvmDialect.h"

#include "mlir/Pass/Pass.h"

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace eco::jvm::ir {

/**
 * What one run of the peepholes did, for reports and tests.
 */
struct PeepholeCounts {
    unsigned twins = 0;      // Kernel calls retargeted to a twin.
    unsigned box_unbox = 0;  // Unbox-of-box pairs cancelled.
    unsigned checkcasts = 0; // Redundant checkcasts removed.
    unsigned dead = 0;       // Dead ops erased.
};

/**
 * The kernel twin table (closures-and-calls.md §14.4): for each kernel method (owner, name, descriptor), its
 * twins (name `m$<P>_<R>`, descriptor).
 */
class KernelTwinTable {
public:
    struct Twin {
        std::string name;       // m$<P>_<R>.
        std::string descriptor; // Its descriptor.
        std::string letters;    // <P> (one letter per parameter).
        char result = 'O';      // <R>.
    };

    // Parses the TSV text (`#` comment lines; owner, name, descriptor, twin name, twin descriptor).
    // Returns false with `err` naming the line on a malformed row.
    bool parse(llvm::StringRef text, std::string &err);
    // The twins of (owner, name, descriptor), sorted by twin name, or nullptr.
    const std::vector<Twin> *lookup(llvm::StringRef owner, llvm::StringRef name, llvm::StringRef descriptor) const;
    size_t size() const { return count; }

private:
    std::map<std::string, std::vector<Twin>> rows; // owner \t name \t descriptor -> twins.
    size_t count = 0;
};

// Simplifies one SSA-form method (a stack-form or abstract method is left alone); retargets kernel
// calls to their twins when `twins` is given.
PeepholeCounts peepholeMethod(MethodOp method, const KernelTwinTable *twins = nullptr);

// `jvm-peephole`: every SSA-form method under the op it runs on: on a module in parallel (methods are
// isolated), on one jvm.class in order (the driver runs one task per class). `twins` (optional, shared
// by every run) enables the kernel-twin rewrite.
std::unique_ptr<mlir::Pass> createJvmPeepholePass(std::shared_ptr<const KernelTwinTable> twins = nullptr);

} // namespace eco::jvm::ir

#endif // ECO_JVM_DIALECT_JVMPEEPHOLE_H
