//===- JvmOps.cpp - the `jvm` dialect: op verifiers and definitions ---------===//
//
// The verifier rules of README.md ("Verifier rules"), in four groups:
//
//   * per-op rules (verify()): operand and result types against the op's
//     descriptor or table row, inline-operand ranges, stack-form-only ops
//     outside a stack-form method;
//   * member references (verifySymbolUses()): @"owner"::@member resolved FROM
//     THE MODULE (the nearest symbol table of an op in a method is its
//     jvm.class), checked when the owner is a jvm.class of the module, trusted
//     otherwise;
//   * structure (ClassOp, FieldOp, MethodOp verify()): access flags, special
//     methods, the `locals` table;
//   * the forms (MethodOp::verifyRegions()): SSA-form entry arguments and
//     uninitialised objects; the stack-form operand-stack discipline.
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

// Rejects a stack-form-only op outside a stack-form method.
LogicalResult requireStackForm(Operation *op) {
    MethodOp m = enclosingMethod(op);
    if (!m || !m.isStackForm()) {
        return op->emitOpError() << "is only valid in a stack-form jvm.method";
    }
    return success();
}

// The descriptor spelling of an expected type, for messages ("I", "Ljava/lang/String;").
std::string spell(Type t) {
    std::string d = descriptorOf(t);
    return d.empty() ? "?" : d;
}

// Checks that `value` may be passed where the descriptor expects `expected`.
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

// Checks that a result has exactly the descriptor's type.
LogicalResult checkResult(Operation *op, Type result, Type expected) {
    if (result != expected) {
        return op->emitOpError() << "result has type " << result << ", the descriptor says " << spell(expected);
    }
    return success();
}

// Checks the shape @"owner"::@member of a member reference.
LogicalResult checkMemberRef(Operation *op, SymbolRefAttr ref) {
    if (ref.getNestedReferences().size() != 1) {
        return op->emitOpError() << "expects a member reference @\"owner\"::@member, got " << ref;
    }
    return success();
}

llvm::StringRef ownerOf(SymbolRefAttr ref) { return ref.getRootReference().getValue(); }
llvm::StringRef memberOf(SymbolRefAttr ref) { return ref.getLeafReference().getValue(); }

// Checks a field descriptor and returns its value type.
FailureOr<Type> fieldType(Operation *op, llvm::StringRef desc) {
    Type t = valueTypeFromDescriptor(op->getContext(), desc);
    if (!t) {
        return op->emitOpError() << "malformed field descriptor '" << desc << "'";
    }
    return t;
}

// Checks a method descriptor and returns its types.
FailureOr<MethodTypes> methodTypes(Operation *op, llvm::StringRef desc) {
    std::string err;
    auto m = parseMethodTypes(op->getContext(), desc, &err);
    if (!m) {
        return op->emitOpError() << err;
    }
    return *m;
}

// Checks that a receiver may be used as an instance of `owner`.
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

// The methods of java/lang/Object (JDK 27), by name: its constructor and what every class inherits.
bool isObjectMethod(llvm::StringRef n) {
    return n == "<init>" || n == "equals" || n == "hashCode" || n == "toString" || n == "getClass" || n == "clone" ||
           n == "finalize" || n == "notify" || n == "notifyAll" || n == "wait";
}

// What a member reference resolved to.
struct Member {
    Operation *op = nullptr; // The jvm.field or jvm.method; null when not found or trusted.
    bool trusted = false;    // The owner (or a superclass on the way) is outside the module.
};

// Looks `name` up in module class `owner` and its module superclasses (and, for methods, their
// interfaces). A chain that leaves the module at a class other than java/lang/Object is trusted;
// one that reaches java/lang/Object without finding the member trusts only Object's own methods.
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

// The symbol check of one member reference: when the owner is a module class, the member must
// exist (in it or, unless a constructor, a module superclass), be a field or method as `want`,
// and have the descriptor and the staticness of the use.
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

// The owner of an invokeinterface must not be a module class that is not an interface, and the
// owner of the other invokes must not be a module interface (unless `itf`).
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

// Shared successor-operand implementation of the branches that carry none.
SuccessorOperands noSuccessorOperands(Operation *op) { return SuccessorOperands(MutableOperandRange(op, 0, 0)); }

} // namespace

ParseResult parseClassAccess(OpAsmParser &p, ClassAccessAttr &a) { return parseAccess(p, a, symbolizeClassAccess); }
ParseResult parseFieldAccess(OpAsmParser &p, FieldAccessAttr &a) { return parseAccess(p, a, symbolizeFieldAccess); }
ParseResult parseMethodAccess(OpAsmParser &p, MethodAccessAttr &a) { return parseAccess(p, a, symbolizeMethodAccess); }
void printClassAccess(OpAsmPrinter &p, Operation *, ClassAccessAttr a) { p << stringifyClassAccess(a.getValue()); }
void printFieldAccess(OpAsmPrinter &p, Operation *, FieldAccessAttr a) { p << stringifyFieldAccess(a.getValue()); }
void printMethodAccess(OpAsmPrinter &p, Operation *, MethodAccessAttr a) { p << stringifyMethodAccess(a.getValue()); }

// ========== Constants ==========

OpFoldResult IConstOp::fold(FoldAdaptor) { return getValueAttr(); }
OpFoldResult LConstOp::fold(FoldAdaptor) { return getValueAttr(); }
OpFoldResult FConstOp::fold(FoldAdaptor) { return getValueAttr(); }
OpFoldResult DConstOp::fold(FoldAdaptor) { return getValueAttr(); }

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

LogicalResult LdcMethodTypeOp::verify() { return methodTypes(*this, getDescriptor()); }

// ========== Locals and the operand stack ==========

namespace {

// The type of local `index` of the enclosing stack-form method, after checking the index.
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

LogicalResult LoadOp::verify() {
    auto lt = localType(*this, getLocal());
    if (failed(lt)) {
        return failure();
    }
    Type rt = getType();
    if (rt == *lt) {
        return success();
    }
    // The receiver of an instance <init> is uninitializedThis until the super or this
    // constructor runs.
    MethodOp m = enclosingMethod(*this);
    auto u = dyn_cast<UninitType>(rt);
    if (u && getLocal() == 0 && !m.isStatic() && m.getSymName() == "<init>" && isRefTo(*lt, u.getClassName())) {
        return success();
    }
    return emitOpError() << "local " << getLocal() << " holds " << *lt << ", the load says " << rt;
}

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

LogicalResult DupOp::verify() { return requireStackForm(*this); }
LogicalResult Dup2Op::verify() { return requireStackForm(*this); }
LogicalResult DupX1Op::verify() { return requireStackForm(*this); }
LogicalResult SwapOp::verify() { return requireStackForm(*this); }
LogicalResult PopOp::verify() { return requireStackForm(*this); }
LogicalResult Pop2Op::verify() { return requireStackForm(*this); }
LogicalResult FallthroughOp::verify() { return requireStackForm(*this); }

// ========== Arrays (the C++ half of the table rows for aaload / aastore) ==========

LogicalResult AALoadOp::verify() {
    Type e = cast<ArrayType>(getX0().getType()).getElementType();
    if (getR0().getType() != e) {
        return emitOpError() << "result has type " << getR0().getType() << ", the array holds " << e;
    }
    return success();
}

LogicalResult AAStoreOp::verify() {
    Type e = cast<ArrayType>(getX0().getType()).getElementType();
    return checkValue(*this, getX2().getType(), e, "stored value");
}

LogicalResult ANewArrayOp::verify() {
    Type e = cast<ArrayType>(getType()).getElementType();
    if (!isReference(e)) {
        return emitOpError() << "anewarray makes arrays of references; use jvm.newarray for " << e;
    }
    return success();
}

LogicalResult NewArrayOp::verify() {
    if (isReference(cast<ArrayType>(getType()).getElementType())) {
        return emitOpError() << "newarray makes arrays of primitives; use jvm.anewarray";
    }
    return success();
}

// ========== Fields ==========

LogicalResult GetStaticOp::verify() {
    if (failed(checkMemberRef(*this, getField()))) {
        return failure();
    }
    auto t = fieldType(*this, getDescriptor());
    return failed(t) ? failure() : checkResult(*this, getType(), *t);
}

LogicalResult PutStaticOp::verify() {
    if (failed(checkMemberRef(*this, getField()))) {
        return failure();
    }
    auto t = fieldType(*this, getDescriptor());
    return failed(t) ? failure() : checkValue(*this, getValue().getType(), *t, "stored value");
}

LogicalResult GetFieldOp::verify() {
    if (failed(checkMemberRef(*this, getField())) || failed(checkReceiver(*this, getObject(), ownerOf(getField())))) {
        return failure();
    }
    auto t = fieldType(*this, getDescriptor());
    return failed(t) ? failure() : checkResult(*this, getType(), *t);
}

LogicalResult PutFieldOp::verify() {
    if (failed(checkMemberRef(*this, getField())) || failed(checkReceiver(*this, getObject(), ownerOf(getField())))) {
        return failure();
    }
    auto t = fieldType(*this, getDescriptor());
    return failed(t) ? failure() : checkValue(*this, getValue().getType(), *t, "stored value");
}

LogicalResult GetStaticOp::verifySymbolUses(SymbolTableCollection &st) {
    return checkMemberUse<FieldOp>(*this, st, getField(), getDescriptor(), true);
}
LogicalResult PutStaticOp::verifySymbolUses(SymbolTableCollection &st) {
    return checkMemberUse<FieldOp>(*this, st, getField(), getDescriptor(), true);
}
LogicalResult GetFieldOp::verifySymbolUses(SymbolTableCollection &st) {
    return checkMemberUse<FieldOp>(*this, st, getField(), getDescriptor(), false);
}
LogicalResult PutFieldOp::verifySymbolUses(SymbolTableCollection &st) {
    return checkMemberUse<FieldOp>(*this, st, getField(), getDescriptor(), false);
}

// ========== Invokes ==========

LogicalResult InvokeStaticOp::verify() { return verifyInvoke(*this, false); }
LogicalResult InvokeVirtualOp::verify() { return verifyInvoke(*this, true); }
LogicalResult InvokeSpecialOp::verify() { return verifyInvoke(*this, true); }
LogicalResult InvokeInterfaceOp::verify() { return verifyInvoke(*this, true); }

LogicalResult InvokeStaticOp::verifySymbolUses(SymbolTableCollection &st) {
    if (failed(checkInterfaceOwner(*this, getCallee(), getItf()))) {
        return failure();
    }
    return checkMemberUse<MethodOp>(*this, st, getCallee(), getDescriptor(), true);
}
LogicalResult InvokeVirtualOp::verifySymbolUses(SymbolTableCollection &st) {
    if (failed(checkInterfaceOwner(*this, getCallee(), false))) {
        return failure();
    }
    return checkMemberUse<MethodOp>(*this, st, getCallee(), getDescriptor(), false);
}
LogicalResult InvokeSpecialOp::verifySymbolUses(SymbolTableCollection &st) {
    if (failed(checkInterfaceOwner(*this, getCallee(), getItf()))) {
        return failure();
    }
    return checkMemberUse<MethodOp>(*this, st, getCallee(), getDescriptor(), false);
}
LogicalResult InvokeInterfaceOp::verifySymbolUses(SymbolTableCollection &st) {
    if (failed(checkInterfaceOwner(*this, getCallee(), true))) {
        return failure();
    }
    return checkMemberUse<MethodOp>(*this, st, getCallee(), getDescriptor(), false);
}

namespace {

// Is `v` the receiver of the enclosing instance method: entry-block argument 0 (SSA form) or a
// load of local 0 (stack form)?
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
        // Only the `this` of an <init> of class C may run C's superclass constructor.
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

LogicalResult InvokeSpecialInitOp::verifySymbolUses(SymbolTableCollection &st) {
    return checkMemberUse<MethodOp>(*this, st, getCtor(), getDescriptor(), false);
}

// ========== Control flow ==========

LogicalResult IfACmpOp::verify() {
    if (getCond() != Cond::eq && getCond() != Cond::ne) {
        return emitOpError() << "compares references only for eq or ne";
    }
    return success();
}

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

SuccessorOperands GotoOp::getSuccessorOperands(unsigned) { return SuccessorOperands(getDestOperandsMutable()); }
Block *GotoOp::getSuccessorForOperands(ArrayRef<Attribute>) { return getDest(); }
// `lhs` is the operand's type, `rhs` the block argument's.
bool GotoOp::areTypesCompatible(Type lhs, Type rhs) {
    return lhs == rhs || (isReference(lhs) && isRefTo(rhs, "java/lang/Object"));
}
SuccessorOperands FallthroughOp::getSuccessorOperands(unsigned) { return noSuccessorOperands(*this); }
SuccessorOperands IfOp::getSuccessorOperands(unsigned) { return noSuccessorOperands(*this); }
SuccessorOperands IfICmpOp::getSuccessorOperands(unsigned) { return noSuccessorOperands(*this); }
SuccessorOperands IfACmpOp::getSuccessorOperands(unsigned) { return noSuccessorOperands(*this); }
SuccessorOperands IfNullOp::getSuccessorOperands(unsigned) { return noSuccessorOperands(*this); }
SuccessorOperands IfNonNullOp::getSuccessorOperands(unsigned) { return noSuccessorOperands(*this); }
SuccessorOperands TableSwitchOp::getSuccessorOperands(unsigned) { return noSuccessorOperands(*this); }
SuccessorOperands LookupSwitchOp::getSuccessorOperands(unsigned) { return noSuccessorOperands(*this); }

// ========== Module structure ==========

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

LogicalResult FieldOp::verify() { return fieldType(*this, getDescriptor()); }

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
    // The table starts with the receiver and the parameters, at their exact types.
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

// Every op of a method body is a jvm op (both forms).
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

// SSA form: the entry block's arguments are the receiver and the parameters at their exact types
// (the receiver of an instance <init> is !jvm.uninit until its super call), and every
// uninitialised object is used exactly once, as the receiver of a jvm.invokespecial_init.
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

// Stack form: no block arguments; in each block every op's operands are exactly the top of the
// simulated operand stack, in operand order, and are popped; each result is pushed and used
// exactly once; the stack is empty after the terminator; the successor a block falls through to
// (jvm.fallthrough, the not-taken edge of a conditional branch) is the next block.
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

LogicalResult MethodOp::verifyRegions() {
    if (getBody().empty() || !parseMethodTypes(getContext(), getDescriptor())) {
        return success(); // Abstract, or reported by verify().
    }
    if (failed(verifyOnlyJvmOps(*this))) {
        return failure();
    }
    return isStackForm() ? verifyStackForm(*this) : verifySsaForm(*this);
}

} // namespace eco::jvm::ir

#define GET_OP_CLASSES
#include "JvmOps.cpp.inc"
