//===- JvmOps.cpp - the `jvm` dialect: op verifiers and definitions ---------===//
//
// The code that rewrites `jvm` methods and turns them into class files relies on
// rules that a class, a method and an instruction must keep. The verifiers in
// this file check most of the rules that JvmOps.td does not declare through
// types, constraints and traits; JvmDialect.cpp checks the dialect's types and
// its `jvm.` attributes. They do not check everything the JVM requires, so the
// JVM may still refuse a class that passes. Most of the file is verifiers and
// their helpers; the rest is the other C++ code that the op definitions in
// JvmOps.td call for.
//
// A verifier may be about one of four things:
//
//   * One op: its operands and results against its descriptor, its constants,
//     and whether it may occur in the form its method has.
//   * A member reference, written @"owner"::@member. If the op is in a module
//     and the owner is a `jvm.class` of that module, the member must exist, as
//     far as the module shows, and fit the use. A member of any other class is
//     trusted, except that java/lang/Object has only the methods known here. If
//     the op is in no module, as in a class detached from its module, no member
//     is looked up. The search starts at the module because the nearest symbol
//     table of an op in a method is its class.
//   * The structure of a class, field or method.
//   * The form of a method body.
//
// The first and third are checked by the `verify` functions, member references by
// `verifySymbolUses`, and the form of a body by `MethodOp::verifyRegions`.
//
// A method body is in one of two forms. In SSA form, the entry block's arguments
// are the receiver and the parameters, a value passes to another block's
// arguments only as an operand of `jvm.goto`, and an object whose constructor
// has not run is used once, by the constructor call. In stack form, blocks have
// no arguments, the method has a table of its locals, and the ops of a block
// work on an operand stack that is empty at the start and end of the block. An
// abstract or native method has no body and no form.
//
// The members of a `jvm.class` are symbols and must have different names, so a
// class cannot overload a method, or have a field and a method of the same name.
// A member is therefore looked up by its name alone.
//
//===----------------------------------------------------------------------===//

#include "JvmDialect.h"

#include "mlir/IR/Builders.h"
#include "mlir/IR/OpImplementation.h"

#include <vector>

using namespace mlir;

namespace eco::jvm::ir {

MethodOp enclosingMethod(Operation *op) { return op->getParentOfType<MethodOp>(); }

namespace {

// ========== Shared checks ==========

/// Refuses an op that is not in a stack-form method.
LogicalResult requireStackForm(Operation *op) {
    MethodOp m = enclosingMethod(op);
    if (!m || !m.isStackForm()) {
        return op->emitOpError() << "is only valid in a stack-form jvm.method";
    }
    return success();
}

/// Returns the descriptor of `t` for use in a message, such as `I` or `Ljava/lang/String;`, or `?` if it has none.
std::string spell(Type t) {
    std::string d = descriptorOf(t);
    return d.empty() ? "?" : d;
}

/// Checks that a value of type `value` may be used where a descriptor or an array asks for `expected`: a number must
/// have the same type, and a reference must be assignable, as `isAssignable` decides with `op` as the scope. An object
/// whose constructor has not run is refused. `what` names the value in the error, which is reported on `op`.
LogicalResult checkValue(Operation *op, Type value, Type expected, const Twine &what) {
    auto vk = computationalType(value);
    auto ek = computationalType(expected);
    if (!vk || !ek || *vk != *ek || isa<UninitType>(value)) {
        return op->emitOpError() << what << " has type " << value << ", the descriptor says " << spell(expected);
    }
    if (!isAssignable(value, expected, op)) {
        return op->emitOpError() << what << " is a " << classConstantOf(value) << ", the descriptor says "
                                 << classConstantOf(expected) << " (insert a jvm.checkcast)";
    }
    return success();
}

/// Checks that the result type of `op` is exactly `expected`, the type its descriptor gives. An assignable type is not
/// enough.
LogicalResult checkResult(Operation *op, Type result, Type expected) {
    if (result != expected) {
        return op->emitOpError() << "result has type " << result << ", the descriptor says " << spell(expected);
    }
    return success();
}

/// Checks that `ref` has the shape @"owner"::@member, with one nested name. Whether the member exists is not checked.
LogicalResult checkMemberRef(Operation *op, SymbolRefAttr ref) {
    if (ref.getNestedReferences().size() != 1) {
        return op->emitOpError() << "expects a member reference @\"owner\"::@member, got " << ref;
    }
    return success();
}

/// Returns the class name in a member reference. The text is valid as long as the MLIR context.
llvm::StringRef ownerOf(SymbolRefAttr ref) { return ref.getRootReference().getValue(); }
/// Returns the member name in a member reference. The text is valid as long as the MLIR context.
llvm::StringRef memberOf(SymbolRefAttr ref) { return ref.getLeafReference().getValue(); }

/// Returns the type of a value of a field with descriptor `desc`, or reports on `op` that the descriptor is malformed.
/// A narrow type such as `Z` gives `i32`.
FailureOr<Type> fieldType(Operation *op, llvm::StringRef desc) {
    Type t = valueTypeFromDescriptor(op->getContext(), desc);
    if (!t) {
        return op->emitOpError() << "malformed field descriptor '" << desc << "'";
    }
    return t;
}

/// Returns the types in the method descriptor `desc`, or reports on `op` why `parseMethodTypes` refuses it.
FailureOr<MethodTypes> methodTypes(Operation *op, llvm::StringRef desc) {
    std::string err;
    auto m = parseMethodTypes(op->getContext(), desc, &err);
    if (!m) {
        return op->emitOpError() << err;
    }
    return *m;
}

/// Checks that `receiver` may be used as an instance of class `owner`: it must be a reference that is assignable to
/// `owner`, as `isAssignable` decides. A malformed owner name is an error too.
LogicalResult checkReceiver(Operation *op, Value receiver, llvm::StringRef owner) {
    Type owner_type = typeFromClassConstant(op->getContext(), owner);
    if (!owner_type) {
        return op->emitOpError() << "malformed owner \"" << owner << "\"";
    }
    Type t = receiver.getType();
    if (!isReference(t)) {
        return op->emitOpError() << "receiver has type " << t << ", expected a reference";
    }
    if (!isAssignable(t, owner_type, op)) {
        return op->emitOpError() << "receiver is a " << classConstantOf(t) << ", the member belongs to " << owner
                                 << " (insert a jvm.checkcast)";
    }
    return success();
}

/// Returns whether `n` is the name of the constructor of java/lang/Object or of a method that classes inherit from it,
/// as of JDK 27.
bool isObjectMethod(llvm::StringRef n) {
    return n == "<init>" || n == "equals" || n == "hashCode" || n == "toString" || n == "getClass" || n == "clone" ||
           n == "finalize" || n == "notify" || n == "notifyAll" || n == "wait";
}

/// The outcome of looking up a member. If `op` is null and `trusted` is false, no such member was found.
struct Member {
    Operation *op = nullptr; ///< The op found, a field or a method, valid until it is erased. Null if none was found.
    bool trusted = false;    ///< The member may be defined outside the module, so its use is accepted unchecked.
};

/// Looks for a member called `name` in class `owner` of `module`. If the class has none and `inherited` is true, looks
/// in what it inherits from: for a method (`want_method`) its interfaces in order and then its superclass, for a field
/// only its superclass, each searched in the same way. The first of them that gives a member or a trusted result ends
/// the search.
///
/// The member found may be of the other kind: the caller must check whether it is a field or a method. The result is
/// trusted if the search reaches a class or interface that is not in the module. java/lang/Object is the exception:
/// there a method is trusted if `isObjectMethod` knows its name, and nothing else is found.
///
/// `depth` is the number of steps taken so far, 0 for a first call. A class other than java/lang/Object that is more
/// than 64 steps away, as in a cycle of superclasses, gives a trusted result.
Member findMember(SymbolTableCollection &st, ModuleOp module, llvm::StringRef owner, llvm::StringRef name,
                  bool want_method, bool inherited, int depth = 0) {
    Member r;
    if (owner == "java/lang/Object") {
        r.trusted = want_method && isObjectMethod(name);
        return r;
    }
    auto cls = dyn_cast_or_null<ClassOp>(st.lookupSymbolIn(module, StringAttr::get(module.getContext(), owner)));
    if (!cls || depth > 64) {
        r.trusted = true;
        return r;
    }
    if (Operation *m = st.lookupSymbolIn(cls, StringAttr::get(module.getContext(), name))) {
        r.op = m;
        return r;
    }
    if (!inherited) {
        return r;
    }
    if (want_method) {
        for (Attribute a : cls.getInterfaces()) {
            Member i = findMember(st, module, cast<StringAttr>(a).getValue(), name, true, true, depth + 1);
            if (i.op || i.trusted) {
                return i;
            }
        }
    }
    return findMember(st, module, cls.getSuperName(), name, want_method, true, depth + 1);
}

/// Checks the member that `ref` names against its use by `op`. `MemberOp` is `FieldOp` or `MethodOp`, the kind of
/// member the use needs.
///
/// If `findMember` finds the member, it must be of that kind, have exactly the descriptor `desc`, and be static or not
/// as `want_static` says. If it finds none, that is an error. A constructor is looked for only in the class named,
/// because constructors are not inherited. Succeeds without checking if the member is trusted, if `op` is in no module,
/// or if `ref` does not have the shape that `checkMemberRef` requires.
template <typename MemberOp>
LogicalResult checkMemberUse(Operation *op, SymbolTableCollection &st, SymbolRefAttr ref, llvm::StringRef desc,
                             bool want_static) {
    auto module = op->getParentOfType<ModuleOp>();
    if (!module || ref.getNestedReferences().size() != 1) {
        return success();
    }
    constexpr bool want_method = std::is_same_v<MemberOp, MethodOp>;
    bool inherited = memberOf(ref) != "<init>";
    Member m = findMember(st, module, ownerOf(ref), memberOf(ref), want_method, inherited);
    if (m.trusted) {
        return success();
    }
    if (!m.op) {
        return op->emitOpError() << "class \"" << ownerOf(ref) << "\" has no member \"" << memberOf(ref) << "\"";
    }
    auto mm = dyn_cast<MemberOp>(m.op);
    if (!mm) {
        return op->emitOpError() << ref << " is not a " << MemberOp::getOperationName();
    }
    if (mm.getDescriptor() != desc) {
        return op->emitOpError() << ref << " has descriptor " << mm.getDescriptor() << ", the use says " << desc;
    }
    bool is_static;
    if constexpr (want_method) {
        is_static = mm.isStatic();
    } else {
        is_static = bitEnumContainsAny(mm.getAccess(), FieldAccess::Static);
    }
    if (is_static != want_static) {
        return op->emitOpError() << ref << (want_static ? " is not static" : " is static");
    }
    return success();
}

/// Checks that the owner that `ref` names is an interface if `want_interface` is true, and is not one otherwise.
/// Succeeds if the owner is not a class of the module that `op` is in.
LogicalResult checkInterfaceOwner(Operation *op, SymbolRefAttr ref, bool want_interface) {
    auto cls = dyn_cast_or_null<ClassOp>(lookupModuleClass(op, ownerOf(ref)));
    if (!cls) {
        return success();
    }
    bool is_interface = bitEnumContainsAny(cls.getAccess(), ClassAccess::Interface);
    if (is_interface != want_interface) {
        return op->emitOpError() << "\"" << ownerOf(ref) << "\" is "
                                 << (is_interface ? "an interface (use invokeinterface, or `itf`)"
                                                  : "not an interface");
    }
    return success();
}

// ========== Invokes ==========

/// Checks a call of a method other than a constructor or class initialiser, both of which it refuses. If `has_receiver`
/// is true, the first operand is the receiver and must be usable as an instance of the callee's owner. The other
/// operands must be assignable to the parameters in the descriptor. There must be a result exactly when the descriptor
/// returns a value, and it must have exactly that type. `InvokeOp` is an op with a callee, a descriptor, arguments and
/// an optional result. Whether the method exists is not checked here.
template <typename InvokeOp>
LogicalResult verifyInvoke(InvokeOp op, bool has_receiver) {
    SymbolRefAttr callee = op.getCallee();
    if (failed(checkMemberRef(op, callee))) {
        return failure();
    }
    if (memberOf(callee) == "<init>") {
        return op.emitOpError() << "calls a constructor: use jvm.invokespecial_init";
    }
    if (memberOf(callee) == "<clinit>") {
        return op.emitOpError() << "calls a class initialiser";
    }
    auto m = methodTypes(op, op.getDescriptor());
    if (failed(m)) {
        return failure();
    }
    unsigned recv = has_receiver ? 1 : 0;
    auto args = op.getArgs();
    if (args.size() != m->params.size() + recv) {
        return op.emitOpError() << args.size() << " operands, the descriptor takes " << m->params.size() + recv;
    }
    if (has_receiver && failed(checkReceiver(op, args[0], ownerOf(callee)))) {
        return failure();
    }
    for (auto [i, p] : llvm::enumerate(m->params)) {
        if (failed(checkValue(op, args[i + recv].getType(), p, "argument " + Twine(i)))) {
            return failure();
        }
    }
    if (static_cast<bool>(m->result) != static_cast<bool>(op.getR())) {
        return op.emitOpError() << (m->result ? "has no result, the descriptor returns " + spell(m->result)
                                              : std::string("has a result, the descriptor returns V"));
    }
    if (m->result) {
        return checkResult(op, op.getR().getType(), m->result);
    }
    return success();
}

// ========== Access flags: `public|static` (custom<ClassAccess> & co. in JvmOps.td) ==========

/// Parses one or more access flags separated by `|`, such as `public|static`, and sets `attr` to their union.
/// `symbolize` must return the flags that a word stands for, or `std::nullopt` for an unknown word, which is an error.
/// On failure `attr` is unchanged.
template <typename AttrT, typename EnumT>
ParseResult parseAccess(OpAsmParser &p, AttrT &attr, std::optional<EnumT> (*symbolize)(llvm::StringRef)) {
    EnumT flags{};
    do {
        llvm::SMLoc loc = p.getCurrentLocation();
        std::string word;
        if (p.parseKeywordOrString(&word)) {
            return failure();
        }
        std::optional<EnumT> f = symbolize(word);
        if (!f) {
            return p.emitError(loc) << "unknown access flag '" << word << "'";
        }
        flags = flags | *f;
    } while (succeeded(p.parseOptionalVerticalBar()));
    attr = AttrT::get(p.getContext(), flags);
    return success();
}

/// Returns the successor operands of a branch that passes no values to its target. The result refers to `op`, which
/// must outlive it.
SuccessorOperands noSuccessorOperands(Operation *op) { return SuccessorOperands(MutableOperandRange(op, 0, 0)); }

} // namespace

/// Parses the access flags of a class, such as `public|final`, into `a`, which a failure leaves unchanged.
ParseResult parseClassAccess(OpAsmParser &p, ClassAccessAttr &a) { return parseAccess(p, a, symbolizeClassAccess); }
/// Parses the access flags of a field, such as `public|final`, into `a`, which a failure leaves unchanged.
ParseResult parseFieldAccess(OpAsmParser &p, FieldAccessAttr &a) { return parseAccess(p, a, symbolizeFieldAccess); }
/// Parses the access flags of a method, such as `public|final`, into `a`, which a failure leaves unchanged.
ParseResult parseMethodAccess(OpAsmParser &p, MethodAccessAttr &a) { return parseAccess(p, a, symbolizeMethodAccess); }
/// Prints the access flags of a class in the form that `parseClassAccess` reads.
void printClassAccess(OpAsmPrinter &p, Operation *, ClassAccessAttr a) { p << stringifyClassAccess(a.getValue()); }
/// Prints the access flags of a field in the form that `parseFieldAccess` reads.
void printFieldAccess(OpAsmPrinter &p, Operation *, FieldAccessAttr a) { p << stringifyFieldAccess(a.getValue()); }
/// Prints the access flags of a method in the form that `parseMethodAccess` reads.
void printMethodAccess(OpAsmPrinter &p, Operation *, MethodAccessAttr a) { p << stringifyMethodAccess(a.getValue()); }

// ========== Constants ==========

/// Folds the op to its int constant.
OpFoldResult IConstOp::fold(FoldAdaptor) { return getValueAttr(); }
/// Folds the op to its long constant.
OpFoldResult LConstOp::fold(FoldAdaptor) { return getValueAttr(); }
/// Folds the op to its float constant.
OpFoldResult FConstOp::fold(FoldAdaptor) { return getValueAttr(); }
/// Folds the op to its double constant.
OpFoldResult DConstOp::fold(FoldAdaptor) { return getValueAttr(); }

/// Checks that the text can be a constant of a class file: UTF-8, in which encoded surrogates are allowed, that takes
/// at most 65,535 bytes in modified UTF-8.
LogicalResult LdcStringOp::verify() {
    llvm::StringRef s = getValue();
    std::optional<size_t> n = modifiedUtf8Length(std::string_view(s.data(), s.size()));
    if (!n) {
        return emitOpError() << "string is not valid UTF-8";
    }
    if (*n > 65535) {
        return emitOpError() << "string takes " << *n
                             << " bytes in modified UTF-8; a constant holds at most 65535 (split it)";
    }
    return success();
}

/// Checks the shape of the target, that the descriptor is a field or method descriptor as the kind needs, that `itf`
/// occurs only with invokestatic and invokespecial, and that the target is `<init>` exactly when the kind is
/// newinvokespecial.
LogicalResult LdcMethodHandleOp::verify() {
    if (failed(checkMemberRef(*this, getTarget()))) {
        return failure();
    }
    RefKind k = getKind();
    bool field_kind = k == RefKind::getfield || k == RefKind::getstatic || k == RefKind::putfield ||
                      k == RefKind::putstatic;
    if (field_kind) {
        if (failed(fieldType(*this, getDescriptor()))) {
            return failure();
        }
    } else if (failed(methodTypes(*this, getDescriptor()))) {
        return failure();
    }
    if (getItf() && k != RefKind::invokestatic && k != RefKind::invokespecial) {
        return emitOpError() << "`itf` applies only to invokestatic and invokespecial handles";
    }
    bool ctor = memberOf(getTarget()) == "<init>";
    if (ctor != (k == RefKind::newinvokespecial)) {
        return emitOpError() << (ctor ? "a handle to <init> must be newinvokespecial"
                                      : "a newinvokespecial handle must name <init>");
    }
    return success();
}

/// Checks the target against the use that the kind stands for. Whether its owner is an interface is not checked.
LogicalResult LdcMethodHandleOp::verifySymbolUses(SymbolTableCollection &st) {
    switch (getKind()) {
    case RefKind::getstatic:
    case RefKind::putstatic:
        return checkMemberUse<FieldOp>(*this, st, getTarget(), getDescriptor(), true);
    case RefKind::getfield:
    case RefKind::putfield:
        return checkMemberUse<FieldOp>(*this, st, getTarget(), getDescriptor(), false);
    case RefKind::invokestatic:
        return checkMemberUse<MethodOp>(*this, st, getTarget(), getDescriptor(), true);
    default:
        return checkMemberUse<MethodOp>(*this, st, getTarget(), getDescriptor(), false);
    }
}

/// Checks that the descriptor is a well-formed method descriptor.
LogicalResult LdcMethodTypeOp::verify() { return methodTypes(*this, getDescriptor()); }

// ========== Locals and the operand stack ==========

namespace {

/// Returns the type of local `index` in the `locals` table of the method around `op`. Reports an error if that method
/// is not in stack form or the table has no such entry.
FailureOr<Type> localType(Operation *op, uint32_t index) {
    if (failed(requireStackForm(op))) {
        return failure();
    }
    MethodOp m = enclosingMethod(op);
    ArrayAttr locals = m.getLocalsAttr();
    if (!locals || index >= locals.size()) {
        return op->emitOpError() << "local " << index << " is not in the method's `locals` table ("
                                 << (locals ? locals.size() : 0) << " entries)";
    }
    return cast<TypeAttr>(locals[index]).getValue();
}

} // namespace

/// Checks that the method is in stack form and has the local, and that the result has exactly the local's type. The one
/// exception is local 0 of a constructor, which may also be loaded as an object of its class whose constructor has not
/// run. Whether the load comes before the call that initialises the object is not checked.
LogicalResult LoadOp::verify() {
    auto lt = localType(*this, getLocal());
    if (failed(lt)) {
        return failure();
    }
    Type rt = getType();
    if (rt == *lt) {
        return success();
    }
    // Outside java/lang/Object, the JVM types the receiver of an <init> as uninitializedThis until a constructor of the
    // class or its superclass has been called on it, while the table gives only the type it has afterwards.
    MethodOp m = enclosingMethod(*this);
    auto u = dyn_cast<UninitType>(rt);
    if (u && getLocal() == 0 && !m.isStatic() && m.getSymName() == "<init>" && isRefTo(*lt, u.getClassName())) {
        return success();
    }
    return emitOpError() << "local " << getLocal() << " holds " << *lt << ", the load says " << rt;
}

/// Checks that the method is in stack form and has the local, and that the value is assignable to the local's type.
LogicalResult StoreOp::verify() {
    auto lt = localType(*this, getLocal());
    if (failed(lt)) {
        return failure();
    }
    Type vt = getValue().getType();
    if (!isAssignable(vt, *lt, *this)) {
        return emitOpError() << "storing " << vt << " into local " << getLocal() << " of type " << *lt;
    }
    return success();
}

/// Checks that the method is in stack form and has the local, and that the local is an `i32`.
LogicalResult IIncOp::verify() {
    auto lt = localType(*this, getLocal());
    if (failed(lt)) {
        return failure();
    }
    if (!lt->isSignlessInteger(32)) {
        return emitOpError() << "local " << getLocal() << " holds " << *lt << ", iinc needs i32";
    }
    return success();
}

/// Checks that the op is in a stack-form method.
LogicalResult DupOp::verify() { return requireStackForm(*this); }
/// Checks that the op is in a stack-form method.
LogicalResult Dup2Op::verify() { return requireStackForm(*this); }
/// Checks that the op is in a stack-form method.
LogicalResult DupX1Op::verify() { return requireStackForm(*this); }
/// Checks that the op is in a stack-form method.
LogicalResult SwapOp::verify() { return requireStackForm(*this); }
/// Checks that the op is in a stack-form method.
LogicalResult PopOp::verify() { return requireStackForm(*this); }
/// Checks that the op is in a stack-form method.
LogicalResult Pop2Op::verify() { return requireStackForm(*this); }
/// Checks that the op is in a stack-form method.
LogicalResult FallthroughOp::verify() { return requireStackForm(*this); }

// ========== Arrays ==========

/// Checks that the result has exactly the array's element type.
LogicalResult AALoadOp::verify() {
    Type e = cast<ArrayType>(getX0().getType()).getElementType();
    if (getR0().getType() != e) {
        return emitOpError() << "result has type " << getR0().getType() << ", the array holds " << e;
    }
    return success();
}

/// Checks that the stored value is assignable to the array's element type.
LogicalResult AAStoreOp::verify() {
    Type e = cast<ArrayType>(getX0().getType()).getElementType();
    return checkValue(*this, getX2().getType(), e, "stored value");
}

/// Checks that the elements of the new array are references.
LogicalResult ANewArrayOp::verify() {
    Type e = cast<ArrayType>(getType()).getElementType();
    if (!isReference(e)) {
        return emitOpError() << "anewarray makes arrays of references; use jvm.newarray for " << e;
    }
    return success();
}

/// Checks that the elements of the new array are primitives.
LogicalResult NewArrayOp::verify() {
    if (isReference(cast<ArrayType>(getType()).getElementType())) {
        return emitOpError() << "newarray makes arrays of primitives; use jvm.anewarray";
    }
    return success();
}

// ========== Fields ==========

/// Checks the shape of the field reference, the descriptor, and that the result has exactly the type it gives.
LogicalResult GetStaticOp::verify() {
    if (failed(checkMemberRef(*this, getField()))) {
        return failure();
    }
    auto t = fieldType(*this, getDescriptor());
    return failed(t) ? failure() : checkResult(*this, getType(), *t);
}

/// Checks the shape of the field reference, the descriptor, and that the value is assignable to the type it gives.
LogicalResult PutStaticOp::verify() {
    if (failed(checkMemberRef(*this, getField()))) {
        return failure();
    }
    auto t = fieldType(*this, getDescriptor());
    return failed(t) ? failure() : checkValue(*this, getValue().getType(), *t, "stored value");
}

/// Checks the shape of the field reference, the receiver, the descriptor, and that the result has exactly the type it
/// gives.
LogicalResult GetFieldOp::verify() {
    if (failed(checkMemberRef(*this, getField())) || failed(checkReceiver(*this, getObject(), ownerOf(getField())))) {
        return failure();
    }
    auto t = fieldType(*this, getDescriptor());
    return failed(t) ? failure() : checkResult(*this, getType(), *t);
}

/// Checks the shape of the field reference, the receiver, the descriptor, and that the value is assignable to the type
/// it gives.
LogicalResult PutFieldOp::verify() {
    if (failed(checkMemberRef(*this, getField())) || failed(checkReceiver(*this, getObject(), ownerOf(getField())))) {
        return failure();
    }
    auto t = fieldType(*this, getDescriptor());
    return failed(t) ? failure() : checkValue(*this, getValue().getType(), *t, "stored value");
}

/// Checks that the reference fits a static field, as `checkMemberUse` does.
LogicalResult GetStaticOp::verifySymbolUses(SymbolTableCollection &st) {
    return checkMemberUse<FieldOp>(*this, st, getField(), getDescriptor(), true);
}
/// Checks that the reference fits a static field, as `checkMemberUse` does.
LogicalResult PutStaticOp::verifySymbolUses(SymbolTableCollection &st) {
    return checkMemberUse<FieldOp>(*this, st, getField(), getDescriptor(), true);
}
/// Checks that the reference fits an instance field, as `checkMemberUse` does.
LogicalResult GetFieldOp::verifySymbolUses(SymbolTableCollection &st) {
    return checkMemberUse<FieldOp>(*this, st, getField(), getDescriptor(), false);
}
/// Checks that the reference fits an instance field, as `checkMemberUse` does.
LogicalResult PutFieldOp::verifySymbolUses(SymbolTableCollection &st) {
    return checkMemberUse<FieldOp>(*this, st, getField(), getDescriptor(), false);
}

// ========== Invokes ==========

/// Checks the call as `verifyInvoke` does, without a receiver.
LogicalResult InvokeStaticOp::verify() { return verifyInvoke(*this, false); }
/// Checks the call as `verifyInvoke` does, with the first operand as the receiver.
LogicalResult InvokeVirtualOp::verify() { return verifyInvoke(*this, true); }
/// Checks the call as `verifyInvoke` does, with the first operand as the receiver.
LogicalResult InvokeSpecialOp::verify() { return verifyInvoke(*this, true); }
/// Checks the call as `verifyInvoke` does, with the first operand as the receiver.
LogicalResult InvokeInterfaceOp::verify() { return verifyInvoke(*this, true); }

/// Checks that the callee fits a static method, as `checkMemberUse` does, and that its owner, if it is in the module,
/// is an interface exactly when `itf` is given.
LogicalResult InvokeStaticOp::verifySymbolUses(SymbolTableCollection &st) {
    if (failed(checkInterfaceOwner(*this, getCallee(), getItf()))) {
        return failure();
    }
    return checkMemberUse<MethodOp>(*this, st, getCallee(), getDescriptor(), true);
}
/// Checks that the callee fits an instance method, as `checkMemberUse` does, and that its owner, if it is in the
/// module, is not an interface.
LogicalResult InvokeVirtualOp::verifySymbolUses(SymbolTableCollection &st) {
    if (failed(checkInterfaceOwner(*this, getCallee(), false))) {
        return failure();
    }
    return checkMemberUse<MethodOp>(*this, st, getCallee(), getDescriptor(), false);
}
/// Checks that the callee fits an instance method, as `checkMemberUse` does, and that its owner, if it is in the
/// module, is an interface exactly when `itf` is given.
LogicalResult InvokeSpecialOp::verifySymbolUses(SymbolTableCollection &st) {
    if (failed(checkInterfaceOwner(*this, getCallee(), getItf()))) {
        return failure();
    }
    return checkMemberUse<MethodOp>(*this, st, getCallee(), getDescriptor(), false);
}
/// Checks that the callee fits an instance method, as `checkMemberUse` does, and that its owner, if it is in the
/// module, is an interface.
LogicalResult InvokeInterfaceOp::verifySymbolUses(SymbolTableCollection &st) {
    if (failed(checkInterfaceOwner(*this, getCallee(), true))) {
        return failure();
    }
    return checkMemberUse<MethodOp>(*this, st, getCallee(), getDescriptor(), false);
}

namespace {

/// Returns whether `v` is argument 0 of the entry block of `m`, or the result of a load of local 0. In an instance
/// method these are the receiver in SSA form and in stack form, provided that no other value was stored in local 0.
/// Returns false for a static method.
bool isThis(Value v, MethodOp m) {
    if (m.isStatic()) {
        return false;
    }
    if (auto arg = dyn_cast<BlockArgument>(v)) {
        return arg.getArgNumber() == 0 && arg.getOwner()->isEntryBlock() && arg.getOwner()->getParentOp() == m;
    }
    auto load = v.getDefiningOp<LoadOp>();
    return load && load.getLocal() == 0;
}

} // namespace

/// Checks a constructor call. The descriptor must return nothing, the arguments must match it, and the receiver, the
/// result and the `keep` operand, a second reference to the same new object, must be of one class, as far as they are
/// present. The constructor must belong to that class. If the receiver is the `this` of a constructor, it may belong to
/// the direct superclass instead.
///
/// In SSA form there must be a result and no kept copy. In stack form there must be a result exactly when there is a
/// kept copy: that copy lies below the receiver on the stack, and the result takes its place.
LogicalResult InvokeSpecialInitOp::verify() {
    SymbolRefAttr ctor = getCtor();
    if (failed(checkMemberRef(*this, ctor))) {
        return failure();
    }
    if (memberOf(ctor) != "<init>") {
        return emitOpError() << "calls " << ctor << ", not a constructor (<init>)";
    }
    auto m = methodTypes(*this, getDescriptor());
    if (failed(m)) {
        return failure();
    }
    if (m->result) {
        return emitOpError() << "a constructor's descriptor returns V";
    }
    UninitType u = getReceiver().getType();
    if (getKept() && getKept().getType() != u) {
        return emitOpError() << "the kept copy is a " << getKept().getType() << ", the receiver a " << u;
    }
    if (getR() && !isRefTo(getR().getType(), u.getClassName())) {
        return emitOpError() << "result must be !jvm.ref<\"" << u.getClassName() << "\">";
    }
    MethodOp method = enclosingMethod(*this);
    if (method && method.isStackForm() && static_cast<bool>(getKept()) != static_cast<bool>(getR())) {
        return emitOpError() << "in stack form there is a result exactly when there is a `keep` operand";
    }
    if (method && !method.isStackForm() && (getKept() || !getR())) {
        return emitOpError() << "in SSA form there is no `keep` operand and there is a result";
    }
    if (ownerOf(ctor) != u.getClassName()) {
        auto cls = method ? method->getParentOfType<ClassOp>() : ClassOp();
        bool super_call = cls && method.getSymName() == "<init>" && isThis(getReceiver(), method) &&
                          cls.getSymName() == u.getClassName() && cls.getSuperName() == ownerOf(ctor);
        if (!super_call) {
            return emitOpError() << "constructs a " << u.getClassName() << " with a constructor of " << ownerOf(ctor)
                                 << " (only the receiver of an <init> may call its superclass's)";
        }
    }
    auto args = getArgs();
    if (args.size() != m->params.size()) {
        return emitOpError() << args.size() << " arguments, the descriptor takes " << m->params.size();
    }
    for (auto [i, p] : llvm::enumerate(m->params)) {
        if (failed(checkValue(*this, args[i].getType(), p, "argument " + Twine(i)))) {
            return failure();
        }
    }
    return success();
}

/// Checks that the class named has an instance method `<init>` with this descriptor, as `checkMemberUse` does.
LogicalResult InvokeSpecialInitOp::verifySymbolUses(SymbolTableCollection &st) {
    return checkMemberUse<MethodOp>(*this, st, getCtor(), getDescriptor(), false);
}

// ========== Control flow ==========

/// Checks that the condition is `eq` or `ne`, because references have no order.
LogicalResult IfACmpOp::verify() {
    if (getCond() != Cond::eq && getCond() != Cond::ne) {
        return emitOpError() << "compares references only for eq or ne";
    }
    return success();
}

/// Checks that there is a target besides the default, and that the key of the last target fits in a signed 32-bit
/// integer.
LogicalResult TableSwitchOp::verify() {
    if (getTargets().empty()) {
        return emitOpError() << "needs at least one target";
    }
    if (static_cast<int64_t>(static_cast<int32_t>(getLow())) + static_cast<int64_t>(getTargets().size()) - 1 >
        INT32_MAX) {
        return emitOpError() << "key range low .. low + " << getTargets().size() - 1 << " exceeds i32";
    }
    return success();
}

/// Checks that there is one key for each target besides the default, and that the keys strictly increase.
LogicalResult LookupSwitchOp::verify() {
    auto keys = getKeys();
    if (keys.size() != getTargets().size()) {
        return emitOpError() << keys.size() << " keys for " << getTargets().size() << " targets";
    }
    for (size_t i = 1; i < keys.size(); ++i) {
        if (keys[i - 1] >= keys[i]) {
            return emitOpError() << "keys must be strictly increasing (" << keys[i - 1] << " then " << keys[i] << ")";
        }
    }
    return success();
}

/// Checks the returned value against the result in the method's descriptor: there must be one exactly when the
/// descriptor has a result, and it must be assignable to it. Succeeds without checking if the op is in no method.
LogicalResult ReturnOp::verify() {
    MethodOp m = enclosingMethod(*this);
    if (!m) {
        return success();
    }
    auto t = parseMethodTypes(getContext(), m.getDescriptor());
    if (!t) {
        return success(); // Reported by the method.
    }
    if (!t->result) {
        if (getValue()) {
            return emitOpError() << "returns a value from a method returning V";
        }
        return success();
    }
    if (!getValue()) {
        return emitOpError() << "returns nothing, the method returns " << spell(t->result);
    }
    return checkValue(*this, getValue().getType(), t->result, "returned value");
}

/// Returns the operands that the branch passes to the target's block arguments. The result refers to this op, which
/// must outlive it.
SuccessorOperands GotoOp::getSuccessorOperands(unsigned) { return SuccessorOperands(getDestOperandsMutable()); }
/// Returns the only successor. It is valid as long as the block exists.
Block *GotoOp::getSuccessorForOperands(ArrayRef<Attribute>) { return getDest(); }
/// Returns whether an operand of type `lhs` may be passed to a block argument of type `rhs`: the types must be equal,
/// or `lhs` any reference and `rhs` java/lang/Object. This is stricter than `isAssignable`: where another class is
/// expected, even a reference to a subclass of it needs a `jvm.checkcast` first.
bool GotoOp::areTypesCompatible(Type lhs, Type rhs) {
    return lhs == rhs || (isReference(lhs) && isRefTo(rhs, "java/lang/Object"));
}
/// Returns an empty list, because the branch passes no values. The result refers to this op, which must outlive it.
SuccessorOperands FallthroughOp::getSuccessorOperands(unsigned) { return noSuccessorOperands(*this); }
/// Returns an empty list, because the branch passes no values. The result refers to this op, which must outlive it.
SuccessorOperands IfOp::getSuccessorOperands(unsigned) { return noSuccessorOperands(*this); }
/// Returns an empty list, because the branch passes no values. The result refers to this op, which must outlive it.
SuccessorOperands IfICmpOp::getSuccessorOperands(unsigned) { return noSuccessorOperands(*this); }
/// Returns an empty list, because the branch passes no values. The result refers to this op, which must outlive it.
SuccessorOperands IfACmpOp::getSuccessorOperands(unsigned) { return noSuccessorOperands(*this); }
/// Returns an empty list, because the branch passes no values. The result refers to this op, which must outlive it.
SuccessorOperands IfNullOp::getSuccessorOperands(unsigned) { return noSuccessorOperands(*this); }
/// Returns an empty list, because the branch passes no values. The result refers to this op, which must outlive it.
SuccessorOperands IfNonNullOp::getSuccessorOperands(unsigned) { return noSuccessorOperands(*this); }
/// Returns an empty list, because the branch passes no values. The result refers to this op, which must outlive it.
SuccessorOperands TableSwitchOp::getSuccessorOperands(unsigned) { return noSuccessorOperands(*this); }
/// Returns an empty list, because the branch passes no values. The result refers to this op, which must outlive it.
SuccessorOperands LookupSwitchOp::getSuccessorOperands(unsigned) { return noSuccessorOperands(*this); }

// ========== Module structure ==========

/// Checks that the class, its superclass and its interfaces have the form of internal names, that an interface is also
/// abstract, and that the members are fields and methods.
LogicalResult ClassOp::verify() {
    if (!typeFromClassConstant(getContext(), getSymName()) || getSymName().starts_with("[")) {
        return emitOpError() << "class name \"" << getSymName() << "\" is not an internal name";
    }
    if (!typeFromClassConstant(getContext(), getSuperName()) || getSuperName().starts_with("[")) {
        return emitOpError() << "superclass \"" << getSuperName() << "\" is not an internal name";
    }
    for (Attribute a : getInterfaces()) {
        llvm::StringRef i = cast<StringAttr>(a).getValue();
        if (!typeFromClassConstant(getContext(), i) || i.starts_with("[")) {
            return emitOpError() << "interface \"" << i << "\" is not an internal name";
        }
    }
    if (bitEnumContainsAny(getAccess(), ClassAccess::Interface) &&
        !bitEnumContainsAny(getAccess(), ClassAccess::Abstract)) {
        return emitOpError() << "an interface must also be abstract";
    }
    for (Operation &member : getMembers()) {
        if (!isa<FieldOp, MethodOp>(member)) {
            return member.emitOpError() << "is not a member of a jvm.class (jvm.field or jvm.method)";
        }
    }
    return success();
}

/// Checks that the descriptor is a well-formed field descriptor.
LogicalResult FieldOp::verify() { return fieldType(*this, getDescriptor()); }

/// Checks the descriptor, the special names, whether there is a body, and the `locals` table. The contents of the body
/// are left to `verifyRegions`. An abstract or native method must have no body and no form, and any other must have a
/// body. `<clinit>` must be a static `()V`, and `<init>` an instance method that returns nothing.
///
/// A method has a `locals` table exactly when it is in stack form. The table must start with the receiver, if there is
/// one, and the parameters, at exactly their types, and hold only value types.
LogicalResult MethodOp::verify() {
    auto types = methodTypes(*this, getDescriptor());
    if (failed(types)) {
        return failure();
    }
    bool no_code = bitEnumContainsAny(getAccess(), MethodAccess::Abstract | MethodAccess::Native);
    if (no_code != getBody().empty()) {
        return emitOpError() << (no_code ? "an abstract or native method has no body" : "needs a body");
    }
    if (getSymName() == "<clinit>" && (!isStatic() || getDescriptor() != "()V")) {
        return emitOpError() << "<clinit> must be static ()V";
    }
    if (getSymName() == "<init>" && (isStatic() || types->result)) {
        return emitOpError() << "<init> must be an instance method returning V";
    }
    if (!isStackForm()) {
        if (getLocals()) {
            return emitOpError() << "only a stack-form method has a `locals` table";
        }
        return success();
    }
    if (no_code) {
        return emitOpError() << "an abstract or native method has no form";
    }
    if (!getLocals()) {
        return emitOpError() << "a stack-form method needs a `locals` table";
    }
    ArrayAttr locals = *getLocals();
    for (auto [i, a] : llvm::enumerate(locals)) {
        if (!isValueType(cast<TypeAttr>(a).getValue())) {
            return emitOpError() << "local " << i << " has type " << cast<TypeAttr>(a).getValue()
                                 << ", not a JVM value type";
        }
    }
    std::vector<Type> want;
    if (!isStatic()) {
        want.push_back(RefType::get(getContext(), (*this)->getParentOfType<ClassOp>().getSymName()));
    }
    want.insert(want.end(), types->params.begin(), types->params.end());
    if (locals.size() < want.size()) {
        return emitOpError() << "`locals` has " << locals.size() << " entries; the receiver and parameters need "
                             << want.size();
    }
    for (size_t i = 0; i < want.size(); ++i) {
        if (cast<TypeAttr>(locals[i]).getValue() != want[i]) {
            return emitOpError() << "local " << i << " is " << (isStatic() || i ? "a parameter" : "the receiver")
                                 << " of type " << want[i] << ", the table says " << cast<TypeAttr>(locals[i]).getValue();
        }
    }
    return success();
}

namespace {

/// Checks that the body of `m` holds only `jvm` ops. Both forms require this.
LogicalResult verifyOnlyJvmOps(MethodOp m) {
    for (Block &b : m.getBody()) {
        for (Operation &op : b) {
            if (!isa<JvmDialect>(op.getDialect())) {
                return op.emitOpError() << "is not a jvm op; a jvm.method holds only jvm ops";
            }
        }
    }
    return success();
}

/// Checks the rules of SSA form that concern the whole body. The entry block's arguments must be the receiver, if there
/// is one, and the parameters, at exactly their types. An object whose constructor has not run must be used exactly
/// once, as the receiver of a `jvm.invokespecial_init`, and must not be an argument of any other block. The receiver of
/// an `<init>` is such an object, except in java/lang/Object, which has no superclass constructor to call.
///
/// `m` must have a body and a well-formed descriptor. The types of `jvm.goto` operands are not checked here but through
/// `GotoOp::areTypesCompatible`.
LogicalResult verifySsaForm(MethodOp m) {
    auto types = parseMethodTypes(m.getContext(), m.getDescriptor());
    Block &entry = m.getBody().front();
    std::vector<Type> want;
    if (!m.isStatic()) {
        llvm::StringRef cls = m->getParentOfType<ClassOp>().getSymName();
        bool uninit_this = m.getSymName() == "<init>" && cls != "java/lang/Object";
        want.push_back(uninit_this ? Type(UninitType::get(m.getContext(), cls)) : Type(RefType::get(m.getContext(), cls)));
    }
    want.insert(want.end(), types->params.begin(), types->params.end());
    if (entry.getNumArguments() != want.size()) {
        return m.emitOpError() << "entry block has " << entry.getNumArguments() << " arguments; the receiver and "
                               << "parameters are " << want.size();
    }
    for (size_t i = 0; i < want.size(); ++i) {
        if (entry.getArgument(i).getType() != want[i]) {
            return m.emitOpError() << "entry block argument " << i << " has type " << entry.getArgument(i).getType()
                                   << ", the descriptor says " << want[i];
        }
    }
    auto check_uninit = [&](Value v) -> LogicalResult {
        if (!isa<UninitType>(v.getType())) {
            return success();
        }
        auto init = v.hasOneUse() ? dyn_cast<InvokeSpecialInitOp>(*v.getUsers().begin()) : InvokeSpecialInitOp();
        if (!init || init.getReceiver() != v) {
            return m.emitOpError() << "an uninitialised object must be used exactly once, as the receiver of "
                                      "jvm.invokespecial_init";
        }
        return success();
    };
    for (Block &b : m.getBody()) {
        for (BlockArgument a : b.getArguments()) {
            if (!b.isEntryBlock() && isa<UninitType>(a.getType())) {
                return m.emitOpError() << "a block argument cannot be uninitialised";
            }
            if (failed(check_uninit(a))) {
                return failure();
            }
        }
        for (Operation &op : b) {
            for (Value r : op.getResults()) {
                if (failed(check_uninit(r))) {
                    return failure();
                }
            }
        }
    }
    return success();
}

/// Checks the rules of stack form that concern the whole body, by simulating the operand stack through each block. No
/// block may have arguments. The stack is empty at the start of a block. The operands of each op must be exactly the
/// top of the stack, the last operand on top, and the op removes them. Each result is pushed in order and must be used
/// exactly once. After the last op of the block the stack must be empty again.
///
/// A block that can run on into another must be directly followed by it. That is the target of a `jvm.fallthrough`, or
/// the successor that a conditional branch goes to when it is not taken.
LogicalResult verifyStackForm(MethodOp m) {
    std::vector<Value> stack;
    for (Block &b : m.getBody()) {
        if (b.getNumArguments() != 0) {
            return m.emitOpError() << "stack form: a block has arguments (locals carry values between blocks)";
        }
        stack.clear();
        for (Operation &op : b) {
            unsigned n = op.getNumOperands();
            if (n > stack.size()) {
                return op.emitOpError() << "stack form: needs " << n << " operands, the stack holds " << stack.size();
            }
            for (unsigned i = 0; i < n; ++i) {
                if (stack[stack.size() - n + i] != op.getOperand(i)) {
                    return op.emitOpError() << "stack form: operand " << i
                                            << " is not at its place on the operand stack";
                }
            }
            stack.resize(stack.size() - n);
            for (Value r : op.getResults()) {
                if (!r.hasOneUse()) {
                    return op.emitOpError() << "stack form: each result must be used exactly once";
                }
                stack.push_back(r);
            }
        }
        Operation *term = b.getTerminator();
        if (!stack.empty()) {
            return term->emitOpError() << "stack form: " << stack.size()
                                       << " value(s) left on the operand stack at the end of the block";
        }
        Block *next = b.getNextNode();
        Block *falls = nullptr;
        if (auto f = dyn_cast<FallthroughOp>(term)) {
            falls = f.getDest();
        } else if (term->getNumSuccessors() == 2 &&
                   isa<IfOp, IfICmpOp, IfACmpOp, IfNullOp, IfNonNullOp>(term)) {
            falls = term->getSuccessor(1);
        }
        if (falls && falls != next) {
            return term->emitOpError() << "stack form: the fall-through successor must be the next block";
        }
    }
    return success();
}

} // namespace

/// Checks the body, if there is one, by the rules of the form that the method is in. MLIR calls this after the ops in
/// the body have been verified.
LogicalResult MethodOp::verifyRegions() {
    if (getBody().empty() || !parseMethodTypes(getContext(), getDescriptor())) {
        return success(); // No body, or a descriptor that verify() reports.
    }
    if (failed(verifyOnlyJvmOps(*this))) {
        return failure();
    }
    return isStackForm() ? verifyStackForm(*this) : verifySsaForm(*this);
}

} // namespace eco::jvm::ir

#define GET_OP_CLASSES
#include "JvmOps.cpp.inc"
