//===- DynamicBuilder.cpp - Building a value of a type from its parts ------===//
//
// See DynamicBuilder.hpp.
//
//===----------------------------------------------------------------------===//

#include "DynamicBuilder.hpp"
#include "Allocator.hpp"
#include "ElmCoreContainers.hpp"
#include "HeapHelpers.hpp"

#include <algorithm>
#include <cstring>

namespace Elm {
namespace dyn {

namespace {

Unboxable boxedU(HPointer p) {
    Unboxable u;
    u.p = p;
    return u;
}

}  // namespace

bool Builder::fail(std::string message) {
    error_ = std::move(message);
    return false;
}

uint8_t Builder::staticKind(uint32_t typeId) const {
    // An erased Wrapper's slot holds its field (MONO_031), so a wrapper over Int is an unboxed Int.
    for (int depth = 0; depth < 64 && tg::valid(typeId) && tg::info(typeId).kind == EcoTypeKind::Wrapper &&
                        tg::builtinOf(typeId) != EcoBuiltin::Set;
         ++depth) {
        const EcoCtorInfo* c = tg::ctorAt(tg::info(typeId), 0);
        if (!c || tg::ctorFieldCount(c) != 1) return 0;
        typeId = tg::ctorFieldType(c, 0);
    }
    if (!tg::valid(typeId)) return 0;
    const EcoTypeInfo& t = tg::info(typeId);
    if (t.kind != EcoTypeKind::Primitive) return 0;
    switch (t.data.primitive.prim_kind) {
    case EcoPrimKind::Int: return 1;
    case EcoPrimKind::Float: return 2;
    case EcoPrimKind::Char: return 3;
    default: return 0;
    }
}

bool Builder::customKindOk(uint32_t typeId, const char* what) {
    if (!tg::valid(typeId)) return fail(std::string(what) + ": not a type of the program's type table");
    EcoTypeKind k = tg::info(typeId).kind;
    if (k == EcoTypeKind::Custom || k == EcoTypeKind::Wrapper || k == EcoTypeKind::Nullable ||
        k == EcoTypeKind::Tagged)
        return true;
    return fail(std::string(what) + ": not a custom type");
}

bool Builder::push(Unboxable v, uint8_t kind) {
    if (!frames_.empty() && frames_.back().kind == FrameKind::Record) {
        Frame& f = frames_.back();
        if (f.selected < 0) return fail("a record field's value without selectField");
        size_t at = f.base + static_cast<size_t>(f.selected);
        if (stack_.kind(at) != kind)
            return fail("a record field's value has the wrong kind for the field's type");
        stack_.set(at, v);
        f.seen[static_cast<size_t>(f.selected)] = true;
        f.filled++;
        f.selected = -1;
        return true;
    }
    stack_.push(v, kind);
    return true;
}

bool Builder::pushBoxed(HPointer v) { return push(boxedU(v), 0); }

bool Builder::putInt(int64_t v) { return push(alloc::unboxedInt(v), 1); }
bool Builder::putFloat(double v) { return push(alloc::unboxedFloat(v), 2); }
bool Builder::putChar(uint32_t c) { return push(alloc::unboxedChar(c), 3); }
bool Builder::putBool(bool v) { return pushBoxed(v ? alloc::elmTrue() : alloc::elmFalse()); }
bool Builder::putUnit() { return pushBoxed(alloc::unit()); }
bool Builder::putString(HPointer s) { return pushBoxed(s); }
bool Builder::putValue(HPointer v) { return pushBoxed(v); }

bool Builder::beginList(uint32_t typeId) {
    if (!tg::valid(typeId) || tg::info(typeId).kind != EcoTypeKind::List) return fail("beginList: not a List type");
    frames_.push_back(Frame{FrameKind::List, typeId, static_cast<uint32_t>(stack_.size()), 0});
    return true;
}

bool Builder::beginArray(uint32_t typeId) {
    if (!tg::valid(typeId) || tg::builtinOf(typeId) != EcoBuiltin::Array) return fail("beginArray: not an Array type");
    frames_.push_back(Frame{FrameKind::Array, typeId, static_cast<uint32_t>(stack_.size()), 0});
    return true;
}

bool Builder::beginTuple(uint32_t typeId) {
    if (!tg::valid(typeId) || tg::info(typeId).kind != EcoTypeKind::Tuple) return fail("beginTuple: not a tuple type");
    frames_.push_back(
        Frame{FrameKind::Tuple, typeId, static_cast<uint32_t>(stack_.size()), tg::info(typeId).data.tuple.arity});
    return true;
}

bool Builder::beginRecord(uint32_t typeId) {
    if (!tg::valid(typeId) || tg::info(typeId).kind != EcoTypeKind::Record) return fail("beginRecord: not a record type");
    const EcoTypeInfo& t = tg::info(typeId);
    Frame f{FrameKind::Record, typeId, static_cast<uint32_t>(stack_.size()), t.data.record.field_count};
    f.seen.assign(t.data.record.field_count, false);
    // One placeholder per slot, in layout order, of the field's static kind (a boxed one holds unit until set).
    for (uint32_t i = 0; i < t.data.record.field_count; ++i) {
        uint8_t k = staticKind(tg::fieldType(t.data.record.first_field + i));
        Unboxable u;
        if (k == 0) {
            u.p = alloc::unit();
        } else {
            u.i = 0;
        }
        stack_.push(u, k);
    }
    frames_.push_back(std::move(f));
    return true;
}

bool Builder::selectField(std::string_view name) {
    if (frames_.empty() || frames_.back().kind != FrameKind::Record) return fail("selectField outside a record");
    const EcoTypeInfo& t = tg::info(frames_.back().typeId);
    for (uint32_t i = 0; i < t.data.record.field_count; ++i) {
        const char* n = tg::fieldName(t.data.record.first_field + i);
        if (n && name == n) return selectSlot(i);
    }
    return fail("the record has no field `" + std::string(name) + "`");
}

bool Builder::selectSlot(uint32_t slot) {
    if (frames_.empty() || frames_.back().kind != FrameKind::Record) return fail("selectSlot outside a record");
    Frame& f = frames_.back();
    const EcoTypeInfo& t = tg::info(f.typeId);
    if (slot >= t.data.record.field_count) return fail("selectSlot: no such field");
    if (f.seen[slot]) {
        const char* n = tg::fieldName(t.data.record.first_field + slot);
        return fail("the record field `" + std::string(n ? n : "?") + "` is given twice");
    }
    f.selected = static_cast<int32_t>(slot);
    return true;
}

bool Builder::beginCtor(uint32_t typeId, std::string_view ctorName) {
    if (!customKindOk(typeId, "beginCtor")) return false;
    const EcoTypeInfo& t = tg::info(typeId);
    const uint32_t start = static_cast<uint32_t>(stack_.size());
    if (t.kind == EcoTypeKind::Nullable) {
        // REP_CONSTANT_003, HEAP_085: the nullary constructor is the type's null word, the other its field.
        const auto& nl = t.data.nullable;
        const char* nullName = tg::string(nl.null_name & 0xFFFFFu);
        const char* valueName = tg::string(nl.value_name);
        if (nullName && ctorName == nullName) return pushBoxed(hpFromBits(nullableNullWord(nl.null_name)));
        if (!valueName || ctorName != valueName) return fail("the type has no constructor `" + std::string(ctorName) + "`");
        Frame f{FrameKind::Wrap, typeId, start, 1};
        f.boxedOnly = true;
        frames_.push_back(std::move(f));
        return true;
    }
    for (uint32_t i = 0; i < t.data.custom.ctor_count; ++i) {
        const EcoCtorInfo* c = tg::ctorAt(t, i);
        const char* n = tg::ctorName(c);
        if (!n || ctorName != n) continue;
        uint32_t fields = tg::ctorFieldCount(c);
        if (fields == 0) {
            // Maybe's Nothing is the Empty constant (HEAP_010); any other nullary constructor its null-cons
            // word (HEAP_044), which a Tagged type keeps untagged (HEAP_086).
            if (t.kind == EcoTypeKind::Custom && tg::builtinOf(typeId) == EcoBuiltin::Maybe)
                return pushBoxed(alloc::nothing());
            return pushBoxed(hpFromBits(nullConsWordFor(c->ctor_id)));
        }
        if (t.kind == EcoTypeKind::Wrapper && tg::builtinOf(typeId) != EcoBuiltin::Set) {
            // An erased wrapper (MONO_031) is its one field.
            frames_.push_back(Frame{FrameKind::Wrap, typeId, start, 1});
            return true;
        }
        if (t.kind == EcoTypeKind::Tagged && tg::ctorIsBare(c)) {
            // A bare constructor is its one boxed field's word, tagged with its id.
            Frame f{FrameKind::Wrap, typeId, start, 1};
            f.ctorId = static_cast<uint16_t>(c->ctor_id);
            f.tagged = true;
            f.boxedOnly = true;
            frames_.push_back(std::move(f));
            return true;
        }
        Frame f{FrameKind::Ctor, typeId, start, fields};
        f.ctorId = static_cast<uint16_t>(c->ctor_id);
        // A Tagged type's boxed constructor other than index 0 carries its id in its word too.
        f.tagged = t.kind == EcoTypeKind::Tagged && c->ctor_id != 0;
        frames_.push_back(std::move(f));
        return true;
    }
    return fail("the type has no constructor `" + std::string(ctorName) + "`");
}

bool Builder::beginMaybe(uint32_t typeId, bool just) {
    if (!tg::valid(typeId) || tg::builtinOf(typeId) != EcoBuiltin::Maybe) return fail("beginMaybe: not a Maybe type");
    if (!customKindOk(typeId, "beginMaybe")) return false;
    // A Maybe the compiler made nullable or tagged is built as its constructors are.
    if (tg::info(typeId).kind != EcoTypeKind::Custom) return beginCtor(typeId, just ? "Just" : "Nothing");
    if (!just) return pushBoxed(alloc::nothing());
    Frame f{FrameKind::Just, typeId, static_cast<uint32_t>(stack_.size()), 1};
    f.ctorId = 0;  // Just
    frames_.push_back(std::move(f));
    return true;
}

bool Builder::beginDict(uint32_t typeId) {
    if (!tg::valid(typeId) || tg::builtinOf(typeId) != EcoBuiltin::Dict) return fail("beginDict: not a Dict type");
    frames_.push_back(Frame{FrameKind::Dict, typeId, static_cast<uint32_t>(stack_.size()), 0});
    return true;
}

bool Builder::beginSet(uint32_t typeId) {
    if (!tg::valid(typeId) || tg::builtinOf(typeId) != EcoBuiltin::Set) return fail("beginSet: not a Set type");
    frames_.push_back(Frame{FrameKind::Set, typeId, static_cast<uint32_t>(stack_.size()), 0});
    return true;
}

bool Builder::end() {
    if (frames_.empty()) return fail("end without an open container");
    Frame f = frames_.back();
    const size_t base = f.base;
    const size_t n = stack_.size() - base;
    HPointer built;

    switch (f.kind) {
    case FrameKind::List:
    case FrameKind::Array: {
        uint32_t elemType =
            f.kind == FrameKind::List ? tg::info(f.typeId).data.list.elem_type_id : tg::arrayElemType(f.typeId);
        uint8_t kind = staticKind(elemType);
        alloc::RootedElems sub(n);
        for (size_t i = 0; i < n; ++i) {
            if (stack_.kind(base + i) != kind) return fail("an element has the wrong kind for the element type");
            sub.push(stack_.get(base + i), kind);
        }
        built = f.kind == FrameKind::List ? alloc::listFromUnboxables(sub) : alloc::buildElmArray(sub, kind);
        break;
    }
    case FrameKind::Tuple: {
        if (n != f.expected) return fail("a tuple needs exactly its arity of values");
        u32 mask = 0;
        for (size_t i = 0; i < n; ++i) mask |= static_cast<u32>(stack_.kind(base + i)) << (2 * i);
        built = n == 2 ? alloc::tuple2(stack_.get(base), stack_.get(base + 1), mask)
                       : alloc::tuple3(stack_.get(base), stack_.get(base + 1), stack_.get(base + 2), mask);
        break;
    }
    case FrameKind::Record: {
        if (f.selected >= 0 || f.filled != f.expected) {
            const EcoTypeInfo& t = tg::info(f.typeId);
            for (uint32_t i = 0; i < f.seen.size(); ++i)
                if (!f.seen[i]) {
                    const char* fn = tg::fieldName(t.data.record.first_field + i);
                    return fail("the record field `" + std::string(fn ? fn : "?") + "` is missing");
                }
            return fail("a record field was selected but not given");
        }
        std::vector<Unboxable> values(n);
        std::vector<u8> kinds(n);
        for (size_t i = 0; i < n; ++i) {
            values[i] = stack_.get(base + i);
            kinds[i] = stack_.kind(base + i);
        }
        built = alloc::record(values, kinds);
        break;
    }
    case FrameKind::Ctor:
    case FrameKind::Just: {
        if (n != f.expected) return fail("a constructor needs exactly its number of arguments");
        std::vector<Unboxable> values(n);
        std::vector<u8> kinds(n);
        for (size_t i = 0; i < n; ++i) {
            values[i] = stack_.get(base + i);
            kinds[i] = stack_.kind(base + i);
        }
        built = alloc::custom(f.ctorId, values, kinds);
        if (f.tagged) built = hpFromBits(hpBits(built) | (static_cast<uint64_t>(f.ctorId) << 43));
        break;
    }
    case FrameKind::Wrap: {
        if (n != 1) return fail("a constructor needs exactly its number of arguments");
        Unboxable v = stack_.get(base);
        const uint8_t kind = stack_.kind(base);
        if (f.boxedOnly && kind != 0) return fail("an optimised constructor's argument must be boxed");
        if (f.tagged) v.p = hpFromBits(hpBits(v.p) | (static_cast<uint64_t>(f.ctorId) << 43));
        stack_.truncate(base);
        frames_.pop_back();
        return push(v, kind);
    }
    case FrameKind::Dict:
    case FrameKind::Set: {
        const bool isDict = f.kind == FrameKind::Dict;
        const uint32_t dictType = isDict ? f.typeId : tg::setDictType(f.typeId);
        const uint32_t keyType = tg::dictKeyType(dictType);
        const size_t stride = isDict ? 2 : 1;
        if (n % stride != 0) return fail("a Dict needs a value for every key");
        const size_t entries = n / stride;
        // Sort the entries by key (Elm's compare), stably, so that of equal keys the last given stays last.
        std::vector<size_t> order(entries);
        for (size_t i = 0; i < entries; ++i) order[i] = i;
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            size_t ka = base + a * stride, kb = base + b * stride;
            return alloc::compareComparable(stack_.get(ka), stack_.kind(ka), stack_.get(kb), stack_.kind(kb), keyType) < 0;
        });
        alloc::RootedElems kv(entries * 2);
        for (size_t j = 0; j < entries; ++j) {
            // Keep only the last of a run of equal keys (Dict.fromList's last-wins).
            if (j + 1 < entries) {
                size_t ka = base + order[j] * stride, kb = base + order[j + 1] * stride;
                if (alloc::compareComparable(stack_.get(ka), stack_.kind(ka), stack_.get(kb), stack_.kind(kb), keyType) == 0)
                    continue;
            }
            size_t at = base + order[j] * stride;
            kv.push(stack_.get(at), stack_.kind(at));
            if (isDict) {
                kv.push(stack_.get(at + 1), stack_.kind(at + 1));
            } else {
                kv.push(boxedU(alloc::unit()), 0);
            }
        }
        built = alloc::dictFromSorted(kv, 0, kv.size() / 2);
        if (!isDict && tg::info(f.typeId).kind != EcoTypeKind::Wrapper) {
            const EcoCtorInfo* setCtor = tg::ctorAt(tg::info(f.typeId), 0);
            built = alloc::custom1(static_cast<u16>(setCtor ? setCtor->ctor_id : 0), boxedU(built), 0);
        }
        break;
    }
    }

    stack_.truncate(base);
    frames_.pop_back();
    return pushBoxed(built);
}

bool Builder::finish(HPointer* out) {
    if (!frames_.empty()) return fail("finish with a container still open");
    if (stack_.size() != 1) return fail(stack_.empty() ? "finish with no value built" : "finish with more than one value");
    *out = alloc::boxElement(stack_.get(0), stack_.kind(0));
    return true;
}

}  // namespace dyn
}  // namespace Elm
