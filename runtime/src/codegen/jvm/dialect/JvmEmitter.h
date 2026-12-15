//===- JvmEmitter.h - stack-form `jvm` classes to class files ---------------===//
//
// The emitter (plans/jvm-phase3-00-master.md F2). It takes a verified jvm.class
// whose methods are in stack form and writes the class file through ClassWriter
// and CodeBuilder: the class header, then each member in order (jvm.field ->
// ClassWriter::addField; jvm.method -> one CodeBuilder over the method, ONE
// BUILDER CALL PER OP in block order, then ClassWriter::addMethod).
//
// It decides encoding and nothing else; every such decision is CodeBuilder's:
// short, normal and wide local forms; iconst/bipush/sipush/ldc/ldc_w; the lconst
// 16-bit idiom; dup/dup2 and pop/pop2 by category; constant-pool indices; branch
// relaxation (goto_w, an inverted conditional over goto_w); switch padding;
// stack-map frames, the lead nop and max_stack/max_locals; and the prologue
// that default-initialises every non-parameter local of the `locals` table.
// jvm.fallthrough encodes to nothing. Which instructions exist, in which order,
// and which local each load and store names, is the IR's.
//
// Because member order is class-file order and ops are replayed in order, the
// constant pool's insertion order follows the IR (ClassWriter's constructor, the
// SourceFile and interfaces, then each member as it is emitted).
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

/**
 * One emitted method, for statistics and the symbol map.
 */
struct EmittedMethod {
    std::string name;       // Method name.
    std::string descriptor; // Method descriptor.
    u32 code_length = 0;    // Bytes of bytecode (0 for an abstract or native method).
};

/**
 * One emitted class file.
 */
struct EmittedClass {
    std::string name;                   // Internal name ("eco/program/P0").
    std::vector<u8> bytes;              // The class file.
    std::vector<EmittedMethod> methods; // Its methods in order.
};

// Emits one class. Precondition: the module verifies. An SSA-form method, or an error that
// CodeBuilder or ClassWriter reports (a constant-pool overflow, a method over 65,535 bytes, a
// stack-map limit), is returned as an Error whose message names the class and method, with
// CodeBuilder's text unchanged (so "constant pool overflow" can be recognised).
Result<EmittedClass> emitClass(ClassOp cls);

// The bytecode length of one stack-form method, never less than its length in its class: the method is
// emitted alone into a scratch class `class_name` whose constant pool already holds 256 entries, so every
// constant load is the ldc_w (or ldc2_w) the real class may need. An Error when it cannot be emitted (over
// 65,535 bytes, say). For the template-outlining budget (JVM_CGEN_014, EcoToJvmModule.cpp).
Result<u32> methodCodeLength(MethodOp m, llvm::StringRef class_name);

// Emits every jvm.class of `module` in module order and hands each to `sink`, which may move from
// it; the sink returns false to stop. Errors are appended to `errors`, one per failing class, and
// emission continues with the next class. With `erase_emitted`, each class op is erased once
// emitted, so a large module streams (the IR of an emitted class is freed). Returns true when
// every class was emitted and the sink never stopped.
bool emitModule(mlir::ModuleOp module, llvm::function_ref<bool(EmittedClass &&)> sink,
                std::vector<std::string> &errors, bool erase_emitted = false);

} // namespace eco::jvm::ir

#endif // ECO_JVM_DIALECT_JVMEMITTER_H
