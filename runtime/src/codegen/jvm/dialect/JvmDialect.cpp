#include "JvmDialect.h"

#include "mlir/IR/Builders.h"
#include "mlir/IR/DialectImplementation.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/TypeSwitch.h"

using namespace mlir;

#include "JvmDialect.cpp.inc"
#include "JvmEnums.cpp.inc"

#define GET_TYPEDEF_CLASSES
#include "JvmTypes.cpp.inc"

#include "JvmInterfaces.cpp.inc"

namespace eco::jvm::ir {

/// Registers every type and op generated from JvmDialect.td and JvmOps.td.
void JvmDialect::initialize() {
    addTypes<
#define GET_TYPEDEF_LIST
#include "JvmTypes.cpp.inc"
        >();
    addOperations<
#define GET_OP_LIST
#include "JvmOps.cpp.inc"
        >();
}

// ========== Types ==========

namespace {

/// Returns whether `n` has the shape of an internal class name such as `java/lang/Object`: one or more non-empty
/// segments separated by `/`, without `.`, `;` or `[`. Nothing else about the characters is checked.
bool validInternalName(llvm::StringRef n) {
    return !n.empty() && n.find_first_of(".;[") == llvm::StringRef::npos && !n.starts_with("/") &&
           !n.ends_with("/") && !n.contains("//");
}

} // namespace

/// Refuses a class name that is not shaped like an internal name.
LogicalResult RefType::verify(llvm::function_ref<InFlightDiagnostic()> emitError, llvm::StringRef class_name) {
    if (!validInternalName(class_name)) {
        return emitError() << "!jvm.ref needs an internal class name (like \"java/lang/Object\"), not \""
                           << class_name << "\"";
    }
    return success();
}

/// Refuses a class name that is not shaped like an internal name.
LogicalResult UninitType::verify(llvm::function_ref<InFlightDiagnostic()> emitError, llvm::StringRef class_name) {
    if (!validInternalName(class_name)) {
        return emitError() << "!jvm.uninit needs an internal class name, not \"" << class_name << "\"";
    }
    return success();
}

/// Refuses an element type that an array cannot have, as `isArrayElementType` tells.
LogicalResult ArrayType::verify(llvm::function_ref<InFlightDiagnostic()> emitError, Type element) {
    if (!isArrayElementType(element)) {
        return emitError() << "!jvm.array element must be i1, i8, ui16, i16, i32, i64, f32, f64 or a "
                              "reference, not "
                           << element;
    }
    return success();
}

// ========== Dialect attributes ==========

/// Checks an attribute whose name starts with `jvm.` and that is not one of the op's own. There are three, and any
/// other name is an error:
///
///   * `jvm.main_class`, a string on the module, names the program's main class. That must be a `jvm.class` of the
///     module with a `public static` method `main([Ljava/lang/String;)V`.
///   * `jvm.remat` and `jvm.sink`, unit attributes on a `jvm` op with at most one result, are hints to the pass that
///     puts methods in stack form. The first says that the value may be computed again at each use, the second that the
///     op may be moved to its only use. Only their form is checked here, not whether they are justified.
LogicalResult JvmDialect::verifyOperationAttribute(Operation *op, NamedAttribute attr) {
    llvm::StringRef attr_name = attr.getName().getValue();
    if (attr_name == "jvm.remat" || attr_name == "jvm.sink") {
        if (!isa<UnitAttr>(attr.getValue()) || op->getNumResults() > 1 || !isa<JvmDialect>(op->getDialect())) {
            return op->emitError() << "'" << attr_name << "' is a unit attribute of a jvm op with at most one result";
        }
        return success();
    }
    if (attr_name != "jvm.main_class") {
        return op->emitError() << "unknown jvm dialect attribute '" << attr.getName().getValue() << "'";
    }
    auto module = dyn_cast<ModuleOp>(op);
    auto name = dyn_cast<StringAttr>(attr.getValue());
    if (!module || !name) {
        return op->emitError() << "'jvm.main_class' is a string attribute of the module";
    }
    auto cls = dyn_cast_or_null<ClassOp>(SymbolTable::lookupSymbolIn(module, name));
    if (!cls) {
        return op->emitError() << "'jvm.main_class' names \"" << name.getValue()
                               << "\", which is not a jvm.class of the module";
    }
    auto main = dyn_cast_or_null<MethodOp>(SymbolTable::lookupSymbolIn(cls, "main"));
    MethodAccess ps = MethodAccess::Public | MethodAccess::Static;
    if (!main || main.getDescriptor() != "([Ljava/lang/String;)V" || (main.getAccess() & ps) != ps) {
        return op->emitError() << "'jvm.main_class' \"" << name.getValue()
                               << "\" has no public static main([Ljava/lang/String;)V";
    }
    return success();
}

// ========== Type predicates ==========

bool isReference(Type t) { return isa<RefType, ArrayType>(t); }

bool isValueType(Type t) {
    return t.isSignlessInteger(32) || t.isSignlessInteger(64) || t.isF32() || t.isF64() || isReference(t);
}

bool isCategory1(Type t) {
    return t.isSignlessInteger(32) || t.isF32() || isReference(t) || isa<UninitType>(t);
}

bool isArrayElementType(Type t) {
    return isValueType(t) || t.isSignlessInteger(1) || t.isSignlessInteger(8) || t.isSignlessInteger(16) ||
           t.isUnsignedInteger(16);
}

bool isArrayOf(Type t, ElemKind kind) {
    auto a = dyn_cast<ArrayType>(t);
    if (!a) {
        return false;
    }
    Type e = a.getElementType();
    switch (kind) {
    case ElemKind::Int:
        return e.isSignlessInteger(32);
    case ElemKind::Long:
        return e.isSignlessInteger(64);
    case ElemKind::Float:
        return e.isF32();
    case ElemKind::Double:
        return e.isF64();
    case ElemKind::Ref:
        return isReference(e);
    case ElemKind::ByteOrBoolean:
        return e.isSignlessInteger(8) || e.isSignlessInteger(1);
    case ElemKind::Char:
        return e.isUnsignedInteger(16);
    case ElemKind::Short:
        return e.isSignlessInteger(16);
    }
    return false;
}

bool isRefTo(Type t, llvm::StringRef class_name) {
    auto r = dyn_cast<RefType>(t);
    return r && r.getClassName() == class_name;
}

// ========== Types and descriptors ==========

std::optional<JType> computationalType(Type t) {
    if (t.isSignlessInteger(32)) {
        return JType::Int;
    }
    if (t.isSignlessInteger(64)) {
        return JType::Long;
    }
    if (t.isF32()) {
        return JType::Float;
    }
    if (t.isF64()) {
        return JType::Double;
    }
    if (isReference(t) || isa<UninitType>(t)) {
        return JType::Ref;
    }
    return std::nullopt;
}

std::string descriptorOf(Type t) {
    if (t.isSignlessInteger(32)) {
        return "I";
    }
    if (t.isSignlessInteger(64)) {
        return "J";
    }
    if (t.isF32()) {
        return "F";
    }
    if (t.isF64()) {
        return "D";
    }
    if (t.isSignlessInteger(1)) {
        return "Z";
    }
    if (t.isSignlessInteger(8)) {
        return "B";
    }
    if (t.isUnsignedInteger(16)) {
        return "C";
    }
    if (t.isSignlessInteger(16)) {
        return "S";
    }
    if (auto r = dyn_cast<RefType>(t)) {
        return "L" + r.getClassName().str() + ";";
    }
    if (auto a = dyn_cast<ArrayType>(t)) {
        std::string e = descriptorOf(a.getElementType());
        return e.empty() ? "" : "[" + e;
    }
    return "";
}

std::string classConstantOf(Type t) {
    if (auto r = dyn_cast<RefType>(t)) {
        return r.getClassName().str();
    }
    if (auto u = dyn_cast<UninitType>(t)) {
        return u.getClassName().str();
    }
    if (isa<ArrayType>(t)) {
        return descriptorOf(t);
    }
    return "";
}

Type elementTypeFromDescriptor(MLIRContext *ctx, llvm::StringRef desc, llvm::StringRef *rest) {
    if (desc.empty()) {
        return {};
    }
    Builder b(ctx);
    Type t;
    llvm::StringRef after = desc.drop_front();
    switch (desc.front()) {
    case 'Z':
        t = b.getI1Type();
        break;
    case 'B':
        t = b.getIntegerType(8);
        break;
    case 'C':
        t = IntegerType::get(ctx, 16, IntegerType::Unsigned);
        break;
    case 'S':
        t = b.getIntegerType(16);
        break;
    case 'I':
        t = b.getI32Type();
        break;
    case 'J':
        t = b.getI64Type();
        break;
    case 'F':
        t = b.getF32Type();
        break;
    case 'D':
        t = b.getF64Type();
        break;
    case 'L': {
        size_t semi = desc.find(';');
        if (semi == llvm::StringRef::npos) {
            return {};
        }
        llvm::StringRef name = desc.slice(1, semi);
        if (!validInternalName(name)) {
            return {};
        }
        t = RefType::get(ctx, name);
        after = desc.drop_front(semi + 1);
        break;
    }
    case '[': {
        llvm::StringRef inner_rest;
        Type e = elementTypeFromDescriptor(ctx, desc.drop_front(), &inner_rest);
        if (!e) {
            return {};
        }
        t = ArrayType::get(ctx, e);
        after = inner_rest;
        break;
    }
    default:
        return {};
    }
    if (rest) {
        *rest = after;
    }
    return t;
}

Type valueTypeFromDescriptor(MLIRContext *ctx, llvm::StringRef desc) {
    llvm::StringRef rest;
    Type t = elementTypeFromDescriptor(ctx, desc, &rest);
    if (!t || !rest.empty()) {
        return {};
    }
    if (t.isSignlessInteger(1) || t.isSignlessInteger(8) || t.isSignlessInteger(16) || t.isUnsignedInteger(16)) {
        return IntegerType::get(ctx, 32);
    }
    return t;
}

Type typeFromClassConstant(MLIRContext *ctx, llvm::StringRef name) {
    if (name.starts_with("[")) {
        return valueTypeFromDescriptor(ctx, name);
    }
    if (!validInternalName(name)) {
        return {};
    }
    return RefType::get(ctx, name);
}

Type typeOfDescType(MLIRContext *ctx, const DescType &d) {
    Builder b(ctx);
    switch (d.type) {
    case JType::Int:
        return b.getI32Type();
    case JType::Long:
        return b.getI64Type();
    case JType::Float:
        return b.getF32Type();
    case JType::Double:
        return b.getF64Type();
    case JType::Ref:
        return typeFromClassConstant(ctx, d.ref_class);
    case JType::Void:
        return {};
    }
    return {};
}

std::optional<MethodTypes> parseMethodTypes(MLIRContext *ctx, llvm::StringRef desc, std::string *error) {
    Result<MethodSig> sig = parseMethodDescriptor(std::string_view(desc.data(), desc.size()));
    if (!sig) {
        if (error) {
            *error = sig.error().message;
        }
        return std::nullopt;
    }
    MethodTypes m;
    for (const DescType &p : sig->params) {
        Type t = typeOfDescType(ctx, p);
        if (!t) {
            if (error) {
                *error = "malformed method descriptor '" + desc.str() + "'";
            }
            return std::nullopt;
        }
        m.params.push_back(t);
    }
    if (sig->result.type != JType::Void) {
        m.result = typeOfDescType(ctx, sig->result);
        if (!m.result) {
            if (error) {
                *error = "malformed method descriptor '" + desc.str() + "'";
            }
            return std::nullopt;
        }
    }
    return m;
}

// ========== Assignability ==========

Operation *lookupModuleClass(Operation *scope, llvm::StringRef name) {
    if (!scope) {
        return nullptr;
    }
    auto module = isa<ModuleOp>(scope) ? cast<ModuleOp>(scope) : scope->getParentOfType<ModuleOp>();
    if (!module) {
        return nullptr;
    }
    Operation *found = SymbolTable::lookupSymbolIn(module, StringAttr::get(scope->getContext(), name));
    return isa_and_nonnull<ClassOp>(found) ? found : nullptr;
}

namespace {

/// Returns whether class `from` is assignable to class or interface `to`, both internal names, by the rules for classes
/// that `isAssignable` gives. `depth` is the number of steps taken so far, 0 for a first call. Its limit ends the
/// search when declared superclasses or interfaces form a cycle.
bool classAssignable(llvm::StringRef from, llvm::StringRef to, Operation *scope, int depth) {
    if (from == to || to == "java/lang/Object") {
        return true;
    }
    if (from == "java/lang/Object" || depth > 64) {
        return false;
    }
    auto cls = dyn_cast_or_null<ClassOp>(lookupModuleClass(scope, from));
    if (!cls) {
        return true; // Outside the module: its hierarchy is the JVM's to check.
    }
    for (Attribute a : cls.getInterfaces()) {
        llvm::StringRef i = cast<StringAttr>(a).getValue();
        // Not trusted when outside the module, or one such interface would make the class assignable to everything.
        if (i == to || (lookupModuleClass(scope, i) && classAssignable(i, to, scope, depth + 1))) {
            return true;
        }
    }
    return classAssignable(cls.getSuperName(), to, scope, depth + 1);
}

} // namespace

bool isAssignable(Type from, Type to, Operation *scope) {
    if (from == to) {
        return true;
    }
    if (!isReference(from) || !isReference(to)) {
        return false;
    }
    if (auto tr = dyn_cast<RefType>(to)) {
        llvm::StringRef t = tr.getClassName();
        if (t == "java/lang/Object") {
            return true;
        }
        if (isa<ArrayType>(from)) {
            return t == "java/lang/Cloneable" || t == "java/io/Serializable";
        }
        return classAssignable(cast<RefType>(from).getClassName(), t, scope, 0);
    }
    auto fa = dyn_cast<ArrayType>(from);
    if (!fa) {
        return false;
    }
    Type fe = fa.getElementType();
    Type te = cast<ArrayType>(to).getElementType();
    if (isReference(fe) && isReference(te)) {
        return isAssignable(fe, te, scope);
    }
    return fe == te;
}

} // namespace eco::jvm::ir
