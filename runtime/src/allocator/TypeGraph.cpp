//===- TypeGraph.cpp - Reading the program's type graph and values by type -===//
//
// See TypeGraph.hpp.
//
//===----------------------------------------------------------------------===//

#include "TypeGraph.hpp"
#include "RuntimeExports.h"

#include <atomic>
#include <cstring>

namespace Elm {
namespace tg {

namespace {

// The registered graph, shared by every thread. Set at startup on the eco thread, and read by host threads too
// (a host building a value before or while the program runs, plans/native-port-values.md), hence atomic.
std::atomic<const EcoTypeGraph*> g_graph{nullptr};
// Bumped by every setGraph, so a cache keyed by type id can tell two graphs apart (tests swap fixtures).
std::atomic<uint32_t> g_graphGeneration{0};

// Returns the object the heap word `bits` names, or null for a constant or a null word.
const void* addrOf(uint64_t bits) {
    if (bits == 0 || isConstantBits(bits)) return nullptr;
    return Allocator::resolveFast(hpFromBits(bits));
}

// Returns the object `bits` names when it is a Custom, or null.
const Custom* customOf(uint64_t bits) {
    const void* p = addrOf(bits);
    if (!p || getHeader(const_cast<void*>(p))->tag != Tag_Custom) return nullptr;
    return static_cast<const Custom*>(p);
}

// Returns whether the custom type `t` has a constructor named `name`.
bool hasCtorNamed(const EcoTypeInfo& t, const char* name) {
    for (uint32_t i = 0; i < t.data.custom.ctor_count; ++i) {
        const char* n = ctorName(ctorAt(t, i));
        if (n && std::strcmp(n, name) == 0) return true;
    }
    return false;
}

// The Dict node constructor of the Dict type `dictType` (five fields: colour, key, value, left, right).
const EcoCtorInfo* dictNodeCtor(uint32_t dictType) {
    if (!valid(dictType)) return nullptr;
    const EcoTypeInfo& t = info(dictType);
    for (uint32_t i = 0; i < t.data.custom.ctor_count; ++i) {
        const EcoCtorInfo* c = ctorAt(t, i);
        if (c && ctorFieldCount(c) == 5) return c;
    }
    return nullptr;
}

// Sets `v`'s key and value types from the Dict type `dictType`.
void setDictTypes(View& v, uint32_t dictType) {
    if (const EcoCtorInfo* n = dictNodeCtor(dictType)) {
        v.keyType = ctorFieldType(n, 1);
        v.valueType = ctorFieldType(n, 2);
    }
}

// The element type of an elm/core Array type: elm/core declares `type JsArray a = JsArray a`, so the one
// field of the JsArray type's one constructor has the element type, and the type of `Array_elm_builtin`'s
// fourth field (its tail) is that JsArray.
uint32_t arrayElemTypeOf(uint32_t arrayType) {
    if (!valid(arrayType)) return kNoType;
    const EcoTypeInfo& t = info(arrayType);
    if (t.data.custom.ctor_count != 1) return kNoType;
    const EcoCtorInfo* c = ctorAt(t, 0);
    if (!c || ctorFieldCount(c) != 4) return kNoType;
    uint32_t tailType = ctorFieldType(c, 3);
    if (!valid(tailType)) return kNoType;
    const EcoTypeInfo& tail = info(tailType);
    if (tail.kind != EcoTypeKind::Custom || tail.data.custom.ctor_count != 1) return kNoType;
    const EcoCtorInfo* js = ctorAt(tail, 0);
    if (!js || ctorFieldCount(js) != 1) return kNoType;
    return ctorFieldType(js, 0);
}

// Classifies a value of a Custom-kind type `t` (id `type`), whose builtin kind is `b`.
View viewCustom(const Slot& s, const EcoTypeInfo& t, EcoBuiltin b) {
    View v;
    v.slot = s;
    switch (b) {
    case EcoBuiltin::Dict:
        v.form = Form::Dict;
        v.container = s.bits;
        setDictTypes(v, s.type);
        return v;
    case EcoBuiltin::Set: {
        // Set_elm_builtin dict: a Custom of one boxed field holding the Dict.
        const Custom* c = customOf(s.bits);
        const EcoCtorInfo* ci = c ? findCtor(t, c->ctor) : nullptr;
        if (!ci || ctorFieldCount(ci) != 1 || c->header.size != 1 || customSlotKind(c, 0) != 0) return v;
        v.form = Form::Set;
        v.container = static_cast<uint64_t>(c->values[0].i);
        setDictTypes(v, ctorFieldType(ci, 0));
        return v;
    }
    case EcoBuiltin::Array: {
        const Custom* c = customOf(s.bits);
        if (!c || c->header.size != 4) return v;
        v.form = Form::Array;
        v.container = s.bits;
        v.elemType = arrayElemTypeOf(s.type);
        return v;
    }
    default:
        break;
    }
    if (isConstantBits(s.bits)) {
        // A nullary constructor: a null-cons word carries its id (HEAP_044); the Empty constant carries
        // none, so it is the type's first nullary constructor (Maybe's Nothing, HEAP_010).
        const EcoCtorInfo* found = nullptr;
        if (isNullConsBits(s.bits)) {
            found = findCtor(t, nullConsTagBits(s.bits));
        } else {
            for (uint32_t i = 0; i < t.data.custom.ctor_count && !found; ++i) {
                const EcoCtorInfo* c = ctorAt(t, i);
                if (c && ctorFieldCount(c) == 0) found = c;
            }
        }
        if (!found) return v;
        v.form = Form::Ctor;
        v.ctorName = ctorName(found);
        return v;
    }
    const Custom* c = customOf(s.bits);
    const EcoCtorInfo* ci = c ? findCtor(t, c->ctor) : nullptr;
    if (!ci || ctorFieldCount(ci) != c->header.size) return v;
    v.form = Form::Ctor;
    v.ctorName = ctorName(ci);
    v.obj = c;
    v.ctor = ci;
    v.count = c->header.size;
    return v;
}

}  // namespace

const EcoTypeGraph* graph() { return g_graph.load(std::memory_order_acquire); }

uint32_t graphGeneration() { return g_graphGeneration.load(std::memory_order_acquire); }

void setGraph(const EcoTypeGraph* g) {
    if (g_graph.load(std::memory_order_relaxed) == g) return;
    g_graph.store(g, std::memory_order_release);
    g_graphGeneration.fetch_add(1, std::memory_order_acq_rel);
}

const char* string(uint32_t idx) {
    const EcoTypeGraph* g = g_graph.load(std::memory_order_acquire);
    if (!g || !g->strings || idx >= g->string_count) return nullptr;
    return g->strings[idx];
}

const EcoCtorInfo* ctorAt(const EcoTypeInfo& t, uint32_t i) {
    const EcoTypeGraph* g = g_graph.load(std::memory_order_acquire);
    if (!g || !g->ctors || i >= t.data.custom.ctor_count) return nullptr;
    uint32_t at = t.data.custom.first_ctor + i;
    return at < g->ctor_count ? &g->ctors[at] : nullptr;
}

const EcoCtorInfo* findCtor(const EcoTypeInfo& t, uint32_t ctorId) {
    for (uint32_t i = 0; i < t.data.custom.ctor_count; ++i) {
        const EcoCtorInfo* c = ctorAt(t, i);
        if (c && c->ctor_id == ctorId) return c;
    }
    return nullptr;
}

const char* ctorName(const EcoCtorInfo* c) { return c ? string(c->name_index) : nullptr; }

uint32_t ctorFieldType(const EcoCtorInfo* c, uint32_t i) {
    if (!c || i >= ctorFieldCount(c)) return kNoType;
    return fieldType(c->first_field + i);
}

uint32_t fieldType(uint32_t fieldIndex) {
    const EcoTypeGraph* g = g_graph.load(std::memory_order_acquire);
    if (!g || !g->fields || fieldIndex >= g->field_count) return kNoType;
    return g->fields[fieldIndex].type_id;
}

const char* fieldName(uint32_t fieldIndex) {
    const EcoTypeGraph* g = g_graph.load(std::memory_order_acquire);
    if (!g || !g->fields || fieldIndex >= g->field_count) return nullptr;
    return string(g->fields[fieldIndex].name_index);
}

const EcoTypeMeta* meta(uint32_t id) {
    const EcoTypeGraph* g = g_graph.load(std::memory_order_acquire);
    if (!g || !g->meta || id >= g->meta_count) return nullptr;
    return &g->meta[id];
}

EcoBuiltin builtinOf(uint32_t id) {
    if (const EcoTypeMeta* m = meta(id)) return static_cast<EcoBuiltin>(m->builtin);
    if (!valid(id)) return EcoBuiltin::None;
    const EcoTypeInfo& t = info(id);
    if (t.kind != EcoTypeKind::Custom && t.kind != EcoTypeKind::Wrapper) return EcoBuiltin::None;
    // No metadata: recognise elm/core's containers by their constructor names, as the printer did.
    if (hasCtorNamed(t, "RBNode_elm_builtin") || hasCtorNamed(t, "RBEmpty_elm_builtin")) return EcoBuiltin::Dict;
    if (hasCtorNamed(t, "Set_elm_builtin")) return EcoBuiltin::Set;
    if (hasCtorNamed(t, "Array_elm_builtin")) return EcoBuiltin::Array;
    return EcoBuiltin::None;
}

bool isOpaque(uint32_t id) {
    const EcoTypeMeta* m = meta(id);
    return m && (m->flags & kTypeOpaque) != 0;
}

bool isFunctionBearing(uint32_t id) {
    const EcoTypeMeta* m = meta(id);
    return m && (m->flags & kTypeFunctionBearing) != 0;
}

const char* typeName(uint32_t id) {
    const EcoTypeMeta* m = meta(id);
    return (m && m->name_index != 0xFFFFFFFFu) ? string(m->name_index) : nullptr;
}

uint32_t typeArgCount(uint32_t id) {
    if (!valid(id)) return 0;
    EcoTypeKind k = info(id).kind;
    if (k == EcoTypeKind::Record) return 0;  // a record's items are its name order
    const EcoTypeMeta* m = meta(id);
    return m ? m->item_count : 0;
}

uint32_t typeArg(uint32_t id, uint32_t i) {
    const EcoTypeMeta* m = meta(id);
    const EcoTypeGraph* g = g_graph.load(std::memory_order_acquire);
    if (!m || i >= m->item_count || !g->meta_items || m->first_item + i >= g->meta_item_count) return kNoType;
    return g->meta_items[m->first_item + i];
}

uint32_t recordSlotInNameOrder(uint32_t id, uint32_t k) {
    const EcoTypeMeta* m = meta(id);
    const EcoTypeGraph* g = g_graph.load(std::memory_order_acquire);
    if (!m || k >= m->item_count || !g->meta_items || m->first_item + k >= g->meta_item_count) return k;
    return g->meta_items[m->first_item + k];
}

uint32_t dictKeyType(uint32_t dictType) {
    const EcoCtorInfo* n = dictNodeCtor(dictType);
    return n ? ctorFieldType(n, 1) : kNoType;
}

uint32_t dictValueType(uint32_t dictType) {
    const EcoCtorInfo* n = dictNodeCtor(dictType);
    return n ? ctorFieldType(n, 2) : kNoType;
}

uint32_t setDictType(uint32_t setType) {
    if (!valid(setType)) return kNoType;
    const EcoTypeInfo& t = info(setType);
    const EcoCtorInfo* c = t.data.custom.ctor_count == 1 ? ctorAt(t, 0) : nullptr;
    return (c && ctorFieldCount(c) == 1) ? ctorFieldType(c, 0) : kNoType;
}

uint32_t arrayElemType(uint32_t arrayType) { return arrayElemTypeOf(arrayType); }

View view(Slot s) {
    View v;
    v.slot = s;
    for (;;) {
        if (!valid(s.type)) {
            v.form = Form::Var;
            return v;
        }
        const EcoTypeInfo& t = info(s.type);
        switch (t.kind) {
        case EcoTypeKind::Primitive:
            v.form = Form::Prim;
            return v;
        case EcoTypeKind::List:
            v.form = Form::List;
            v.elemType = t.data.list.elem_type_id;
            return v;
        case EcoTypeKind::Function:
            v.form = Form::Function;
            return v;
        case EcoTypeKind::Polymorphic:
            v.form = Form::Var;
            return v;
        case EcoTypeKind::Tuple: {
            const void* p = s.kind == 0 ? addrOf(s.bits) : nullptr;
            if (!p) return v;
            uint32_t tag = getHeader(const_cast<void*>(p))->tag;
            uint32_t arity = t.data.tuple.arity;
            if (!((tag == Tag_Tuple2 && arity == 2) || (tag == Tag_Tuple3 && arity == 3))) return v;
            v.form = Form::Tuple;
            v.obj = p;
            v.count = arity;
            return v;
        }
        case EcoTypeKind::Record: {
            v.form = Form::Record;
            if (isConstantBits(s.bits)) return v;  // the empty record
            const void* p = addrOf(s.bits);
            if (!p || getHeader(const_cast<void*>(p))->tag != Tag_Record) {
                v.form = Form::Invalid;
                return v;
            }
            const Record* r = static_cast<const Record*>(p);
            v.obj = r;
            v.count = r->header.size < t.data.record.field_count ? r->header.size : t.data.record.field_count;
            return v;
        }
        case EcoTypeKind::Custom: {
            EcoBuiltin b = builtinOf(s.type);
            if (b == EcoBuiltin::JsonValue || b == EcoBuiltin::Dynamic || b == EcoBuiltin::Witness ||
                b == EcoBuiltin::Type || b == EcoBuiltin::Bytes || isOpaque(s.type) || t.data.custom.ctor_count == 0) {
                v.form = Form::Opaque;
                return v;
            }
            if (s.kind == 0 && !isConstantBits(s.bits)) {
                // eco/system's Hash.Hashed (HEAP_089) is read as its value: a view (HEAP_091) is the value's
                // word with the view bit; a Tag_Hashed object holds the value.
                const void* p = addrOf(s.bits);
                bool hashedObj = p && getHeader(const_cast<void*>(p))->tag == Tag_Hashed;
                if (isViewBits(s.bits) || hashedObj) {
                    const EcoCtorInfo* hc = t.data.custom.ctor_count == 1 ? ctorAt(t, 0) : nullptr;
                    if (!hc || ctorFieldCount(hc) != 1) {
                        v.form = Form::Opaque;
                        return v;
                    }
                    if (isViewBits(s.bits)) {
                        s.bits = stripView(s.bits);
                    } else {
                        // A wrapper's value in its own kind: a raw Int, Float or Char (HEAP_089) keeps its kind.
                        const ElmHashed* hw = static_cast<const ElmHashed*>(p);
                        std::memcpy(&s.bits, &hw->value, sizeof s.bits);
                        s.kind = hashedValueKind(hw);
                    }
                    s.type = ctorFieldType(hc, 0);
                    v.slot = s;
                    continue;
                }
            }
            return viewCustom(s, t, b);
        }
        case EcoTypeKind::Wrapper: {
            // An erased wrapper (MONO_031): the value is the one constructor's field. elm/core's Set erased
            // to its Dict is still a Set.
            const EcoCtorInfo* c = t.data.custom.ctor_count == 1 ? ctorAt(t, 0) : nullptr;
            if (!c || ctorFieldCount(c) != 1) return v;
            if (builtinOf(s.type) == EcoBuiltin::Set) {
                v.form = Form::Set;
                v.container = s.bits;
                setDictTypes(v, ctorFieldType(c, 0));
                return v;
            }
            v.form = Form::Ctor;
            v.ctorName = ctorName(c);
            v.count = 1;
            v.inner = Slot{s.bits, s.kind, ctorFieldType(c, 0)};
            return v;
        }
        case EcoTypeKind::Nullable: {
            // REP_CONSTANT_003, HEAP_085: the nullary constructor is exactly the type's null word; any other
            // value is the field itself.
            const auto& n = t.data.nullable;
            v.form = Form::Ctor;
            if (s.kind == 0 && s.bits == nullableNullWord(n.null_name)) {
                v.ctorName = string(n.null_name & 0xFFFFFu);
                return v;
            }
            v.ctorName = string(n.value_name);
            v.count = 1;
            v.inner = Slot{s.bits, s.kind, n.field_type_id};
            return v;
        }
        case EcoTypeKind::Tagged: {
            // HEAP_086: the word's bits 43-52 name the constructor.
            const EcoCtorInfo* c = findCtor(t, wordTag(s.bits));
            if (!c) return v;
            uint64_t untagged = s.bits & ~WORD_TAG_MASK;
            v.form = Form::Ctor;
            v.ctorName = ctorName(c);
            uint32_t nf = ctorFieldCount(c);
            if (nf == 0) return v;
            if (ctorIsBare(c)) {
                v.count = 1;
                v.inner = Slot{untagged, 0, ctorFieldType(c, 0)};
                return v;
            }
            const Custom* obj = customOf(untagged);
            if (!obj || obj->header.size != nf) {
                v.form = Form::Invalid;
                return v;
            }
            v.obj = obj;
            v.ctor = c;
            v.count = nf;
            return v;
        }
        }
        return v;
    }
}

Slot child(const View& v, uint32_t i) {
    Slot out;
    if (i >= v.count) return out;
    if (!v.obj) return v.inner;
    switch (v.form) {
    case Form::Tuple: {
        const Header* h = static_cast<const Header*>(v.obj);
        uint32_t ff = info(v.slot.type).data.tuple.first_field;
        out.kind = tupleFieldKind(h->unboxed, i);
        out.type = fieldType(ff + i);
        if (h->tag == Tag_Tuple2) {
            const Tuple2* t2 = static_cast<const Tuple2*>(v.obj);
            out.bits = static_cast<uint64_t>(i == 0 ? t2->a.i : t2->b.i);
        } else {
            const Tuple3* t3 = static_cast<const Tuple3*>(v.obj);
            out.bits = static_cast<uint64_t>(i == 0 ? t3->a.i : (i == 1 ? t3->b.i : t3->c.i));
        }
        return out;
    }
    case Form::Record: {
        const Record* r = static_cast<const Record*>(v.obj);
        uint32_t slot = recordSlotInNameOrder(v.slot.type, i);
        uint32_t ff = info(v.slot.type).data.record.first_field;
        out.bits = static_cast<uint64_t>(r->values[slot].i);
        out.kind = recordSlotKind(r, slot);
        out.type = fieldType(ff + slot);
        return out;
    }
    case Form::Ctor: {
        const Custom* c = static_cast<const Custom*>(v.obj);
        out.bits = static_cast<uint64_t>(c->values[i].i);
        out.kind = customSlotKind(c, i);
        out.type = ctorFieldType(v.ctor, i);
        return out;
    }
    default:
        return out;
    }
}

const char* childName(const View& v, uint32_t i) {
    if (v.form != Form::Record || i >= v.count || !valid(v.slot.type)) return nullptr;
    uint32_t slot = recordSlotInNameOrder(v.slot.type, i);
    return fieldName(info(v.slot.type).data.record.first_field + slot);
}

ArrayCursor::ArrayCursor(const View& v) : elemType_(v.elemType) {
    const Custom* c = customOf(v.container);
    if (!c || c->header.size != 4) return;
    // Array_elm_builtin length startShift tree tail.
    const void* tp = addrOf(static_cast<uint64_t>(c->values[3].i));
    if (tp && getHeader(const_cast<void*>(tp))->tag == Tag_Array) tail_ = static_cast<const ElmArray*>(tp);
    push(static_cast<uint64_t>(c->values[2].i), false);
}

void ArrayCursor::push(uint64_t arrBits, bool leaf) {
    const void* p = addrOf(arrBits);
    if (!p || getHeader(const_cast<void*>(p))->tag != Tag_Array || sp_ >= 16) return;
    stack_[sp_++] = Frame{static_cast<const ElmArray*>(p), 0, leaf};
}

bool ArrayCursor::next(Slot& out) {
    while (sp_ > 0) {
        Frame& f = stack_[sp_ - 1];
        if (f.idx >= f.arr->length) {
            --sp_;
            continue;
        }
        uint32_t i = f.idx++;
        if (f.leaf) {
            out.bits = static_cast<uint64_t>(f.arr->elements[i].i);
            out.kind = f.arr->header.unboxed & 0x3;
            out.type = elemType_;
            return true;
        }
        // A node: SubTree (ctor 0) holding a tree, or Leaf (ctor 1) holding elements; one boxed field.
        const Custom* node = customOf(static_cast<uint64_t>(f.arr->elements[i].i));
        if (!node || node->header.size != 1 || customSlotKind(node, 0) != 0) continue;
        push(static_cast<uint64_t>(node->values[0].i), node->ctor != 0);
    }
    if (tail_) {
        // The tail is walked as one more leaf frame.
        stack_[sp_++] = Frame{tail_, 0, true};
        tail_ = nullptr;
        return next(out);
    }
    return false;
}

DictCursor::DictCursor(const View& v) : keyType_(v.keyType), valueType_(v.valueType) { pushLeft(v.container); }

void DictCursor::pushLeft(uint64_t node) {
    for (;;) {
        const Custom* c = customOf(node);
        // RBNode_elm_builtin colour key value left right; RBEmpty is a constant.
        if (!c || c->header.size != 5 || sp_ >= 130) return;
        stack_[sp_++] = c;
        node = static_cast<uint64_t>(c->values[3].i);
    }
}

bool DictCursor::next(Slot& key, Slot& value) {
    if (sp_ == 0) return false;
    const Custom* c = stack_[--sp_];
    key = Slot{static_cast<uint64_t>(c->values[1].i), customSlotKind(c, 1), keyType_};
    value = Slot{static_cast<uint64_t>(c->values[2].i), customSlotKind(c, 2), valueType_};
    pushLeft(static_cast<uint64_t>(c->values[4].i));
    return true;
}

// Appends the name of the type `id` to `out`, in parentheses when `nested` and it has arguments or arrows.
void appendTypeName(uint32_t id, std::string& out, bool nested, int depth) {
    if (depth > 32) {
        out += "...";
        return;
    }
    if (!valid(id)) {
        out += "a";
        return;
    }
    const EcoTypeInfo& t = info(id);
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
            appendTypeName(fieldType(t.data.tuple.first_field + i), out, false, depth + 1);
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
            uint32_t slot = recordSlotInNameOrder(id, k);
            const char* n = fieldName(t.data.record.first_field + slot);
            out += n ? n : "?";
            out += " : ";
            appendTypeName(fieldType(t.data.record.first_field + slot), out, false, depth + 1);
        }
        out += " }";
        return;
    }
    case EcoTypeKind::Function: {
        const EcoTypeGraph* g = graph();
        if (nested) out += "(";
        for (uint32_t i = 0; i < t.data.function.arg_count; ++i) {
            uint32_t at = t.data.function.first_arg_type + i;
            uint32_t a = (g->function_arg_type_ids && at < g->function_arg_type_count) ? g->function_arg_type_ids[at]
                                                                                       : kNoType;
            bool argIsFn = valid(a) && info(a).kind == EcoTypeKind::Function;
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
        const char* n = typeName(id);
        uint32_t nargs = typeArgCount(id);
        bool parens = nested && nargs > 0;
        if (parens) out += "(";
        out += n ? n : "<unknown>";
        for (uint32_t i = 0; i < nargs; ++i) {
            out += " ";
            appendTypeName(typeArg(id, i), out, true, depth + 1);
        }
        if (parens) out += ")";
        return;
    }
    }
}


}  // namespace tg
}  // namespace Elm

extern "C" void eco_register_type_graph(const void* graph) {
    Elm::tg::setGraph(static_cast<const Elm::EcoTypeGraph*>(graph));
}
