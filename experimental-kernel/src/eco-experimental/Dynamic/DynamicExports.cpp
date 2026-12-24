//===- DynamicExports.cpp - C exports of Eco.Kernel.Dynamic ----------------===//
//
// An Elm program using the type `Dynamic` of eco/experimental holds a value whose type it finds out only at run time.
// Neither Elm code nor the value itself can say what that type is. These kernels answer the program's questions, by
// reading the value together with its type's entry in the type graph, the runtime's table of the program's types
// (`TypeGraph.hpp`).
//
// A type is named by its *type id*, its index in the type graph. A `Dynamic` is a heap object that holds a value, its
// *payload*, and the payload's type id. A `Witness` holds a type id alone. `DynamicHeap.hpp` defines both layouts.
//
// Apart from `isSupported`, the kernels fall into three groups:
//
//   - `from` and `witnessFor` make a Dynamic and a Witness. The type id is not an argument in Elm: the compiler adds
//     it after the Elm argument and calls a symbol whose name contains `_typed`. It can do so only for a direct call,
//     so Elm code uses these two through the wrappers in `Dynamic.Internal`. Calling `from` or `witnessFor` by the
//     symbol without `_typed` ends the process with a message.
//   - Those that take a Dynamic read it. `children`, `childAt`, `fieldIndex` and `ctorNameOf` look at one level of its
//     payload.
//   - Those that take a type id describe the type. An id that is not in the graph is treated as a type variable.
//
// `children`, `childAt`, `fieldIndex` and `ctorNameOf` go by `tg::view`, which normally reads a `Hash.Hashed` as the
// value inside it.
//
// Two numberings appear here and must not be confused. A *slot kind* says how a word is stored: 0 a heap word, 1 a raw
// Int, 2 a raw Float, 3 a raw Char. A *kind code* (`KindCode`) says what sort of type a type id names.
//
// Elm code builds the package's own types, such as `Shape` and `TypeDesc`, from what the kernels return. The only
// value of a type declared in the package that is built here, other than a Dynamic, is a Witness, so nothing else here
// depends on how the compiler lays out the package's types.
//
// A raw Int, Float or Char stays raw in a Dynamic. `from` and `unsafeValue` therefore have variants with the suffixes
// `_Int`, `_Float` and `_Char`, and the compiler calls one where the value is raw at the call. The value's type can
// also be a custom type, since the compiler can store a type such as `type UserId = UserId Int` as the raw Int.
//
// Every export runs in `ECO_KERNEL_GUARD`, so a C++ exception ends the process with a message.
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

/// What sort of type a type id names, as Elm code sees it.
///
/// `Dynamic.Internal` has the same numbers under the same names, and the two must be kept equal by hand. Unlike
/// `EcoTypeKind`, the codes do not show how the compiler represents a custom type, and they set apart the primitives
/// and elm/core's Array, Dict and Set. `kOpaque` is a custom type, other than those three, for which `opaqueCustom`
/// returns true, or a primitive of a kind not listed in `EcoPrimKind`. `kVar` is a type variable or an id that is not
/// in the graph.
enum KindCode : int64_t {
    kInt = 0, kFloat = 1, kChar = 2, kString = 3, kBool = 4, kUnit = 5, kList = 6, kArray = 7, kDict = 8,
    kSet = 9, kTuple = 10, kRecord = 11, kCustom = 12, kFunction = 13, kOpaque = 14, kVar = 15,
};

/// Returns whether the custom type `id` has the kind code `kOpaque`, if it is not a Dict, Set or Array: it is a
/// Json.Value, Dynamic, Witness, Type or Bytes, its metadata marks it opaque, or its entry lists no constructors.
///
/// `id` must be `tg::valid` and of kind Custom, Wrapper, Nullable or Tagged. A Nullable entry has no list of
/// constructors, so the last test leaves it out.
bool opaqueCustom(uint32_t id) {
    EcoBuiltin b = tg::builtinOf(id);
    if (b == EcoBuiltin::JsonValue || b == EcoBuiltin::Dynamic || b == EcoBuiltin::Witness ||
        b == EcoBuiltin::Type || b == EcoBuiltin::Bytes || tg::isOpaque(id))
        return true;
    const Elm::EcoTypeInfo& t = tg::info(id);
    return t.kind != EcoTypeKind::Nullable && t.data.custom.ctor_count == 0;
}

/// Returns the `KindCode` of the type `id`, which need not be in the graph.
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

/// One constructor of a custom type, as the type graph describes it.
struct CtorDesc {
    const char* name;  ///< Null if the graph lacks it. Good for as long as the graph's strings are.
    std::vector<uint32_t> args;  ///< The type ids of the arguments; `tg::kNoType` for one the graph lacks.
};

/// Returns the constructors of the custom type `id`, or none for any other type or an id that is not in the graph.
///
/// They are in the order of the type's entry, except for a Nullable type, whose entry does not give an order. Its
/// constructor without fields comes first only if its null word is the null-cons word of index 0, and otherwise second.
std::vector<CtorDesc> ctorsOf(uint32_t id) {
    std::vector<CtorDesc> out;
    if (!tg::valid(id)) return out;
    const Elm::EcoTypeInfo& t = tg::info(id);
    if (t.kind == EcoTypeKind::Nullable) {
        const auto& n = t.data.nullable;
        CtorDesc nullC{tg::string(n.null_name & 0xFFFFFu), {}};
        CtorDesc valueC{tg::string(n.value_name), {n.field_type_id}};
        // Bit 20 marks a null-cons word, whose index in bits 21-30 is the constructor's position in the declaration.
        // Any other null word says nothing about the position.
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

/// Returns the type ids of the parts that the type `id` is applied to: a List's element type, a tuple's element types,
/// or a custom type's arguments, which include those of a Dict, Set or Array. Returns none for any other type, for an
/// id that is not in the graph, and for a custom type without metadata.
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

/// Appends the children of the payload of the Dynamic `d` to `elems`, and their type ids to `types` in step. Returns
/// what the payload is.
///
/// The children are the elements of a List, Array, Set or tuple, the fields of a record in the order of their names,
/// the arguments of a constructor, or the keys and values of a Dict alternately. Any other value has none. Never
/// collects. `d` must be current; the copies in `elems` are rooted, so they outlast a later collection.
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

/// Returns the bits of the Int, Float or Char that the Dynamic `d` holds, whether it is raw or boxed. A Char is in the
/// low 32 bits, and the others are 0. Never collects.
///
/// `want` says what the payload is: 1 for an Int, 2 for a Float, 3 for a Char, or a value of a custom type that the
/// compiler stores as one. This is not checked.
uint64_t rawPayload(HPointer d, u8 want) {
    tg::Slot s = dyn::slotOf(d);
    if (s.kind != 0) return want == 3 ? (s.bits & 0xFFFFFFFFull) : s.bits;
    const char* base = static_cast<const char*>(Allocator::resolveFast(hpFromBits(s.bits))) + sizeof(Header);
    uint64_t bits = 0;
    if (want == 3) {
        uint32_t c;
        std::memcpy(&c, base, sizeof c);
        bits = c;
    } else {
        std::memcpy(&bits, base, sizeof bits);
    }
    return bits;
}

/// Returns a new Dynamic holding element `i` of `elems` at the type `types[i]`. `i` must be less than the size of
/// both. A GC point, which is a call that may collect.
HPointer dynamicOfElem(const Elm::alloc::RootedElems& elems, const std::vector<uint32_t>& types, size_t i) {
    Elm::Unboxable u = elems.get(i);
    tg::Slot s;
    std::memcpy(&s.bits, &u, sizeof(s.bits));
    s.kind = elems.kind(i);
    s.type = types[i];
    return dyn::dynamicOfSlot(s);
}

/// Returns a new Elm String of the UTF-8 text `s`, as an export's result word. A GC point.
uint64_t stringOf(const std::string& s) { return enc(alloc::allocStringFromUTF8(s)); }

/// Returns a new Elm List of the UTF-8 texts in `xs`, as an export's result word. A GC point.
uint64_t stringList(const std::vector<std::string>& xs) {
    alloc::RootedSlots rooted(xs.size());
    for (const auto& x : xs) rooted.push(alloc::allocStringFromUTF8(x));
    return enc(alloc::listFromPointers(rooted));
}

/// Returns a new Elm List of the type ids in `xs` as Ints, as an export's result word. `tg::kNoType` becomes -1. A GC
/// point.
uint64_t intList(const std::vector<uint32_t>& xs) {
    std::vector<Elm::i64> v;
    v.reserve(xs.size());
    for (uint32_t x : xs) v.push_back(x == tg::kNoType ? -1 : static_cast<Elm::i64>(x));
    return enc(alloc::listFromInts(v));
}

/// Returns the text of the Elm String that the export argument `s` stands for, as UTF-8. Never collects.
std::string elmString(uint64_t s) {
    HPointer h = dec(s);
    if (Elm::isConstantBits(Elm::hpBits(h))) return std::string();
    return Elm::StringOps::toStdString(Elm::Allocator::resolveFast(h));
}

}  // namespace

extern "C" {

/// Returns True: Dynamic works in a program that uses this kernel. The package's JavaScript kernel gives False.
uint64_t Eco_Kernel_Dynamic_isSupported() {
    ECO_KERNEL_GUARD(return enc(alloc::elmTrue());)
}

/// Returns a new Dynamic holding `v`, a value of the type `typeId`. `v` must be a heap word: a raw Int, Float or Char
/// has the variants below.
uint64_t Eco_Kernel_Dynamic_from_typed(uint64_t v, int64_t typeId) {
    ECO_KERNEL_GUARD(return enc(dyn::makeDynamic(static_cast<uint32_t>(typeId), dec(v)));)
}

/// Returns a new Dynamic holding `v` raw. `typeId` must be the id of Int, or of a custom type that the compiler stores
/// as a raw Int.
uint64_t Eco_Kernel_Dynamic_from_typed_Int(int64_t v, int64_t typeId) {
    ECO_KERNEL_GUARD(return enc(dyn::makeDynamicSlot(static_cast<uint32_t>(typeId), alloc::unboxedInt(v), 1));)
}

/// Returns a new Dynamic holding `v` raw. `typeId` must be the id of Float, or of a custom type that the compiler
/// stores as a raw Float.
uint64_t Eco_Kernel_Dynamic_from_typed_Float(double v, int64_t typeId) {
    ECO_KERNEL_GUARD(return enc(dyn::makeDynamicSlot(static_cast<uint32_t>(typeId), alloc::unboxedFloat(v), 2));)
}

/// Returns a new Dynamic holding a Char raw: the code point in the low 32 bits of `v`, whose other bits are ignored.
/// `typeId` must be the id of Char, or of a custom type that the compiler stores as a raw Char.
uint64_t Eco_Kernel_Dynamic_from_typed_Char(uint64_t v, int64_t typeId) {
    ECO_KERNEL_GUARD(
        return enc(dyn::makeDynamicSlot(static_cast<uint32_t>(typeId),
                                        alloc::unboxedChar(static_cast<uint32_t>(v & 0xFFFFFFFFu)), 3));
    )
}

/// Ends the process with a message, because a Dynamic cannot be made without a type id. The compiler calls the
/// variants that take one instead.
uint64_t Eco_Kernel_Dynamic_from(uint64_t v) {
    ECO_KERNEL_GUARD(
        (void)v;
        throw std::runtime_error("Dynamic.from called without a type id (the compiler must call "
                                 "Eco_Kernel_Dynamic_from_typed, through Dynamic.Internal.from)");
    )
}

/// Returns a new Witness of the type `typeId`. `unit` is the Elm argument `()`, and is ignored.
uint64_t Eco_Kernel_Dynamic_witnessFor_typed(uint64_t unit, int64_t typeId) {
    ECO_KERNEL_GUARD(
        (void)unit;
        return enc(dyn::makeWitness(static_cast<uint32_t>(typeId)));
    )
}

/// Ends the process with a message, because a Witness cannot be made without a type id. The compiler calls the
/// variant that takes one instead.
uint64_t Eco_Kernel_Dynamic_witnessFor(uint64_t unit) {
    ECO_KERNEL_GUARD(
        (void)unit;
        throw std::runtime_error("Dynamic.witness called without a type id (the compiler must call "
                                 "Eco_Kernel_Dynamic_witnessFor_typed, through Dynamic.Internal.witnessFor)");
    )
}

/// Returns the type id of the Dynamic `d`.
int64_t Eco_Kernel_Dynamic_typeIdOf(uint64_t d) {
    ECO_KERNEL_GUARD(return static_cast<int64_t>(dyn::typeIdOf(dec(d)));)
}

/// Returns the payload of the Dynamic `d` as a heap word, with every bit of the word kept.
///
/// Nothing checks that the caller uses it at the payload's type. The compiler calls a variant below where the result
/// is a raw Int, Float or Char. A raw payload that reaches this one is boxed, which aborts unless boxed primitives are
/// permitted (`dyn::payloadBoxed`).
uint64_t Eco_Kernel_Dynamic_unsafeValue(uint64_t d) {
    ECO_KERNEL_GUARD(return enc(dyn::payloadBoxed(dec(d)));)
}

/// Returns the Int that the Dynamic `d` holds. The payload must be an Int, or a value of a custom type that the
/// compiler stores as a raw Int; this is not checked.
int64_t Eco_Kernel_Dynamic_unsafeValue_Int(uint64_t d) {
    ECO_KERNEL_GUARD(return static_cast<int64_t>(rawPayload(dec(d), 1));)
}

/// Returns the Float that the Dynamic `d` holds. The payload must be a Float, or a value of a custom type that the
/// compiler stores as a raw Float; this is not checked.
double Eco_Kernel_Dynamic_unsafeValue_Float(uint64_t d) {
    ECO_KERNEL_GUARD(
        uint64_t bits = rawPayload(dec(d), 2);
        double f;
        std::memcpy(&f, &bits, sizeof f);
        return f;
    )
}

/// Returns the Char that the Dynamic `d` holds, as a code point. The payload must be a Char, or a value of a custom
/// type that the compiler stores as a raw Char; this is not checked.
uint32_t Eco_Kernel_Dynamic_unsafeValue_Char(uint64_t d) {
    ECO_KERNEL_GUARD(return static_cast<uint32_t>(rawPayload(dec(d), 3));)
}

/// Returns the List of the children of the value that the Dynamic `d` holds, each as a new Dynamic of its own type.
///
/// They are the elements of a List, Array, Set or tuple, the fields of a record in the order of their names, the
/// arguments of a constructor, or the keys and values of a Dict alternately. Any other value gives `[]`.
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

/// Returns child `i` of the value that the Dynamic `d` holds, as a new Dynamic, or `d` itself if there is no such
/// child. The children are counted from 0 in the order of the `children` kernel. The cost is linear in the number of
/// children, whatever `i` is.
uint64_t Eco_Kernel_Dynamic_childAt(int64_t i, uint64_t d) {
    ECO_KERNEL_GUARD(
        alloc::RootedElems elems;
        std::vector<uint32_t> types;
        collectChildren(dec(d), elems, types);
        if (i < 0 || static_cast<size_t>(i) >= elems.size()) return d;
        return enc(dynamicOfElem(elems, types, static_cast<size_t>(i)));
    )
}

/// Returns the position of the field `name` in the record that the Dynamic `d` holds, or -1 if the value is not a
/// record or has no such field. Positions count from 0 in the order of the field names, as in the `childAt` kernel.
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

/// Returns the name, without its module, of the constructor of the value that the Dynamic `d` holds. Returns "" if
/// `tg::view` does not report a constructor for the value, or the graph lacks the name.
uint64_t Eco_Kernel_Dynamic_ctorNameOf(uint64_t d) {
    ECO_KERNEL_GUARD(
        tg::View v = tg::view(dyn::slotOf(dec(d)));
        std::string name = (v.form == tg::Form::Ctor && v.ctorName) ? v.ctorName : "";
        return stringOf(name);
    )
}

/// Returns the text that `Debug.toString` gives for the value that the Dynamic `d` holds, at its type. A raw Int, Float
/// or Char is printed without being boxed.
uint64_t Eco_Kernel_Dynamic_toString(uint64_t d) {
    ECO_KERNEL_GUARD(
        tg::Slot s = dyn::slotOf(dec(d));
        return eco_value_to_string_typed_slot(s.bits, static_cast<uint8_t>(s.kind), static_cast<int64_t>(s.type))
            .toBits();
    )
}

/// Returns the kind code of the type `id`, one of the numbers of `KindCode`.
int64_t Eco_Kernel_Dynamic_typeKind(int64_t id) {
    ECO_KERNEL_GUARD(return kindCode(static_cast<uint32_t>(id));)
}

/// Returns the type `id` written as in Elm source, with its arguments, such as `List Int` or `Main.Box Int`. Only a
/// custom type has its module's name in front. `tg::appendTypeName` gives the exact form.
uint64_t Eco_Kernel_Dynamic_typeName(int64_t id) {
    ECO_KERNEL_GUARD(
        std::string out;
        tg::appendTypeName(static_cast<uint32_t>(id), out, false, 0);
        return stringOf(out);
    )
}

/// Returns the type ids of a List's element type, a tuple's element types, or a custom type's arguments, where `id` is
/// the type. Returns `[]` for any other type, a record or function included. An id the graph lacks is -1.
uint64_t Eco_Kernel_Dynamic_typeArgs(int64_t id) {
    ECO_KERNEL_GUARD(return intList(typeArgsOf(static_cast<uint32_t>(id)));)
}

/// Returns the field names of the record type `id`, in the order of the names, or `[]` if it is not a record type. A
/// name the graph lacks is "".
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

/// Returns the type ids of the fields of the record type `id`, in the order of the field names, or `[]` if it is not a
/// record type. An id the graph lacks is -1.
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

/// Returns the constructor names of the custom type `id`, or `[]` if it is not a custom type. A name the graph lacks
/// is "".
///
/// The order is normally that of the declaration, with two exceptions. The `RBNode_elm_builtin` of elm/core's Dict
/// comes second though it is declared first. In a type that the compiler made nullable, of one constructor without
/// fields and one with a single field, the one without fields can come second though it is declared first.
uint64_t Eco_Kernel_Dynamic_ctorNames(int64_t id) {
    ECO_KERNEL_GUARD(
        std::vector<std::string> names;
        for (const auto& c : ctorsOf(static_cast<uint32_t>(id))) names.push_back(c.name ? c.name : "");
        return stringList(names);
    )
}

/// Returns the type ids of the arguments of constructor `ctor` of the custom type `id`, or `[]` if there is no such
/// constructor. `ctor` is a position in the result of the `ctorNames` kernel. An id the graph lacks is -1.
uint64_t Eco_Kernel_Dynamic_ctorArgs(int64_t id, int64_t ctor) {
    ECO_KERNEL_GUARD(
        std::vector<CtorDesc> cs = ctorsOf(static_cast<uint32_t>(id));
        std::vector<uint32_t> args;
        if (ctor >= 0 && static_cast<size_t>(ctor) < cs.size()) args = cs[static_cast<size_t>(ctor)].args;
        return intList(args);
    )
}

/// Returns the type ids of the arguments of the function type `id`, followed by that of its result, or `[]` if it is
/// not a function type. An id the graph lacks is -1.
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
