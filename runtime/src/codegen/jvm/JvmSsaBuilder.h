//===- JvmSsaBuilder.h - the eco -> jvm conversion's SSA builders -----------===//
//
// The eco -> jvm conversion (EcoToJvmModule.cpp, EcoToJvmFunction.cpp,
// EcoToJvm*.cpp) writes classes through ClassBuilder and method bodies through
// MethodBuilder: the subset of ClassWriter's and CodeBuilder's API that the
// per-op conversions use, with the same meaning, so each conversion reads as
// the instruction sequence it stands for. The implementation (JvmSsaBuilder.cpp)
// turns that sequence into SSA-form `jvm` ops (dialect/README.md): a jvm.class
// per class, a jvm.field per field, a jvm.method per method, one op per
// instruction; locals become variables and labels blocks, and joins get block
// arguments (on-the-fly SSA construction, Braun et al.). jvm-stackify
// (dialect/JvmStackify.h) takes the result to stack form.
//
// The control-flow bookkeeping mirrors CodeBuilder's: a label is a block;
// binding it while control reaches it ends the current block with a jvm.goto;
// a conditional branch's fall-through starts a new block; code after an
// unconditional transfer opens an unreachable block (deleted at the end);
// reachable() follows CodeBuilder's rule (false after an unconditional
// transfer until a referenced label is bound).
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JVM_JVMSSABUILDER_H
#define ECO_JVM_JVMSSABUILDER_H

#include "ClassFile.h"
#include "CodeBuilder.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace mlir {
class MLIRContext;
class ModuleOp;
class Operation;
} // namespace mlir

namespace eco::jvm {

/**
 * A method body under construction: CodeBuilder's API as the per-op conversions use it.
 */
class MethodBuilder {
public:
    virtual ~MethodBuilder() = default;

    // See the CodeBuilder methods of the same names.
    virtual Local param(size_t i) const = 0;
    // The receiver of an instance method (local 0).
    virtual Local self() const = 0;
    virtual Local newLocal(JType type, std::string_view ref_class = "java/lang/Object") = 0;
    virtual Label newLabel() = 0;
    virtual void bind(Label label) = 0;
    virtual bool reachable() const = 0;
    virtual void iconst(i32 value) = 0;
    virtual void lconst(i64 value) = 0;
    virtual void dconst(double value) = 0;
    // Pushes null (a java/lang/Object reference).
    virtual void aconstNull() = 0;
    virtual void ldcString(std::string_view utf8) = 0;
    virtual void ldcMethodHandle(RefKind kind, std::string_view owner, std::string_view name,
                                 std::string_view descriptor, bool is_interface = false) = 0;
    virtual void load(Local local) = 0;
    virtual void store(Local local) = 0;
    virtual void op(Op op) = 0;
    virtual void dup() = 0;
    virtual void goTo(Label target) = 0;
    virtual void ifZero(Cond cond, Label target) = 0;
    virtual void ifICmp(Cond cond, Label target) = 0;
    // if_acmpeq / if_acmpne (Cond::Eq / Cond::Ne only): pops two references.
    virtual void ifACmp(Cond cond, Label target) = 0;
    virtual void ifNull(Label target) = 0;
    virtual void ifNonNull(Label target) = 0;
    virtual void intSwitch(std::vector<std::pair<i32, Label>> cases, Label default_target) = 0;
    virtual void returnValue() = 0;
    virtual void athrow() = 0;
    virtual void getStatic(std::string_view owner, std::string_view name, std::string_view descriptor) = 0;
    virtual void putStatic(std::string_view owner, std::string_view name, std::string_view descriptor) = 0;
    virtual void getField(std::string_view owner, std::string_view name, std::string_view descriptor) = 0;
    virtual void invokeStatic(std::string_view owner, std::string_view name, std::string_view descriptor,
                              bool is_interface = false) = 0;
    virtual void invokeVirtual(std::string_view owner, std::string_view name, std::string_view descriptor) = 0;
    // invokeinterface (an InterfaceMethodref): pops the receiver and the arguments.
    virtual void invokeInterface(std::string_view owner, std::string_view name, std::string_view descriptor) = 0;
    virtual void invokeSpecial(std::string_view owner, std::string_view name, std::string_view descriptor) = 0;
    virtual void putField(std::string_view owner, std::string_view name, std::string_view descriptor) = 0;
    // `new cls; dup; <args>; invokespecial cls.<init>(desc)`: pops the constructor's arguments (already
    // pushed) and pushes the initialised object.
    virtual void newInit(std::string_view cls, std::string_view ctor_descriptor) = 0;
    // In an <init>: pops the receiver (the uninitialised `this`) and the arguments, runs
    // `owner.<init>(desc)` on it and pushes the initialised `this` (store it to param(0)).
    virtual void superInit(std::string_view owner, std::string_view ctor_descriptor) = 0;
    virtual void checkcast(std::string_view internal_name_or_array) = 0;
    virtual void instanceOf(std::string_view internal_name_or_array) = 0;
    virtual void anewarray(std::string_view element_class) = 0;
    virtual void newArray(ArrayElem element) = 0;
    virtual bool hasError() const = 0;
    virtual const std::optional<Error> &error() const = 0;
    // Ends the body. The result goes to ClassBuilder::addMethod of the builder that made this one.
    virtual Result<MethodInfo> finish() = 0;

    // Marks every op created until the next mark() with the unit attribute `attr` ("jvm.remat",
    // "jvm.sink": hints for jvm-stackify, dialect/README.md); nullptr stops marking.
    virtual void mark(const char *attr) = 0;
};

/**
 * A class under construction: ClassWriter's API as the conversion uses it.
 */
class ClassBuilder {
public:
    virtual ~ClassBuilder() = default;

    virtual void setSourceFile(std::string_view file_name) = 0;
    // The superclass (default java/lang/Object).
    virtual void setSuperName(std::string_view internal_name) = 0;
    // The class access flags (default public final super; Acc::*).
    virtual void setAccess(u16 access) = 0;
    // Adds an interface the class implements (internal name).
    virtual void addInterface(std::string_view internal_name) = 0;
    virtual Status addField(u16 access, std::string_view name, std::string_view descriptor) = 0;
    // A builder for a method of this class (CodeBuilder's constructor).
    virtual std::unique_ptr<MethodBuilder> method(u16 access, std::string_view name, std::string_view descriptor) = 0;
    virtual Status addMethod(MethodInfo method) = 0;
    // The members (fields and methods) added so far, and the op of member `i` (nullptr when the builder
    // keeps no ops); truncateMembers(n) erases every member after the first n (a conversion retried,
    // JVM_CGEN_014).
    virtual size_t memberCount() const { return 0; }
    virtual mlir::Operation *member(size_t) { return nullptr; }
    virtual void truncateMembers(size_t) {}
    // Ends the class.
    virtual Status finish() = 0;
};

/**
 * Makes the ClassBuilders of one conversion.
 */
class ModuleBuilder {
public:
    virtual ~ModuleBuilder() = default;

    // A class `name` extending java/lang/Object, public final super (ClassWriter's defaults).
    virtual std::unique_ptr<ClassBuilder> newClass(std::string_view name) = 0;
    // Forgets every class made so far (a re-partitioning attempt starts over).
    virtual void reset() {}
};

// Classes are built as jvm.class ops at the end of `module` (whose context has the jvm dialect
// loaded), with SSA-form methods. `on_class` (optional) is called with each class once it is
// finished; it may take the class out of the module (the streaming pipeline, EcoJvmDriver.cpp).
std::unique_ptr<ModuleBuilder> makeSsaModuleBuilder(mlir::ModuleOp module,
                                                    std::function<void(mlir::Operation *)> on_class = {});

} // namespace eco::jvm

#endif // ECO_JVM_JVMSSABUILDER_H
