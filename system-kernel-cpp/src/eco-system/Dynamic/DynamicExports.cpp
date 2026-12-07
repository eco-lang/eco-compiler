//===- DynamicExports.cpp - C exports of Eco.Kernel.Dynamic ----------------===//
//
// The native kernel behind eco/system's `Dynamic` and `Dynamic.Type` (plans/dynamic.md), over the runtime's
// Dynamic object (allocator/DynamicHeap.hpp) and type-graph readers (allocator/TypeGraph.hpp).
//
// The kernels return only Ints, Strings, Bools, Lists of them, Dynamics and Witnesses; Elm code
// (`Dynamic.Internal`'s callers) builds `Shape`, `TypeDesc`, `Result` and `Error` from them, so nothing here
// depends on how a type declared in the package is laid out (FORBID_IO_001's rule for eco/system).
//
// `from` and `witnessFor` take the type id the compiler passes after the Elm arguments, through their
// `_typed` symbols, as `Debug.toString` does (`Elm_Kernel_Debug_toString_typed`); the plain symbols exist for
// the ABI and are never called (the compiler calls these kernels only from `Dynamic.Internal`'s wrappers).
//
// The kind codes must match `Dynamic.Internal.kInt` ... `kVar`.
//
//===----------------------------------------------------------------------===//

#include "eco-system/Core/Core.hpp"
#include "allocator/DynamicHeap.hpp"
#include "allocator/RootedSlots.hpp"
#include "allocator/RuntimeExports.h"
#include "allocator/StringOps.hpp"
#include "allocator/TypeGraph.hpp"

#include <string>
#include <vector>

using namespace Eco::System;
using Elm::EcoBuiltin;
using Elm::EcoPrimKind;
using Elm::EcoTypeKind;
namespace tg = Elm::tg;
namespace dyn = Elm::dyn;

namespace {

enum KindCode : int64_t {
    kInt = 0, kFloat = 1, kChar = 2, kString = 3, kBool = 4, kUnit = 5, kList = 6, kArray = 7, kDict = 8,
    kSet = 9, kTuple = 10, kRecord = 11, kCustom = 12, kFunction = 13, kOpaque = 14, kVar = 15,
};

// Returns whether the custom-kind type `id` is read as opaque: a kernel type, or one of the types Dynamic
// doesn't take apart.
bool opaqueCustom(uint32_t id) {
    EcoBuiltin b = tg::builtinOf(id);
    if (b == EcoBuiltin::JsonValue || b == EcoBuiltin::Dynamic || b == EcoBuiltin::Witness ||
        b == EcoBuiltin::Type || b == EcoBuiltin::Bytes || tg::isOpaque(id))
        return true;
    const Elm::EcoTypeInfo& t = tg::info(id);
    return t.kind != EcoTypeKind::Nullable && t.data.custom.ctor_count == 0;
}

int64_t kindCode(uint32_t id) {
    if (!tg::valid(id)) return kVar;
    const Elm::EcoTypeInfo& t = tg::info(id);
    switch (t.kind) {
    case EcoTypeKind::Primitive:
        switch (t.data.primitive.prim_kind) {
        case EcoPrimKind::Int: return kInt;
        case EcoPrimKind::Float: return kFloat;
        case EcoPrimKind::Char: return kChar;
        case EcoPrimKind::Bool: return kBool;
        case EcoPrimKind::String: return kString;
        case EcoPrimKind::Unit: return kUnit;
        }
        return kOpaque;
    case EcoTypeKind::List: return kList;
    case EcoTypeKind::Tuple: return kTuple;
    case EcoTypeKind::Record: return kRecord;
    case EcoTypeKind::Function: return kFunction;
    case EcoTypeKind::Polymorphic: return kVar;
    case EcoTypeKind::Custom:
    case EcoTypeKind::Wrapper:
    case EcoTypeKind::Nullable:
    case EcoTypeKind::Tagged:
        switch (tg::builtinOf(id)) {
        case EcoBuiltin::Dict: return kDict;
        case EcoBuiltin::Set: return kSet;
        case EcoBuiltin::Array: return kArray;
        default: break;
        }
        return opaqueCustom(id) ? kOpaque : kCustom;
    }
    return kVar;
}

// Appends the name of the type `id` to `out`, in parentheses when `nested` and it has arguments or arrows.
void appendTypeName(uint32_t id, std::string& out, bool nested, int depth) {
    if (depth > 32) {
        out += "...";
        return;
    }
    if (!tg::valid(id)) {
        out += "a";
        return;
    }
    const Elm::EcoTypeInfo& t = tg::info(id);
    switch (t.kind) {
    case EcoTypeKind::Primitive:
        switch (t.data.primitive.prim_kind) {
        case EcoPrimKind::Int: out += "Int"; return;
        case EcoPrimKind::Float: out += "Float"; return;
        case EcoPrimKind::Char: out += "Char"; return;
        case EcoPrimKind::Bool: out += "Bool"; return;
        case EcoPrimKind::String: out += "String"; return;
        case EcoPrimKind::Unit: out += "()"; return;
        }
        return;
    case EcoTypeKind::Polymorphic: out += "a"; return;
    case EcoTypeKind::List:
        if (nested) out += "(";
        out += "List ";
        appendTypeName(t.data.list.elem_type_id, out, true, depth + 1);
        if (nested) out += ")";
        return;
    case EcoTypeKind::Tuple:
        out += "( ";
        for (uint32_t i = 0; i < t.data.tuple.arity; ++i) {
            if (i > 0) out += ", ";
            appendTypeName(tg::fieldType(t.data.tuple.first_field + i), out, false, depth + 1);
        }
        out += " )";
        return;
    case EcoTypeKind::Record: {
        if (t.data.record.field_count == 0) {
            out += "{}";
            return;
        }
        out += "{ ";
        for (uint32_t k = 0; k < t.data.record.field_count; ++k) {
            if (k > 0) out += ", ";
            uint32_t slot = tg::recordSlotInNameOrder(id, k);
            const char* n = tg::fieldName(t.data.record.first_field + slot);
            out += n ? n : "?";
            out += " : ";
            appendTypeName(tg::fieldType(t.data.record.first_field + slot), out, false, depth + 1);
        }
        out += " }";
        return;
    }
    case EcoTypeKind::Function: {
        const Elm::EcoTypeGraph* g = tg::graph();
        if (nested) out += "(";
        for (uint32_t i = 0; i < t.data.function.arg_count; ++i) {
            uint32_t at = t.data.function.first_arg_type + i;
            uint32_t a = (g->function_arg_type_ids && at < g->function_arg_type_count) ? g->function_arg_type_ids[at]
                                                                                       : tg::kNoType;
            bool argIsFn = tg::valid(a) && tg::info(a).kind == EcoTypeKind::Function;
            appendTypeName(a, out, argIsFn, depth + 1);
            out += " -> ";
        }
        appendTypeName(t.data.function.result_type_id, out, false, depth + 1);
        if (nested) out += ")";
        return;
    }
    case EcoTypeKind::Custom:
    case EcoTypeKind::Wrapper:
    case EcoTypeKind::Nullable:
    case EcoTypeKind::Tagged: {
        const char* n = tg::typeName(id);
        uint32_t nargs = tg::typeArgCount(id);
        bool parens = nested && nargs > 0;
        if (parens) out += "(";
        out += n ? n : "<unknown>";
        for (uint32_t i = 0; i < nargs; ++i) {
            out += " ";
            appendTypeName(tg::typeArg(id, i), out, true, depth + 1);
        }
        if (parens) out += ")";
        return;
    }
    }
}

// The constructors of the custom type `id` as (name, argument types), in declaration order as far as the
// table says (by tag; a Nullable type's two by its null word).
struct CtorDesc {
    const char* name;
    std::vector<uint32_t> args;
};

std::vector<CtorDesc> ctorsOf(uint32_t id) {
    std::vector<CtorDesc> out;
    if (!tg::valid(id)) return out;
    const Elm::EcoTypeInfo& t = tg::info(id);
    if (t.kind == EcoTypeKind::Nullable) {
        const auto& n = t.data.nullable;
        CtorDesc nullC{tg::string(n.null_name & 0xFFFFFu), {}};
        CtorDesc valueC{tg::string(n.value_name), {n.field_type_id}};
        // The null constructor is declared first when its null word is the null-cons word of index 0.
        bool nullFirst = (n.null_name & (1u << 20)) != 0 && ((n.null_name >> 21) & 0x3FFu) == 0;
        if (nullFirst) {
            out.push_back(nullC);
            out.push_back(valueC);
        } else {
            out.push_back(valueC);
            out.push_back(nullC);
        }
        return out;
    }
    if (t.kind != EcoTypeKind::Custom && t.kind != EcoTypeKind::Wrapper && t.kind != EcoTypeKind::Tagged) return out;
    for (uint32_t i = 0; i < t.data.custom.ctor_count; ++i) {
        const Elm::EcoCtorInfo* c = tg::ctorAt(t, i);
        if (!c) continue;
        CtorDesc d{tg::ctorName(c), {}};
        for (uint32_t f = 0; f < tg::ctorFieldCount(c); ++f) d.args.push_back(tg::ctorFieldType(c, f));
        out.push_back(d);
    }
    return out;
}

// The type arguments `typeArgs` gives for `id`.
std::vector<uint32_t> typeArgsOf(uint32_t id) {
    std::vector<uint32_t> out;
    if (!tg::valid(id)) return out;
    const Elm::EcoTypeInfo& t = tg::info(id);
    switch (t.kind) {
    case EcoTypeKind::List: out.push_back(t.data.list.elem_type_id); break;
    case EcoTypeKind::Tuple:
        for (uint32_t i = 0; i < t.data.tuple.arity; ++i) out.push_back(tg::fieldType(t.data.tuple.first_field + i));
        break;
    case EcoTypeKind::Custom:
    case EcoTypeKind::Wrapper:
    case EcoTypeKind::Nullable:
    case EcoTypeKind::Tagged:
        for (uint32_t i = 0; i < tg::typeArgCount(id); ++i) out.push_back(tg::typeArg(id, i));
        break;
    default: break;
    }
    return out;
}

// Copies the children of the Dynamic `d` (see `Dynamic.Internal.children`) into `elems` and `types`, without
// allocating on the Elm heap. Returns the view's form.
tg::Form collectChildren(HPointer d, Elm::alloc::RootedElems& elems, std::vector<uint32_t>& types) {
    tg::View v = tg::view(dyn::slotOf(d));
    auto add = [&](const tg::Slot& s) {
        Elm::Unboxable u;
        std::memcpy(&u, &s.bits, sizeof(u));
        elems.push(u, static_cast<Elm::u8>(s.kind));
        types.push_back(s.type);
    };
    switch (v.form) {
    case tg::Form::Tuple:
    case tg::Form::Record:
    case tg::Form::Ctor:
        for (uint32_t i = 0; i < v.count; ++i) add(tg::child(v, i));
        break;
    case tg::Form::List: {
        tg::ListCursor c(v);
        tg::Slot s;
        while (c.next(s)) add(s);
        break;
    }
    case tg::Form::Array: {
        tg::ArrayCursor c(v);
        tg::Slot s;
        while (c.next(s)) add(s);
        break;
    }
    case tg::Form::Dict:
    case tg::Form::Set: {
        tg::DictCursor c(v);
        tg::Slot k, val;
        while (c.next(k, val)) {
            add(k);
            if (v.form == tg::Form::Dict) add(val);
        }
        break;
    }
    default: break;
    }
    return v.form;
}

// Returns a new Dynamic for element `i` of `elems` at `types[i]`. A GC point.
HPointer dynamicOfElem(const Elm::alloc::RootedElems& elems, const std::vector<uint32_t>& types, size_t i) {
    Elm::Unboxable u = elems.get(i);
    tg::Slot s;
    std::memcpy(&s.bits, &u, sizeof(s.bits));
    s.kind = elems.kind(i);
    s.type = types[i];
    return dyn::dynamicOfSlot(s);
}

uint64_t stringOf(const std::string& s) { return enc(alloc::allocStringFromUTF8(s)); }

uint64_t stringList(const std::vector<std::string>& xs) {
    alloc::RootedSlots rooted(xs.size());
    for (const auto& x : xs) rooted.push(alloc::allocStringFromUTF8(x));
    return enc(alloc::listFromPointers(rooted));
}

uint64_t intList(const std::vector<uint32_t>& xs) {
    std::vector<Elm::i64> v;
    v.reserve(xs.size());
    for (uint32_t x : xs) v.push_back(x == tg::kNoType ? -1 : static_cast<Elm::i64>(x));
    return enc(alloc::listFromInts(v));
}

std::string elmString(uint64_t s) {
    HPointer h = dec(s);
    if (Elm::isConstantBits(Elm::hpBits(h))) return std::string();
    return Elm::StringOps::toStdString(Elm::Allocator::resolveFast(h));
}

}  // namespace

extern "C" {

/// `Dynamic.isSupported`: True natively.
uint64_t Eco_Kernel_Dynamic_isSupported() {
    ECO_KERNEL_GUARD(return enc(alloc::elmTrue());)
}

/// `from v` with the id of v's type, which the compiler passes (plans/dynamic.md).
uint64_t Eco_Kernel_Dynamic_from_typed(uint64_t v, int64_t typeId) {
    ECO_KERNEL_GUARD(return enc(dyn::makeDynamic(static_cast<uint32_t>(typeId), dec(v)));)
}

/// `from` called without a type id: the compiler only calls the typed symbol.
uint64_t Eco_Kernel_Dynamic_from(uint64_t v) {
    ECO_KERNEL_GUARD(
        (void)v;
        throw std::runtime_error("Dynamic.from called without a type id (the compiler must call "
                                 "Eco_Kernel_Dynamic_from_typed, through Dynamic.Internal.from)");
    )
}

/// `witnessFor ()` with the id of the witnessed type, which the compiler passes.
uint64_t Eco_Kernel_Dynamic_witnessFor_typed(uint64_t unit, int64_t typeId) {
    ECO_KERNEL_GUARD(
        (void)unit;
        return enc(dyn::makeWitness(static_cast<uint32_t>(typeId)));
    )
}

/// `witnessFor` called without a type id: the compiler only calls the typed symbol.
uint64_t Eco_Kernel_Dynamic_witnessFor(uint64_t unit) {
    ECO_KERNEL_GUARD(
        (void)unit;
        throw std::runtime_error("Dynamic.witness called without a type id (the compiler must call "
                                 "Eco_Kernel_Dynamic_witnessFor_typed, through Dynamic.Internal.witnessFor)");
    )
}

/// The type id of the Dynamic `d`.
int64_t Eco_Kernel_Dynamic_typeIdOf(uint64_t d) {
    ECO_KERNEL_GUARD(return static_cast<int64_t>(dyn::typeIdOf(dec(d)));)
}

/// The payload of the Dynamic `d`, every bit of its word; the caller unboxes it at its type.
uint64_t Eco_Kernel_Dynamic_unsafeValue(uint64_t d) {
    ECO_KERNEL_GUARD(return enc(dyn::payloadOf(dec(d)));)
}

/// The children of the Dynamic `d`, each a Dynamic of its own type (`Dynamic.Internal.children`).
uint64_t Eco_Kernel_Dynamic_children(uint64_t d) {
    ECO_KERNEL_GUARD(
        alloc::RootedElems elems;
        std::vector<uint32_t> types;
        collectChildren(dec(d), elems, types);
        alloc::RootedSlots out(elems.size());
        for (size_t i = 0; i < elems.size(); ++i) out.push(dynamicOfElem(elems, types, i));
        return enc(alloc::listFromPointers(out));
    )
}

/// Child `i` of the Dynamic `d`, or `d` itself when it has no such child.
uint64_t Eco_Kernel_Dynamic_childAt(int64_t i, uint64_t d) {
    ECO_KERNEL_GUARD(
        alloc::RootedElems elems;
        std::vector<uint32_t> types;
        collectChildren(dec(d), elems, types);
        if (i < 0 || static_cast<size_t>(i) >= elems.size()) return d;
        return enc(dynamicOfElem(elems, types, static_cast<size_t>(i)));
    )
}

/// The name-order index of the record field `name` of the Dynamic `d`, or -1.
int64_t Eco_Kernel_Dynamic_fieldIndex(uint64_t name, uint64_t d) {
    ECO_KERNEL_GUARD(
        std::string wanted = elmString(name);
        tg::View v = tg::view(dyn::slotOf(dec(d)));
        if (v.form != tg::Form::Record) return -1;
        for (uint32_t k = 0; k < v.count; ++k) {
            const char* n = tg::childName(v, k);
            if (n && wanted == n) return static_cast<int64_t>(k);
        }
        return -1;
    )
}

/// The constructor name of the custom-type value the Dynamic `d` holds, or "".
uint64_t Eco_Kernel_Dynamic_ctorNameOf(uint64_t d) {
    ECO_KERNEL_GUARD(
        tg::View v = tg::view(dyn::slotOf(dec(d)));
        std::string name = (v.form == tg::Form::Ctor && v.ctorName) ? v.ctorName : "";
        return stringOf(name);
    )
}

/// `Debug.toString` of the value the Dynamic `d` holds.
uint64_t Eco_Kernel_Dynamic_toString(uint64_t d) {
    ECO_KERNEL_GUARD(
        HPointer h = dec(d);
        uint32_t id = dyn::typeIdOf(h);
        return eco_value_to_string_typed(Elm::HPtr::fromHPointer(dyn::payloadOf(h)), static_cast<int64_t>(id)).toBits();
    )
}

/// The kind code of the type `id` (`Dynamic.Internal.kInt` ...).
int64_t Eco_Kernel_Dynamic_typeKind(int64_t id) {
    ECO_KERNEL_GUARD(return kindCode(static_cast<uint32_t>(id));)
}

/// The name of the type `id`, qualified, with its arguments.
uint64_t Eco_Kernel_Dynamic_typeName(int64_t id) {
    ECO_KERNEL_GUARD(
        std::string out;
        appendTypeName(static_cast<uint32_t>(id), out, false, 0);
        return stringOf(out);
    )
}

/// The type arguments of the type `id`.
uint64_t Eco_Kernel_Dynamic_typeArgs(int64_t id) {
    ECO_KERNEL_GUARD(return intList(typeArgsOf(static_cast<uint32_t>(id)));)
}

/// The field names of the record type `id`, in name order.
uint64_t Eco_Kernel_Dynamic_fieldNames(int64_t id) {
    ECO_KERNEL_GUARD(
        std::vector<std::string> names;
        uint32_t t = static_cast<uint32_t>(id);
        if (tg::valid(t) && tg::info(t).kind == EcoTypeKind::Record) {
            const Elm::EcoTypeInfo& info = tg::info(t);
            for (uint32_t k = 0; k < info.data.record.field_count; ++k) {
                const char* n = tg::fieldName(info.data.record.first_field + tg::recordSlotInNameOrder(t, k));
                names.push_back(n ? n : "");
            }
        }
        return stringList(names);
    )
}

/// The field types of the record type `id`, in name order.
uint64_t Eco_Kernel_Dynamic_fieldTypes(int64_t id) {
    ECO_KERNEL_GUARD(
        std::vector<uint32_t> types;
        uint32_t t = static_cast<uint32_t>(id);
        if (tg::valid(t) && tg::info(t).kind == EcoTypeKind::Record) {
            const Elm::EcoTypeInfo& info = tg::info(t);
            for (uint32_t k = 0; k < info.data.record.field_count; ++k)
                types.push_back(tg::fieldType(info.data.record.first_field + tg::recordSlotInNameOrder(t, k)));
        }
        return intList(types);
    )
}

/// The constructor names of the custom type `id`.
uint64_t Eco_Kernel_Dynamic_ctorNames(int64_t id) {
    ECO_KERNEL_GUARD(
        std::vector<std::string> names;
        for (const auto& c : ctorsOf(static_cast<uint32_t>(id))) names.push_back(c.name ? c.name : "");
        return stringList(names);
    )
}

/// The argument types of constructor `ctor` (an index into `ctorNames`) of the custom type `id`.
uint64_t Eco_Kernel_Dynamic_ctorArgs(int64_t id, int64_t ctor) {
    ECO_KERNEL_GUARD(
        std::vector<CtorDesc> cs = ctorsOf(static_cast<uint32_t>(id));
        std::vector<uint32_t> args;
        if (ctor >= 0 && static_cast<size_t>(ctor) < cs.size()) args = cs[static_cast<size_t>(ctor)].args;
        return intList(args);
    )
}

/// The argument types, then the result type, of the function type `id`.
uint64_t Eco_Kernel_Dynamic_functionArgs(int64_t id) {
    ECO_KERNEL_GUARD(
        std::vector<uint32_t> out;
        uint32_t t = static_cast<uint32_t>(id);
        if (tg::valid(t) && tg::info(t).kind == EcoTypeKind::Function) {
            const Elm::EcoTypeGraph* g = tg::graph();
            const auto& f = tg::info(t).data.function;
            for (uint32_t i = 0; i < f.arg_count; ++i) {
                uint32_t at = f.first_arg_type + i;
                out.push_back((g->function_arg_type_ids && at < g->function_arg_type_count) ? g->function_arg_type_ids[at]
                                                                                          : tg::kNoType);
            }
            out.push_back(f.result_type_id);
        }
        return intList(out);
    )
}

}  // extern "C"
