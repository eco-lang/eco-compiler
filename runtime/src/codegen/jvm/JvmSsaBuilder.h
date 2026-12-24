//===- JvmSsaBuilder.h - the eco -> jvm conversion's SSA builders -----------===//
//
// The lowering of eco's MLIR to the JVM is easiest to write as sequences of JVM
// instructions: push this, call that, jump there. What it has to produce is the
// `jvm` dialect in SSA form (JvmDialect.h), where an op names its operands and
// nothing is pushed or stored. This component lets the lowering be written the
// first way and builds the second. JvmStackify.h describes the conversion back to
// an explicit stack and explicit locals.
//
// `ModuleBuilder` makes classes, `ClassBuilder` adds the members of one, and
// `MethodBuilder` builds the body of one method. The functions of the last two
// that `ClassWriter` and `CodeBuilder` also have mean the same as there, except
// as stated below. They take the same `Local` and `Label` handles, and a handle
// from another builder is not always detected.
//
// Nothing here is a real operand stack or local variable. The builder keeps a
// stack of SSA values. An instruction such as an add takes its operands from it,
// becomes one op, and leaves its result there. `newInit` becomes two ops. `dup`,
// loads and stores have no op of their own: a store notes the value that the
// local now has, and a load pushes that value again. Where a local may be read
// before any store, the builder adds a constant zero or null at the start of the
// body.
//
// Control flow needs more. A body is divided into basic blocks, and a new one
// starts at each label that is bound, after each conditional branch, and at code
// that follows an unconditional transfer (a goto, a switch, a return or an
// athrow). The stack must be empty at every label, branch and switch, so between
// blocks values travel only in locals. Where paths that left different values in
// a local meet, the local becomes an argument of the block, and each
// `jvm.goto` to the block passes the value of its own path.
//
// A method builder differs from `CodeBuilder` in these ways:
//
//   * It counts operands but does not check their types, with a few exceptions.
//     That, and most limits of the class-file format, are left to the verifiers
//     of the ops and to the steps that make the class file.
//   * Code that no path from the start of the body leads to is not kept:
//     `finish` deletes its blocks. It must not contain a conditional branch or a
//     switch, which is not checked.
//   * The `MethodInfo` that `finish` returns has no code. The body is a
//     `jvm.method` op, which `ClassBuilder::addMethod` puts into the class.
//
// There is no locking. All builders that come from one `ModuleBuilder` must be
// used on one thread at a time.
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

/// A method body under construction, written as JVM instructions under the rules that the file comment sets out.
///
/// `ClassBuilder::method` makes one. Emit the instructions in order, call `finish` once, and give the result to
/// `ClassBuilder::addMethod`. The class builder must outlive this object. A method builder destroyed without a
/// successful `finish` leaves nothing in the class.
///
/// The first error is kept. After it, and after `finish`, the functions that emit instructions do nothing, so a
/// caller need not check each call.
///
/// "Pushes" and "pops" refer to the builder's stack of values. It is an error to pop more than is there. A class is
/// given by its internal name, such as `java/lang/Object`, and where an array type is allowed it is given by its
/// descriptor, such as `[J`. A malformed descriptor of a field or method is an error, except in `putStatic`, `putField`
/// and `ldcMethodHandle`, which do not look at it. A malformed class name or array descriptor is an error in
/// `checkcast`, `instanceOf` and `anewarray`; `newInit` does not check its class, and the owner of a member is not
/// checked. Nor is whether the member exists.
class MethodBuilder {
public:
    virtual ~MethodBuilder() = default;

    /// Returns parameter `i`, counted from 0 without the receiver, or an invalid handle if there is none.
    virtual Local param(size_t i) const = 0;
    /// Returns the receiver of an instance method. The handle is invalid in a static method, and if the descriptor of
    /// the method is malformed.
    virtual Local self() const = 0;
    /// Declares a local, which holds zero or null until something is stored in it.
    ///
    /// `ref_class` is the class or array type of a `Ref` local; for other types it is ignored, and empty means
    /// `java/lang/Object`. If the local is read where paths meet, the values may have to pass through a block
    /// argument of that type. A value stored must then have exactly that type, unless it is `java/lang/Object`, which
    /// takes any reference. That is not checked here.
    ///
    /// Returns an invalid handle after an error or after `finish`. A `Void` local or a malformed `ref_class` is an
    /// error.
    virtual Local newLocal(JType type, std::string_view ref_class = "java/lang/Object") = 0;
    /// Returns a new label, which has no position until `bind` gives it one. Must not be called after `finish`.
    virtual Label newLabel() = 0;
    /// Places `label` at the current position, where the stack must be empty. A label can be bound only once.
    /// Branches may name it before or after it is bound, and one that a branch or switch names must be bound by the
    /// time `finish` is called.
    virtual void bind(Label label) = 0;
    /// Returns whether the builder treats the current position as one that control can reach.
    ///
    /// It becomes false after a goto, a switch, a return or an athrow. It becomes true again when a label is bound
    /// that an earlier branch or switch names, and also when any other instruction is emitted, even though nothing
    /// can reach that instruction.
    virtual bool reachable() const = 0;
    /// Pushes an int.
    virtual void iconst(i32 value) = 0;
    /// Pushes a long.
    virtual void lconst(i64 value) = 0;
    /// Pushes a double.
    virtual void dconst(double value) = 0;
    /// Pushes null, as a value of type `java/lang/Object`.
    virtual void aconstNull() = 0;
    /// Pushes a `java.lang.String` constant with the contents `utf8`.
    virtual void ldcString(std::string_view utf8) = 0;
    /// Pushes a `java.lang.invoke.MethodHandle` constant that does `kind` with the given member of `owner`.
    /// `is_interface` says whether `owner` is an interface.
    virtual void ldcMethodHandle(RefKind kind, std::string_view owner, std::string_view name,
                                 std::string_view descriptor, bool is_interface = false) = 0;
    /// Pushes the value of a local.
    virtual void load(Local local) = 0;
    /// Pops a value into a local. Its type is not checked; `newLocal` says what it must be.
    virtual void store(Local local) = 0;
    /// Pops the operands of `op` and pushes its result, if it has one. For `Op::AALoad`, it is an error if the
    /// operand in the place of the array is not an array.
    virtual void op(Op op) = 0;
    /// Pushes the top value a second time, whatever its type.
    virtual void dup() = 0;
    /// Jumps to `target`.
    virtual void goTo(Label target) = 0;
    /// Pops an int and jumps to `target` if it compares with zero as `cond` says.
    virtual void ifZero(Cond cond, Label target) = 0;
    /// Pops two ints and jumps to `target` if they compare as `cond` says. The one pushed first is the left operand.
    virtual void ifICmp(Cond cond, Label target) = 0;
    /// Pops two references and jumps to `target` if they are the same object (`Cond::Eq`) or are not (`Cond::Ne`).
    /// `cond` must be one of these two, which is not checked here.
    virtual void ifACmp(Cond cond, Label target) = 0;
    /// Pops a reference and jumps to `target` if it is null.
    virtual void ifNull(Label target) = 0;
    /// Pops a reference and jumps to `target` if it is not null.
    virtual void ifNonNull(Label target) = 0;
    /// Pops an int and jumps to the label paired with it in `cases`, or to `default_target` if there is none. The
    /// keys may be in any order. A repeated key is an error.
    virtual void intSwitch(std::vector<std::pair<i32, Label>> cases, Label default_target) = 0;
    /// Returns from the method being built, popping the result if the method's descriptor has one. Anything else on
    /// the stack is dropped.
    virtual void returnValue() = 0;
    /// Pops a reference and throws it. Anything else on the stack is dropped.
    virtual void athrow() = 0;
    /// Pushes the value of a static field.
    virtual void getStatic(std::string_view owner, std::string_view name, std::string_view descriptor) = 0;
    /// Pops a value into a static field.
    virtual void putStatic(std::string_view owner, std::string_view name, std::string_view descriptor) = 0;
    /// Pops an object and pushes the value of its field.
    virtual void getField(std::string_view owner, std::string_view name, std::string_view descriptor) = 0;
    /// Pops the arguments, calls a static method and pushes its result, if it has one. `is_interface` says whether
    /// `owner` is an interface.
    virtual void invokeStatic(std::string_view owner, std::string_view name, std::string_view descriptor,
                              bool is_interface = false) = 0;
    /// Pops the arguments and then the receiver, calls a method of the class `owner` on it with virtual dispatch, and
    /// pushes the result, if there is one.
    virtual void invokeVirtual(std::string_view owner, std::string_view name, std::string_view descriptor) = 0;
    /// Pops the arguments and then the receiver, calls a method of the interface `owner` on it, and pushes the
    /// result, if there is one.
    virtual void invokeInterface(std::string_view owner, std::string_view name, std::string_view descriptor) = 0;
    /// Pops the arguments and then the receiver, calls a method that is chosen without regard to the receiver's own
    /// class, and pushes the result, if there is one. `owner` must be a class, not an interface. Constructors are
    /// called with `newInit` and `superInit` instead.
    virtual void invokeSpecial(std::string_view owner, std::string_view name, std::string_view descriptor) = 0;
    /// Pops a value and then an object, and stores the value in the object's field.
    virtual void putField(std::string_view owner, std::string_view name, std::string_view descriptor) = 0;
    /// Pops the arguments of a constructor of `cls`, creates an object with it and pushes the object.
    ///
    /// Unlike the JVM's own sequence, in which the new object is pushed before the arguments, this needs only the
    /// arguments on the stack.
    virtual void newInit(std::string_view cls, std::string_view ctor_descriptor) = 0;
    /// In a constructor, pops the arguments and then the uninitialised receiver, calls the constructor of `owner` on
    /// it, and pushes the initialised receiver. `owner` is the superclass, or the class itself.
    ///
    /// Load `self()` before the arguments, and store the result back to `self()`, so that later loads of it give the
    /// initialised object. It is an error if the popped receiver is not uninitialised.
    virtual void superInit(std::string_view owner, std::string_view ctor_descriptor) = 0;
    /// Pops a reference and pushes it again, as a value of the given class or array type. The program throws
    /// `ClassCastException` if it is neither null nor of that type.
    virtual void checkcast(std::string_view internal_name_or_array) = 0;
    /// Pops a reference and pushes 1 if it is an object of the given class or array type, 0 if it is not or is null.
    virtual void instanceOf(std::string_view internal_name_or_array) = 0;
    /// Pops an int length and pushes a new array whose elements are references of the given class or array type.
    virtual void anewarray(std::string_view element_class) = 0;
    /// Pops an int length and pushes a new array of a primitive type.
    virtual void newArray(ArrayElem element) = 0;
    /// Returns whether an error has been recorded. Some errors that `finish` finds are only returned by it.
    virtual bool hasError() const = 0;
    /// Returns the first error recorded, or an empty optional if there is none, with the same exceptions as
    /// `hasError`. The reference is valid as long as the builder.
    virtual const std::optional<Error> &error() const = 0;
    /// Ends the body and queues the method in the class builder that made this object. Pass the result to that
    /// builder's `addMethod`. It holds the access flags, name and descriptor of the method, and no code.
    ///
    /// Fails with the first error recorded, if any. Otherwise it fails if `reachable` returns true, or if a branch or
    /// switch names a label that was never bound. A second call always fails. It also fails if the body ends at a
    /// position that is not reachable and two or more labels that no branch or switch names have been bound there.
    /// The last two errors are not recorded.
    ///
    /// Code that no path from the start of the body leads to must not contain a conditional branch or a switch. That
    /// is not checked, and the behaviour is then undefined.
    virtual Result<MethodInfo> finish() = 0;

    /// Gives every op that later calls create the unit attribute `attr`, until the next `mark`. A null `attr`
    /// stops that.
    ///
    /// The attributes `jvm.remat` and `jvm.sink` are meant, which JvmStackify.h describes. Some ops that the builder
    /// adds itself are not marked: the jumps in the blocks it puts between a branch and a label, and the zeros and
    /// nulls of locals read before any store. The `jvm.goto` that `bind` adds where code runs into a label is marked.
    /// The text of `attr` is copied.
    virtual void mark(const char *attr) = 0;
};

/// A class under construction.
///
/// `ModuleBuilder::newClass` makes one. Set its properties and add its members, then call `finish`. Members keep the
/// order in which they were added, and methods must be added in the order in which they were finished, as `addMethod`
/// says. The class builder must outlive the method builders it makes. After `finish` the class may belong to someone
/// else, so the builder may then only be destroyed.
class ClassBuilder {
public:
    virtual ~ClassBuilder() = default;

    /// Sets the name of the source file that the class records. A later call replaces the name.
    virtual void setSourceFile(std::string_view file_name) = 0;
    /// Sets the superclass, by internal name. Until then it is `java/lang/Object`.
    virtual void setSuperName(std::string_view internal_name) = 0;
    /// Replaces the access flags of the class with `access`, which holds flags from `Acc`. Until then they are
    /// public, final and super.
    virtual void setAccess(u16 access) = 0;
    /// Declares that the class implements the interface with the given internal name. A repeated interface is not
    /// detected.
    virtual void addInterface(std::string_view internal_name) = 0;
    /// Adds a field. `access` holds flags from `Acc`. The descriptor is not checked, and a repeated field is not
    /// detected.
    virtual Status addField(u16 access, std::string_view name, std::string_view descriptor) = 0;
    /// Starts the method `name` with flags from `Acc` in `access`. The method must have a body, so the flags must not
    /// include `Acc::Abstract` or `Acc::Native`, which is not checked.
    ///
    /// In a method called `<init>`, the receiver starts uninitialised and stays so until `MethodBuilder::superInit`.
    /// If `descriptor` is malformed, the method builder starts with that error. The new method builder keeps a
    /// reference to this object.
    virtual std::unique_ptr<MethodBuilder> method(u16 access, std::string_view name, std::string_view descriptor) = 0;
    /// Adds a finished method to the class.
    ///
    /// The argument is not used. What is added is the method that was finished first among those of this builder not
    /// yet added, so methods must be added in the order in which they were finished. Fails if there is none. A
    /// repeated method is not detected. A method that is never added is not part of the class.
    virtual Status addMethod(MethodInfo method) = 0;
    /// Returns the number of fields and methods added so far. An implementation that keeps no ops may leave this
    /// default, which returns 0.
    virtual size_t memberCount() const { return 0; }
    /// Returns the op of member `i`, a field or a method, counted from 0 in the order of adding. `i` must be less
    /// than `memberCount()`. The class owns the op, and the pointer is valid until the op is erased, for example by
    /// `truncateMembers`. The default returns null, for an implementation that keeps no ops.
    virtual mlir::Operation *member(size_t) { return nullptr; }
    /// Erases every member after the first `n`, so that a conversion can be tried again. If there are no more than
    /// `n`, nothing happens. The default does nothing, for an implementation that keeps no ops.
    virtual void truncateMembers(size_t) {}
    /// Ends the class and hands it on, to the callback given to `makeSsaModuleBuilder` if there is one. Nothing is
    /// verified.
    virtual Status finish() = 0;
};

/// The maker of the classes of one conversion. `makeSsaModuleBuilder` creates one.
class ModuleBuilder {
public:
    virtual ~ModuleBuilder() = default;

    /// Starts a class with the internal name `name`. Neither the form of the name nor whether it is already taken is
    /// checked.
    virtual std::unique_ptr<ClassBuilder> newClass(std::string_view name) = 0;
    /// Erases every class that is still in the module, including any that this builder did not make. Classes that
    /// have left the module are not affected. The class builders whose classes are erased may then only be destroyed.
    /// The default does nothing.
    virtual void reset() {}
};

/// Creates a builder that appends each class to `module` as a `jvm.class` op when it is started, with methods in SSA
/// form.
///
/// The module and its context, which must have the `jvm` dialect loaded, must outlive the builder and all builders
/// made from it.
///
/// `on_class`, if not empty, is called by `ClassBuilder::finish`, on the same thread, with the `jvm.class` op, which
/// is then still in the module. It may take the op out of the module or erase it. The function is copied, and what it
/// refers to must last as long as classes are being finished.
std::unique_ptr<ModuleBuilder> makeSsaModuleBuilder(mlir::ModuleOp module,
                                                    std::function<void(mlir::Operation *)> on_class = {});

} // namespace eco::jvm

#endif // ECO_JVM_JVMSSABUILDER_H
