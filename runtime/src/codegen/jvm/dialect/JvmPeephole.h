//===- JvmPeephole.h - jvm-peephole: local simplifications on SSA form ------===//
//
// Where two operations meet through a `java/lang/Object`, a number must become
// an object, so generated code can box an Int for one operation and unbox it
// for the next. This component removes such boxes, and a few other ops that do
// nothing, from the methods of the `jvm` dialect.
//
// To box a value is to call `boxInt`, `boxFloat`, `boxChar` or `boxBool` of
// `eco/runtime/Rt`, which returns an object that stands for a raw long, double
// or int. The `unbox` method of the same kind gives the raw value back. For a
// Bool that holds only if the int is 0 or 1, which this component assumes.
//
// The first step deals with boxes passed to or returned by kernels, the static
// Java methods that implement Elm's kernel functions. A kernel method `m` that
// takes or returns `Object` may have twins: methods of the same class that do
// the same work with some of those positions raw. A twin is named
// `m$<P>_<R>`, with a letter for each parameter and one for the result, so
// `foldl$OJO_J` takes its second argument and returns its result as a long.
// `KernelTwinTable` lists the twins. Without a table this step is left out.
//
// A call is changed to a twin if every position in which the two differ can be
// raw:
//
//   * an argument, if it is a box of the twin's kind, whose content is then
//     passed instead. A box with other uses stays for them;
//   * the result, if its only use is an unboxing to the twin's kind, by `Rt` or
//     by `resultJ`, `resultD` or `resultC` of `eco/runtime/Closure`. The
//     unboxing goes;
//   * an argument, if it is the result of another kernel call, has no other use
//     and that call has a fitting twin that returns the kind. The two calls form
//     a chain and are changed together, with the value raw between them. The
//     nested `JsArray.foldl` calls of an `Array.foldl` are an example. A chain is
//     followed only a few calls back, and a longer one may stay as it is.
//
// If several twins fit, the one with the most changed positions is taken, and
// among equals the first by name. The result is right only if a twin, given the
// contents of the boxes, has the effects of the original and returns the same
// result, or, where its result is raw and the original's is a box, what
// unboxing that box would give. A twin is not asked to fail as the unboxing
// would on a value of another kind: the types of the Elm program are relied on
// to rule that out. A call to a class found in the module, or to one whose name
// starts with `eco/program/`, is never changed.
//
// The later steps need no table:
//
//   * an unboxing of a box of the same kind is replaced by the raw value that was
//     boxed;
//   * a `jvm.checkcast` to its operand's own type or to `java/lang/Object` is
//     replaced by its operand;
//   * an op other than a terminator whose results are unused is erased if the
//     dialect declares it `Pure`, which means that it can neither throw nor touch
//     memory. A box, an unboxing of a box of the same kind and the casts above
//     are erased as well. Any other call stays, since it may have effects.
//
// Erasing an op can leave a block argument that nothing reads. The argument
// stays, and so do the operands that are passed to it.
//
// All of this is for methods in SSA form, so it must run before jvm-stackify.
// That does not make every result fit for it: `stackifyMethod` does not handle
// every method with an unread block argument, as its comment says.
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

/// What `peepholeMethod` changed in one method.
struct PeepholeCounts {
    unsigned twins = 0;      ///< Kernel calls changed to a twin, each call of a chain counted.
    unsigned box_unbox = 0;  ///< Unboxings replaced by the raw value. Those removed with a twin are not counted.
    unsigned checkcasts = 0; ///< Casts replaced by their operand.
    unsigned dead = 0;       ///< Unused ops erased, including the unboxings and casts counted above.
};

/// The twins of each kernel method. A method is identified by its owner (the internal name of its class), its name and
/// its descriptor.
///
/// A new table is empty, and `parse` fills it. Several threads may read a table at once, but not while `parse` runs. A
/// table that has been moved from must not be used, except to assign to it or destroy it.
///
/// The letters of a twin stand for the types in its descriptor: `O` for `java/lang/Object`, `J` for a long, `D` for a
/// double and `C` for an int, which is how a Char is held. `?` is any other type, and `V` a method without a result.
class KernelTwinTable {
public:
    /// One twin of a kernel method. Its class is that of the method.
    struct Twin {
        std::string name;       ///< The whole method name, such as `foldl$OJO_J`.
        std::string descriptor;
        std::string letters;    ///< One letter for each parameter.
        char result = 'O';      ///< The letter of the result.
    };

    /// Adds the twins that `text` lists to the table. Each line has five fields separated by tabs: the owner, name and
    /// descriptor of a kernel method, then the name and descriptor of its twin. Empty lines and lines that start with
    /// `#` are skipped.
    ///
    /// Returns false at the first line that has another number of fields or whose twin does not fit, and sets `err` to
    /// a message with the line's number. `err` is left unchanged on success. A twin fits if its name is the method's
    /// name, `$`, the letters of its own parameters, `_` and the letter of its own result, and if these letters are
    /// those of the method, except that an `O` may be a `J`, `D` or `C` instead. The types behind two `?` are not
    /// compared. After a failure the table holds the lines before the bad one, perhaps out of order, and must not be
    /// used.
    bool parse(llvm::StringRef text, std::string &err);
    /// Returns the twins of a kernel method, sorted by name, or null if the table has none for it. The pointer is valid
    /// until `parse` is next called or the table is assigned to or destroyed.
    const std::vector<Twin> *lookup(llvm::StringRef owner, llvm::StringRef name, llvm::StringRef descriptor) const;
    /// Returns the number of twins in the table. A kernel method with three twins counts as three.
    size_t size() const { return count; }

private:
    std::map<std::string, std::vector<Twin>> rows; // By owner, name and descriptor, joined with tabs.
    size_t count = 0;
};

/// Simplifies one method in SSA form, as the file comment describes, and returns what was changed. A method in stack
/// form or without a body is left alone.
///
/// `twins` may be null, and then no call is changed to a twin. It is used only during the call. Different methods may
/// be simplified at the same time, with the same table, if the MLIR context has multithreading enabled.
PeepholeCounts peepholeMethod(MethodOp method, const KernelTwinTable *twins = nullptr);

/// Creates the pass `jvm-peephole`, which applies `peepholeMethod` to every method inside the op it runs on.
///
/// On a `builtin.module` the methods are simplified in parallel if the context allows threads. On any other op, such as
/// one `jvm.class`, they are simplified one after another on the calling thread. `twins` may be null, as for
/// `peepholeMethod`. The table must not be changed while the pass runs.
std::unique_ptr<mlir::Pass> createJvmPeepholePass(std::shared_ptr<const KernelTwinTable> twins = nullptr);

} // namespace eco::jvm::ir

#endif // ECO_JVM_DIALECT_JVMPEEPHOLE_H
