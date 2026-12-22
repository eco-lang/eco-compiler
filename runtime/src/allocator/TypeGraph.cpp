//===- TypeGraph.cpp - Reading the program's type graph and values by type -===//
//
// See TypeGraph.hpp.
//
//===----------------------------------------------------------------------===//

#include "TypeGraph.hpp"
#include "RuntimeExports.h"
#include "TypeDesc.hpp"

#include <algorithm>
#include <atomic>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstddef>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Elm {
namespace tg {

namespace detail {
std::atomic<const EcoTypeGraph*> g_graph{nullptr};
}  // namespace detail

namespace {

using detail::g_graph;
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

// Classifies into `v`, whose `slot` is `s` and whose other fields are unset, a value of a Custom-kind type `t`
// (id `s.type`), whose builtin kind is `b`.
void viewCustom(View& v, const Slot& s, const EcoTypeInfo& t, EcoBuiltin b) {
    switch (b) {
    case EcoBuiltin::Dict:
        v.form = Form::Dict;
        v.container = s.bits;
        setDictTypes(v, s.type);
        return;
    case EcoBuiltin::Set: {
        // Set_elm_builtin dict: a Custom of one boxed field holding the Dict.
        const Custom* c = customOf(s.bits);
        const EcoCtorInfo* ci = c ? findCtor(t, c->ctor) : nullptr;
        if (!ci || ctorFieldCount(ci) != 1 || c->header.size != 1 || customSlotKind(c, 0) != 0) return;
        v.form = Form::Set;
        v.container = static_cast<uint64_t>(c->values[0].i);
        setDictTypes(v, ctorFieldType(ci, 0));
        return;
    }
    case EcoBuiltin::Array: {
        const Custom* c = customOf(s.bits);
        if (!c || c->header.size != 4) return;
        v.form = Form::Array;
        v.container = s.bits;
        v.elemType = arrayElemTypeOf(s.type);
        return;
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
        if (!found) return;
        v.form = Form::Ctor;
        v.ctorName = ctorName(found);
        return;
    }
    const Custom* c = customOf(s.bits);
    const EcoCtorInfo* ci = c ? findCtor(t, c->ctor) : nullptr;
    if (!ci || ctorFieldCount(ci) != c->header.size) return;
    v.form = Form::Ctor;
    v.ctorName = ctorName(ci);
    v.obj = c;
    v.ctor = ci;
    v.count = c->header.size;
    return;
}

}  // namespace

uint32_t graphGeneration() { return g_graphGeneration.load(std::memory_order_acquire); }

void setGraph(const EcoTypeGraph* g) {
    if (g_graph.load(std::memory_order_relaxed) == g) return;
    g_graph.store(g, std::memory_order_release);
    g_graphGeneration.fetch_add(1, std::memory_order_acq_rel);
}

const EcoCtorInfo* findCtor(const EcoTypeInfo& t, uint32_t ctorId) {
    for (uint32_t i = 0; i < t.data.custom.ctor_count; ++i) {
        const EcoCtorInfo* c = ctorAt(t, i);
        if (c && c->ctor_id == ctorId) return c;
    }
    return nullptr;
}


const char* fieldName(uint32_t fieldIndex) {
    const EcoTypeGraph* g = g_graph.load(std::memory_order_acquire);
    if (!g || !g->fields || fieldIndex >= g->field_count) return nullptr;
    return string(g->fields[fieldIndex].name_index);
}

EcoBuiltin detail::builtinByCtorNames(uint32_t id) {
    if (!valid(id)) return EcoBuiltin::None;
    const EcoTypeInfo& t = info(id);
    if (t.kind != EcoTypeKind::Custom && t.kind != EcoTypeKind::Wrapper) return EcoBuiltin::None;
    // No metadata: recognise elm/core's containers by their constructor names, as the printer did.
    if (hasCtorNamed(t, "RBNode_elm_builtin") || hasCtorNamed(t, "RBEmpty_elm_builtin")) return EcoBuiltin::Dict;
    if (hasCtorNamed(t, "Set_elm_builtin")) return EcoBuiltin::Set;
    if (hasCtorNamed(t, "Array_elm_builtin")) return EcoBuiltin::Array;
    return EcoBuiltin::None;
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
            viewCustom(v, s, t, b);
            return v;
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
    Elm::tg::dumpGraphIfRequested(static_cast<const Elm::EcoTypeGraph*>(graph));
}

//===----------------------------------------------------------------------===//
// Type descriptors (TypeDesc.hpp, HEAP_107)
//===----------------------------------------------------------------------===//

namespace Elm {
namespace tg {
namespace {

// Reports a malformed or clashing descriptor set and aborts: the program's type information would be wrong.
[[noreturn]] void descFatal(const EcoTypeDesc* d, const char* what) {
    std::fprintf(stderr, "eco: fatal: %s (type descriptor __eco_type_%013" PRIx64 "_%013" PRIx64 ")\n", what,
                 d ? d->key_a : 0, d ? d->key_b : 0);
    std::fflush(stderr);
    std::abort();
}

bool isCustomFamily(EcoTypeKind k) {
    return k == EcoTypeKind::Custom || k == EcoTypeKind::Wrapper || k == EcoTypeKind::Tagged ||
           k == EcoTypeKind::Nullable;
}

bool hasCtors(EcoTypeKind k) {
    return k == EcoTypeKind::Custom || k == EcoTypeKind::Wrapper || k == EcoTypeKind::Tagged;
}

// Calls `f` on every descriptor `d` refers to, in a fixed order; a null child is fatal.
template <class F>
void forEachChild(const EcoTypeDesc* d, F&& f) {
    auto child = [&](const void* p) {
        if (!p) descFatal(d, "a type descriptor has a null child");
        f(static_cast<const EcoTypeDesc*>(p));
    };
    auto array = [&](const void* p) {
        if (d->n > 0 && !p) descFatal(d, "a type descriptor has a null array");
    };
    switch (static_cast<EcoTypeKind>(d->kind)) {
    case EcoTypeKind::Primitive:
    case EcoTypeKind::Polymorphic:
        break;
    case EcoTypeKind::List:
        child(d->a);
        break;
    case EcoTypeKind::Tuple:
    case EcoTypeKind::Record: {
        array(d->a);
        const auto* fs = static_cast<const EcoFieldDesc*>(d->a);
        for (uint32_t i = 0; i < d->n; ++i) child(fs[i].type);
        break;
    }
    case EcoTypeKind::Custom:
    case EcoTypeKind::Wrapper:
    case EcoTypeKind::Tagged: {
        array(d->a);
        const auto* cs = static_cast<const EcoCtorDesc*>(d->a);
        for (uint32_t i = 0; i < d->n; ++i) {
            uint32_t nf = cs[i].field_count & 0x7FFFFFFFu;
            if (nf > 0 && !cs[i].fields) descFatal(d, "a type descriptor's constructor has a null field array");
            for (uint32_t j = 0; j < nf; ++j) child(cs[i].fields[j].type);
        }
        break;
    }
    case EcoTypeKind::Nullable:
        child(d->a);
        break;
    case EcoTypeKind::Function: {
        array(d->a);
        const auto* as = static_cast<const EcoTypeDesc* const*>(d->a);
        for (uint32_t i = 0; i < d->n; ++i) child(as[i]);
        child(d->b);
        break;
    }
    }  // `registerTypeDescs` rejected an unknown kind before calling this
    if ((d->flags & kDescHasMeta) && isCustomFamily(static_cast<EcoTypeKind>(d->kind)) && d->n_items > 0) {
        if (!d->items) descFatal(d, "a type descriptor has a null type-argument array");
        const auto* args = static_cast<const EcoTypeDesc* const*>(d->items);
        for (uint32_t i = 0; i < d->n_items; ++i) child(args[i]);
    }
}

// Strings by content, each with the index of its first occurrence: an open-addressing table (linear probing,
// power-of-two size, at most half full), so that interning the tens of thousands of names of a large program
// allocates nothing per string (plans/incremental-front-end-02-type-descriptors.md, T10).
class StringInterner {
public:
    // Room for `expected` distinct strings before the table grows.
    void reserve(size_t expected) {
        size_t cap = 16;
        while (cap < 2 * expected) cap <<= 1;
        slots_.assign(cap, Slot{});
    }
    // The index of `s` (null reads as ""), or `next` after recording `s` under it the first time it is seen.
    // Returns whether `s` was added.
    std::pair<uint32_t, bool> intern(const char* s, uint32_t next) {
        if (!s) s = "";
        uint32_t h = hashString(s);
        if (2 * (count_ + 1) > slots_.size()) grow();
        size_t mask = slots_.size() - 1;
        for (size_t i = h & mask;; i = (i + 1) & mask) {
            Slot& sl = slots_[i];
            if (!sl.str) {
                sl = Slot{s, h, next};
                ++count_;
                return {next, true};
            }
            if (sl.hash == h && std::strcmp(sl.str, s) == 0) return {sl.index, false};
        }
    }

private:
    struct Slot {
        const char* str = nullptr;
        uint32_t hash = 0;
        uint32_t index = 0;
    };
    // FNV-1a over the bytes, folded to 32 bits: names are short (a word-at-a-time hash measured slower).
    static uint32_t hashString(const char* s) {
        uint64_t h = 0xcbf29ce484222325ull;
        for (; *s; ++s) h = (h ^ static_cast<unsigned char>(*s)) * 0x100000001b3ull;
        return static_cast<uint32_t>(h ^ (h >> 32));
    }
    void grow() {
        std::vector<Slot> old = std::move(slots_);
        slots_.assign(old.empty() ? 16 : old.size() * 2, Slot{});
        size_t mask = slots_.size() - 1;
        for (const Slot& sl : old) {
            if (!sl.str) continue;
            size_t i = sl.hash & mask;
            while (slots_[i].str) i = (i + 1) & mask;
            slots_[i] = sl;
        }
    }
    std::vector<Slot> slots_;
    size_t count_ = 0;
};

// A graph built from descriptors, with the arrays it points to. Never freed: the graph lives as long as the
// process, as a compiled table does.
struct DescGraph {
    std::vector<EcoTypeInfo> types;
    std::vector<EcoFieldInfo> fields;
    std::vector<EcoCtorInfo> ctors;
    std::vector<uint32_t> funcArgs;
    std::vector<const char*> strings;
    std::vector<EcoTypeMeta> meta;
    std::vector<uint32_t> metaItems;
    EcoTypeGraph graph{};
};

// Sizes `out`'s arrays for `canon` exactly, so that building them never reallocates, and returns the number of
// string references (an upper bound on the distinct strings).
size_t reserveGraph(const std::vector<const EcoTypeDesc*>& canon, bool anyMeta, DescGraph& out) {
    size_t fields = 0, ctors = 0, funcArgs = 0, metaItems = 0, strRefs = 0;
    for (const EcoTypeDesc* d : canon) {
        EcoTypeKind kind = static_cast<EcoTypeKind>(d->kind);
        switch (kind) {
        case EcoTypeKind::Tuple:
            fields += d->n;
            break;
        case EcoTypeKind::Record:
            fields += d->n;
            strRefs += d->n;
            break;
        case EcoTypeKind::Custom:
        case EcoTypeKind::Wrapper:
        case EcoTypeKind::Tagged: {
            const auto* cs = static_cast<const EcoCtorDesc*>(d->a);
            ctors += d->n;
            strRefs += d->n;
            for (uint32_t i = 0; i < d->n; ++i) fields += cs[i].field_count & 0x7FFFFFFFu;
            break;
        }
        case EcoTypeKind::Nullable:
            strRefs += 2;
            break;
        case EcoTypeKind::Function:
            funcArgs += d->n;
            break;
        default:
            break;
        }
        if (d->flags & kDescHasMeta) {
            strRefs += 1;
            if (kind == EcoTypeKind::Record || isCustomFamily(kind)) metaItems += d->n_items;
        }
    }
    // Constructor fields are named too; counted with the fields.
    strRefs += fields;
    out.types.reserve(canon.size());
    out.fields.reserve(fields);
    out.ctors.reserve(ctors);
    out.funcArgs.reserve(funcArgs);
    if (anyMeta) {
        out.meta.reserve(canon.size());
        out.metaItems.reserve(metaItems);
    }
    return strRefs;
}

// Builds `out` from `canon`, the distinct descriptors in id order, whose copies all hold their ids already.
void buildGraph(const std::vector<const EcoTypeDesc*>& canon, DescGraph& out) {
    bool anyMeta = false;
    for (const EcoTypeDesc* d : canon) anyMeta = anyMeta || (d->flags & kDescHasMeta);
    auto idOf = [](const void* p) { return static_cast<const EcoTypeDesc*>(p)->runtime_id; };
    size_t strRefs = reserveGraph(canon, anyMeta, out);
    // The index of `s` in `out.strings`, added at the end the first time its content is seen. Names repeat
    // (field and constructor names): the compiler's own program has 4,447 distinct strings among about 35,000
    // references to them and 10,635 types, so half the type count, as a first size, rarely grows the table.
    StringInterner interner;
    interner.reserve(std::min(strRefs, canon.size() / 2) + 16);
    struct {
        DescGraph& g;
        StringInterner& in;
        uint32_t str(const char* s) {
            auto [index, added] = in.intern(s, static_cast<uint32_t>(g.strings.size()));
            if (added) g.strings.push_back(s ? s : "");
            return index;
        }
    } strs{out, interner};
    for (uint32_t id = 0; id < canon.size(); ++id) {
        const EcoTypeDesc* d = canon[id];
        EcoTypeKind kind = static_cast<EcoTypeKind>(d->kind);
        EcoTypeInfo t;
        std::memset(&t, 0, sizeof t);  // all bytes, as the table lowering writes them (`{}` leaves the union tail)
        t.type_id = id;
        t.kind = kind;
        switch (kind) {
        case EcoTypeKind::Primitive:
            t.data.primitive.prim_kind = static_cast<EcoPrimKind>(d->n);
            break;
        case EcoTypeKind::Polymorphic:
            t.data.polymorphic.constraint = static_cast<EcoConstraintKind>(d->n);
            break;
        case EcoTypeKind::List:
            t.data.list.elem_type_id = idOf(d->a);
            break;
        case EcoTypeKind::Tuple: {
            const auto* fs = static_cast<const EcoFieldDesc*>(d->a);
            t.data.tuple.arity = static_cast<uint16_t>(d->n);
            t.data.tuple.first_field = static_cast<uint32_t>(out.fields.size());
            for (uint32_t i = 0; i < d->n; ++i) out.fields.push_back(EcoFieldInfo{0, idOf(fs[i].type)});
            break;
        }
        case EcoTypeKind::Record: {
            const auto* fs = static_cast<const EcoFieldDesc*>(d->a);
            t.data.record.first_field = static_cast<uint32_t>(out.fields.size());
            t.data.record.field_count = d->n;
            for (uint32_t i = 0; i < d->n; ++i) {
                uint32_t name = strs.str(fs[i].name);
                out.fields.push_back(EcoFieldInfo{name, idOf(fs[i].type)});
            }
            break;
        }
        case EcoTypeKind::Custom:
        case EcoTypeKind::Wrapper:
        case EcoTypeKind::Tagged: {
            const auto* cs = static_cast<const EcoCtorDesc*>(d->a);
            t.data.custom.first_ctor = static_cast<uint32_t>(out.ctors.size());
            t.data.custom.ctor_count = d->n;
            for (uint32_t i = 0; i < d->n; ++i) {
                EcoCtorInfo c{};
                c.ctor_id = cs[i].tag;
                c.name_index = strs.str(cs[i].name);
                c.first_field = static_cast<uint32_t>(out.fields.size());
                c.field_count = cs[i].field_count;
                uint32_t nf = cs[i].field_count & 0x7FFFFFFFu;
                for (uint32_t j = 0; j < nf; ++j) {
                    uint32_t name = strs.str(cs[i].fields[j].name);
                    out.fields.push_back(EcoFieldInfo{name, idOf(cs[i].fields[j].type)});
                }
                out.ctors.push_back(c);
            }
            break;
        }
        case EcoTypeKind::Nullable: {
            const auto* names = static_cast<const char* const*>(d->b);
            uint32_t nullName = strs.str(names ? names[0] : nullptr);
            uint32_t valueName = strs.str(names ? names[1] : nullptr);
            if (nullName >= (1u << 20)) descFatal(d, "a nullable type's constructor name index does not fit 20 bits");
            t.data.nullable.field_type_id = idOf(d->a);
            t.data.nullable.null_name = nullName | ((d->n & 0x7FFu) << 20);
            t.data.nullable.value_name = valueName;
            break;
        }
        case EcoTypeKind::Function: {
            const auto* as = static_cast<const EcoTypeDesc* const*>(d->a);
            t.data.function.first_arg_type = static_cast<uint32_t>(out.funcArgs.size());
            t.data.function.arg_count = static_cast<uint16_t>(d->n);
            for (uint32_t i = 0; i < d->n; ++i) out.funcArgs.push_back(as[i]->runtime_id);
            t.data.function.result_type_id = idOf(d->b);
            break;
        }
        }
        out.types.push_back(t);

        if (!anyMeta) continue;
        EcoTypeMeta m{0xFFFFFFFFu, static_cast<uint32_t>(out.metaItems.size()), 0, 0, 0};
        if (d->flags & kDescHasMeta) {
            if (d->name) m.name_index = strs.str(d->name);
            m.builtin = d->builtin;
            m.flags = static_cast<uint8_t>(d->flags & ~kDescHasMeta);
            if (d->n_items > 0xFFFF) descFatal(d, "a type has more than 65535 metadata items");
            if (kind == EcoTypeKind::Record) {
                const auto* slots = static_cast<const uint32_t*>(d->items);
                for (uint32_t i = 0; i < d->n_items; ++i) out.metaItems.push_back(slots[i]);
                m.item_count = static_cast<uint16_t>(d->n_items);
            } else if (isCustomFamily(kind)) {
                const auto* args = static_cast<const EcoTypeDesc* const*>(d->items);
                for (uint32_t i = 0; i < d->n_items; ++i) out.metaItems.push_back(args[i]->runtime_id);
                m.item_count = static_cast<uint16_t>(d->n_items);
            }
        }
        out.meta.push_back(m);
    }

    auto ptr = [](const auto& v) { return v.empty() ? nullptr : v.data(); };
    EcoTypeGraph& g = out.graph;
    g.types = ptr(out.types);
    g.type_count = static_cast<uint32_t>(out.types.size());
    g.fields = ptr(out.fields);
    g.field_count = static_cast<uint32_t>(out.fields.size());
    g.ctors = ptr(out.ctors);
    g.ctor_count = static_cast<uint32_t>(out.ctors.size());
    g.function_arg_type_ids = ptr(out.funcArgs);
    g.function_arg_type_count = static_cast<uint32_t>(out.funcArgs.size());
    g.strings = ptr(out.strings);
    g.string_count = static_cast<uint32_t>(out.strings.size());
    g.meta = ptr(out.meta);
    g.meta_count = static_cast<uint32_t>(out.meta.size());
    g.meta_items = ptr(out.metaItems);
    g.meta_item_count = static_cast<uint32_t>(out.metaItems.size());
}

// One entry per roots array registered: the root list it held and the graph built for it.
struct DescRegistration {
    std::vector<const EcoTypeDesc*> roots;
    std::unique_ptr<DescGraph> graph;
};

// The registrations and their lock. Function-local, so they are constructed on first use: the embedding
// library registers at load time (eco_embed.cpp `ensureGraph`), from a static initializer of another
// translation unit, possibly before this one's namespace-scope objects are constructed.
std::mutex& descMutex() {
    static std::mutex m;
    return m;
}
std::map<const void*, DescRegistration>& descGraphs() {
    static auto* m = new std::map<const void*, DescRegistration>();  // never destroyed: graphs outlive exit
    return *m;
}

// Rejects a descriptor whose layout version or kind this runtime does not know.
void checkDesc(const EcoTypeDesc* d) {
    if (d->version != kTypeDescVersion) descFatal(d, "a type descriptor has an unknown layout version");
    if (d->kind > static_cast<uint8_t>(EcoTypeKind::Tagged)) descFatal(d, "a type descriptor has an unknown kind");
}

// The fast path (T10), for the root list compiled code passes (CGEN_110): every descriptor of the program once,
// in strictly ascending key order, closed over its children. Numbers each root by its position, which is the
// id the general path gives it, and returns true. Returns false for any other list, after writing ids that the
// general path then overwrites.
bool numberSortedRoots(const EcoTypeDesc* const* roots, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) {
        const EcoTypeDesc* d = roots[i];
        if (!d) return false;
        checkDesc(d);
        if (i > 0) {
            const EcoTypeDesc* p = roots[i - 1];
            if (p->key_a > d->key_a || (p->key_a == d->key_a && p->key_b >= d->key_b)) return false;
        }
        d->runtime_id = i;
    }
    // Closed: every child is the root its id names. A child outside the list, or a second copy of a root's key,
    // fails this.
    for (uint32_t i = 0; i < n; ++i) {
        bool closed = true;
        forEachChild(roots[i], [&](const EcoTypeDesc* c) {
            if (c->runtime_id >= n || roots[c->runtime_id] != c) closed = false;
        });
        if (!closed) return false;
    }
    return true;
}

// The general path, for any root list (hand-built tests, several copies of one key, roots not closed or not in
// key order): closes the roots over their children, merges copies by key (checking their shape hashes), numbers
// the keys in ascending order and writes each key's id into every copy. Returns the distinct descriptors in id
// order.
std::vector<const EcoTypeDesc*> numberGeneral(const EcoTypeDesc* const* roots, uint32_t n) {
    // 1. Close the roots over their children.
    std::vector<const EcoTypeDesc*> all;
    std::unordered_set<const EcoTypeDesc*> seen;
    std::vector<const EcoTypeDesc*> work;
    auto visit = [&](const EcoTypeDesc* d) {
        if (seen.insert(d).second) {
            all.push_back(d);
            work.push_back(d);
        }
    };
    for (uint32_t i = 0; i < n; ++i)
        if (roots[i]) visit(roots[i]);
    while (!work.empty()) {
        const EcoTypeDesc* d = work.back();
        work.pop_back();
        checkDesc(d);
        forEachChild(d, visit);
    }

    // 2. Merge copies by key; 3. number the keys in ascending order.
    std::map<std::pair<uint64_t, uint64_t>, const EcoTypeDesc*> byKey;
    for (const EcoTypeDesc* d : all) {
        auto [it, added] = byKey.try_emplace({d->key_a, d->key_b}, d);
        if (!added && it->second->shape_hash != d->shape_hash) descFatal(d, "type descriptor ODR clash");
    }
    std::vector<const EcoTypeDesc*> canon;
    canon.reserve(byKey.size());
    for (const auto& [key, d] : byKey) {
        d->runtime_id = static_cast<uint32_t>(canon.size());
        canon.push_back(d);
    }

    // 4. Every copy gets its key's id.
    for (const EcoTypeDesc* d : all) d->runtime_id = byKey[{d->key_a, d->key_b}]->runtime_id;

    return canon;
}

}  // namespace

const EcoTypeGraph* registerTypeDescs(const EcoTypeDesc* const* roots, uint32_t n) {
    std::lock_guard<std::mutex> lock(descMutex());
    // A second registration of the same root list (the same array, holding the same pointers, each still holding
    // its id) reuses its graph. An array whose contents changed, or whose descriptors are unregistered again (a
    // test's array at a reused address; a JIT program loaded where an earlier one was, in a process that runs
    // several), is built afresh.
    DescRegistration& reg = descGraphs()[static_cast<const void*>(roots)];
    if (reg.graph && reg.roots.size() == n && std::equal(roots, roots + n, reg.roots.begin()) &&
        std::none_of(roots, roots + n,
                     [](const EcoTypeDesc* d) { return d && d->runtime_id == kTypeDescUnregistered; })) {
        setGraph(&reg.graph->graph);
        return &reg.graph->graph;
    }
    reg.roots.assign(roots, roots + n);
    // A replaced graph may still be registered or read; it is kept, as every graph lives until the process ends.
    if (reg.graph) (void)reg.graph.release();
    std::unique_ptr<DescGraph>& slot = reg.graph;

    std::vector<const EcoTypeDesc*> canon;
    if (numberSortedRoots(roots, n)) {
        canon.assign(roots, roots + n);
    } else {
        canon = numberGeneral(roots, n);
    }

    // 5. The flat graph; 6. publish it.
    slot = std::make_unique<DescGraph>();
    buildGraph(canon, *slot);
    setGraph(&slot->graph);
    return &slot->graph;
}

}  // namespace tg
}  // namespace Elm

extern "C" void eco_register_type_descs(const void* const* roots, uint32_t n) {
    const Elm::EcoTypeGraph* g = Elm::tg::registerTypeDescs(reinterpret_cast<const Elm::EcoTypeDesc* const*>(roots), n);
    Elm::tg::dumpGraphIfRequested(g);
}

//===----------------------------------------------------------------------===//
// ECO_DUMP_TYPE_GRAPH
//===----------------------------------------------------------------------===//

namespace Elm {
namespace tg {

std::string dumpText(const EcoTypeGraph* g) {
    std::string out = "eco-type-graph 1\n";
    char buf[160];
    if (!g) return out + "none\n";
    std::snprintf(buf, sizeof buf, "counts types=%u fields=%u ctors=%u func_args=%u strings=%u meta=%u meta_items=%u\n",
                  g->type_count, g->field_count, g->ctor_count, g->function_arg_type_count, g->string_count,
                  g->meta ? g->meta_count : 0u, g->meta_items ? g->meta_item_count : 0u);
    out += buf;
    for (uint32_t i = 0; g->types && i < g->type_count; ++i) {
        const EcoTypeInfo& t = g->types[i];
        // The 12 bytes of `data` exactly as stored, padding included: the two registration paths must agree
        // byte for byte (CGEN_110).
        const auto* d = reinterpret_cast<const unsigned char*>(&t) + offsetof(EcoTypeInfo, data);
        std::snprintf(buf, sizeof buf, "t %u id=%u kind=%u data=", i, t.type_id, static_cast<unsigned>(t.kind));
        out += buf;
        for (size_t k = 0; k < sizeof t.data; ++k) {
            std::snprintf(buf, sizeof buf, "%02x", d[k]);
            out += buf;
        }
        out += '\n';
    }
    for (uint32_t i = 0; g->fields && i < g->field_count; ++i) {
        std::snprintf(buf, sizeof buf, "f %u name=%u type=%u\n", i, g->fields[i].name_index, g->fields[i].type_id);
        out += buf;
    }
    for (uint32_t i = 0; g->ctors && i < g->ctor_count; ++i) {
        const EcoCtorInfo& c = g->ctors[i];
        std::snprintf(buf, sizeof buf, "c %u tag=%u name=%u first=%u count=%u\n", i, c.ctor_id, c.name_index,
                      c.first_field, c.field_count);
        out += buf;
    }
    for (uint32_t i = 0; g->function_arg_type_ids && i < g->function_arg_type_count; ++i) {
        std::snprintf(buf, sizeof buf, "a %u type=%u\n", i, g->function_arg_type_ids[i]);
        out += buf;
    }
    for (uint32_t i = 0; g->strings && i < g->string_count; ++i) {
        std::snprintf(buf, sizeof buf, "s %u \"", i);
        out += buf;
        for (const char* p = g->strings[i] ? g->strings[i] : ""; *p; ++p) {
            unsigned char ch = static_cast<unsigned char>(*p);
            if (ch == '"' || ch == '\\') {
                out += '\\';
                out += static_cast<char>(ch);
            } else if (ch < 0x20 || ch >= 0x7F) {
                std::snprintf(buf, sizeof buf, "\\x%02x", ch);
                out += buf;
            } else {
                out += static_cast<char>(ch);
            }
        }
        out += "\"\n";
    }
    for (uint32_t i = 0; g->meta && i < g->meta_count; ++i) {
        const EcoTypeMeta& m = g->meta[i];
        std::snprintf(buf, sizeof buf, "m %u name=%u first=%u count=%u builtin=%u flags=%u\n", i, m.name_index,
                      m.first_item, static_cast<unsigned>(m.item_count), static_cast<unsigned>(m.builtin),
                      static_cast<unsigned>(m.flags));
        out += buf;
    }
    for (uint32_t i = 0; g->meta_items && i < g->meta_item_count; ++i) {
        std::snprintf(buf, sizeof buf, "i %u %u\n", i, g->meta_items[i]);
        out += buf;
    }
    return out;
}

void dumpGraphIfRequested(const EcoTypeGraph* g) {
    const char* path = std::getenv("ECO_DUMP_TYPE_GRAPH");
    if (!path || !*path) return;
    // Once per graph: the embedding registers at load time and again from `__eco_init_globals`.
    static std::atomic<const EcoTypeGraph*> last{nullptr};
    if (last.exchange(g) == g) return;
    std::string text = dumpText(g);
    bool toStderr = std::strcmp(path, "stderr") == 0;
    std::FILE* f = toStderr ? stderr : std::fopen(path, "w");
    if (!f) {
        std::fprintf(stderr, "eco: ECO_DUMP_TYPE_GRAPH: cannot write %s\n", path);
        return;
    }
    std::fwrite(text.data(), 1, text.size(), f);
    if (toStderr)
        std::fflush(f);
    else
        std::fclose(f);
}

}  // namespace tg
}  // namespace Elm
