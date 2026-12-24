//===- JvmEmitter.h - stack-form `jvm` classes to class files ---------------===//
//
// The `jvm` dialect describes class files as MLIR, and this component writes them
// out: it turns a `jvm.class` op into the bytes of one class file.
//
// Its input is in stack form. There an op's operands are the top of the JVM's
// operand stack, the blocks are in the order of the code, and every local
// variable is an entry in the `locals` table of its method. The class file has
// all fields before all methods, and the members of each kind are in the order
// they have in the IR. A method body is replayed into a `CodeBuilder`
// (CodeBuilder.h), block by block, and each op becomes one call of that builder.
// The one exception is `jvm.fallthrough`, which produces nothing. That is right
// because the verifier requires its target to be the next block. For the same
// reason only the taken target of a conditional branch is passed to the builder.
//
// The IR therefore decides which operations there are, in which order, and which
// local each load and store names. What is left is encoding, and nearly all of it
// is done by `CodeBuilder`: the short, normal and wide forms of an instruction,
// the one or two instructions that push a given constant, the four that replace
// an iinc whose constant does not fit in 16 bits, indices into the constant pool,
// the long forms of branches that jump too far, the padding of switches, the
// stack-map frames, the sizes of the stack and of the locals, and the code at the
// start of a method that gives each local other than the receiver and the
// parameters a zero or null. The emitter itself chooses dup2 for `jvm.dup`, and
// pop2 for `jvm.pop`, when the operand is a long or a double, which take two
// stack slots. Constants get their pool indices as the class is written, so those
// too follow the order of the IR.
//
// The functions rely on the rules that the dialect's verifier checks, so the IR
// must have passed verification. What the verifier does not cover, such as the
// size limits of the class-file format, is reported by `CodeBuilder` or
// `ClassWriter` where they detect it, and returned as an `Error`.
//
// No state is kept between calls. Different classes of one MLIR context may be
// emitted on different threads at the same time, provided that multithreading is
// enabled in the context and nothing changes those classes meanwhile.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JVM_DIALECT_JVMEMITTER_H
#define ECO_JVM_DIALECT_JVMEMITTER_H

#include "ClassFile.h"
#include "JvmDialect.h"

#include "llvm/ADT/STLFunctionalExtras.h"

#include <string>
#include <vector>

namespace eco::jvm::ir {

/// The name and size of one method of an emitted class.
struct EmittedMethod {
    std::string name;
    std::string descriptor;
    u32 code_length = 0;    ///< Bytes of bytecode. 0 for an abstract or native method.
};

/// One class file, with a summary of its methods.
struct EmittedClass {
    std::string name;                   ///< The internal name, with slashes for dots, such as `eco/program/P0`.
    std::vector<u8> bytes;              ///< The whole class file.
    std::vector<EmittedMethod> methods; ///< Every method, in the order of the file.
};

/// Returns the class file of `cls`, which is not changed. `cls` must have passed verification. It need not be in a
/// module.
///
/// Fails if a method with a body is in SSA form, or if `ClassWriter` or `CodeBuilder` reports an error, such as a full
/// constant pool or a method of more than 65,535 bytes. Only the first error is returned. Its message names the class,
/// and also the method if the error arose while a method was being built. The text those two components gave is
/// contained in it unchanged, so a caller can search for a phrase such as "constant pool overflow". An error noticed at
/// an op is followed by ` [at <location>]`, with the op's MLIR location.
Result<EmittedClass> emitClass(ClassOp cls);

/// Returns an estimate, normally an upper bound, of how many bytes of bytecode `m` takes in its class.
///
/// `m` must have passed verification as a member of its class, must be in stack form and must have a body. The function
/// does not check this in full. `m` need not be in a class now. `class_name` should be the internal name of its class:
/// error messages use it, and a constructor that stores into a field of the object it is constructing before it calls
/// another constructor is refused under any other.
///
/// The load of a pool constant other than a long or a double is one byte longer (ldc_w instead of ldc) when the
/// constant's index in the constant pool is above 255, and the index is not known before the class is written. So `m`
/// is built in a scratch class that extends `java/lang/Object` and whose pool already has more than 255 entries, which
/// gives such constants the long form. Only the `Class` constants of `class_name` and `java/lang/Object` still get the
/// short one.
///
/// The real method can still be a little longer. If the real class has another superclass, a load of the `Class` object
/// of `java/lang/Object` can take a byte more. In a method of more than 32,767 bytes, a branch may also need its long
/// form only in the real class, where shorter loads move the code.
///
/// Fails if the method cannot be built, for example because it is longer than 65,535 bytes in the scratch class.
Result<u32> methodCodeLength(MethodOp m, llvm::StringRef class_name);

/// Emits the `jvm.class` ops at the top level of `module`, in order, and passes each result to `sink`. The classes must
/// have passed verification.
///
/// `sink` is called on the calling thread, before the next class is emitted. It may move from its argument, which is
/// destroyed after the call. It returns whether to go on; after false, no further class is emitted.
///
/// A class that fails is not passed to `sink`. The message of its error, as `emitClass` gives it, is appended to
/// `errors`, and emission goes on with the next class. If `sink` stops the emission, nothing is appended for that.
///
/// If `erase_emitted` is true, each class op is erased from `module` once it has been tried, whether it succeeded or
/// not, and before `sink` is called. This frees the IR of a large module step by step.
///
/// Returns true if every class was emitted and `sink` never returned false.
bool emitModule(mlir::ModuleOp module, llvm::function_ref<bool(EmittedClass &&)> sink,
                std::vector<std::string> &errors, bool erase_emitted = false);

} // namespace eco::jvm::ir

#endif // ECO_JVM_DIALECT_JVMEMITTER_H
