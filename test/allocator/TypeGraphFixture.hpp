/**
 * A type graph built by hand for unit tests of the type-graph readers (runtime TypeGraph.hpp) and of the
 * Dynamic kernels (plans/dynamic.md), which otherwise get their graph from a compiled program.
 *
 * `FixtureGraph` owns its arrays; add types, call `finish()`, and register it for a scope with
 * `ScopedGraph`, which restores the previously registered graph on destruction.
 */

#ifndef TYPE_GRAPH_FIXTURE_HPP
#define TYPE_GRAPH_FIXTURE_HPP

#include "../../runtime/src/allocator/TypeGraph.hpp"
#include "../../runtime/src/allocator/TypeInfo.hpp"

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace fixture {

struct CtorSpec {
    std::string name;
    uint32_t ctorId;
    std::vector<uint32_t> fieldTypes;
    bool bare = false;  // a bare constructor of a Tagged type
};

class FixtureGraph {
public:
    FixtureGraph() { strs_.reserve(256); }

    uint32_t str(const std::string& s) {
        for (size_t i = 0; i < strs_.size(); ++i)
            if (strs_[i] == s) return static_cast<uint32_t>(i);
        strs_.push_back(s);
        return static_cast<uint32_t>(strs_.size() - 1);
    }

    uint32_t prim(Elm::EcoPrimKind k) {
        Elm::EcoTypeInfo t{};
        t.kind = Elm::EcoTypeKind::Primitive;
        t.data.primitive.prim_kind = k;
        return add(t);
    }

    uint32_t list(uint32_t elem) {
        Elm::EcoTypeInfo t{};
        t.kind = Elm::EcoTypeKind::List;
        t.data.list.elem_type_id = elem;
        return add(t);
    }

    uint32_t tuple(const std::vector<uint32_t>& elems) {
        Elm::EcoTypeInfo t{};
        t.kind = Elm::EcoTypeKind::Tuple;
        t.data.tuple.arity = static_cast<uint16_t>(elems.size());
        t.data.tuple.first_field = static_cast<uint32_t>(fields_.size());
        for (uint32_t e : elems) fields_.push_back(Elm::EcoFieldInfo{0, e});
        return add(t);
    }

    /// A record whose fields are given in heap layout order; its name order is computed.
    uint32_t record(const std::vector<std::pair<std::string, uint32_t>>& layoutOrder) {
        Elm::EcoTypeInfo t{};
        t.kind = Elm::EcoTypeKind::Record;
        t.data.record.first_field = static_cast<uint32_t>(fields_.size());
        t.data.record.field_count = static_cast<uint32_t>(layoutOrder.size());
        for (const auto& f : layoutOrder) fields_.push_back(Elm::EcoFieldInfo{str(f.first), f.second});
        std::vector<uint32_t> order(layoutOrder.size());
        for (size_t i = 0; i < order.size(); ++i) order[i] = static_cast<uint32_t>(i);
        std::sort(order.begin(), order.end(),
                  [&](uint32_t a, uint32_t b) { return layoutOrder[a].first < layoutOrder[b].first; });
        return add(t, Elm::EcoTypeMeta{0xFFFFFFFFu, 0, 0, 0, 0}, order);
    }

    /// Reserves a type id, to be filled by `custom(id, ...)` (for recursive types).
    uint32_t reserve() { return add(Elm::EcoTypeInfo{}); }

    uint32_t custom(const std::string& name, const std::vector<CtorSpec>& ctors,
                    Elm::EcoTypeKind kind = Elm::EcoTypeKind::Custom, Elm::EcoBuiltin builtin = Elm::EcoBuiltin::None,
                    uint8_t flags = 0, const std::vector<uint32_t>& args = {}) {
        return customAt(reserve(), name, ctors, kind, builtin, flags, args);
    }

    uint32_t customAt(uint32_t id, const std::string& name, const std::vector<CtorSpec>& ctors,
                      Elm::EcoTypeKind kind = Elm::EcoTypeKind::Custom, Elm::EcoBuiltin builtin = Elm::EcoBuiltin::None,
                      uint8_t flags = 0, const std::vector<uint32_t>& args = {}) {
        Elm::EcoTypeInfo t{};
        t.type_id = id;
        t.kind = kind;
        t.data.custom.first_ctor = static_cast<uint32_t>(ctors_.size());
        t.data.custom.ctor_count = static_cast<uint32_t>(ctors.size());
        for (const auto& c : ctors) {
            Elm::EcoCtorInfo ci{};
            ci.ctor_id = c.ctorId;
            ci.name_index = str(c.name);
            ci.first_field = static_cast<uint32_t>(fields_.size());
            ci.field_count = static_cast<uint32_t>(c.fieldTypes.size()) | (c.bare ? 0x80000000u : 0u);
            for (size_t i = 0; i < c.fieldTypes.size(); ++i)
                fields_.push_back(Elm::EcoFieldInfo{str("field" + std::to_string(i)), c.fieldTypes[i]});
            ctors_.push_back(ci);
        }
        types_[id] = t;
        metas_[id] = Elm::EcoTypeMeta{str(name), 0, 0, static_cast<uint8_t>(builtin), flags};
        itemLists_[id] = args;
        return id;
    }

    uint32_t nullable(uint32_t fieldType, const std::string& nullName, const std::string& valueName,
                      bool nullCons, uint32_t wordIndex) {
        Elm::EcoTypeInfo t{};
        t.kind = Elm::EcoTypeKind::Nullable;
        t.data.nullable.field_type_id = fieldType;
        t.data.nullable.null_name = str(nullName) | (nullCons ? (1u << 20) : 0u) | (wordIndex << 21);
        t.data.nullable.value_name = str(valueName);
        return add(t);
    }

    uint32_t function(const std::vector<uint32_t>& args, uint32_t result) {
        Elm::EcoTypeInfo t{};
        t.kind = Elm::EcoTypeKind::Function;
        t.data.function.first_arg_type = static_cast<uint32_t>(funcArgs_.size());
        t.data.function.arg_count = static_cast<uint16_t>(args.size());
        t.data.function.result_type_id = result;
        for (uint32_t a : args) funcArgs_.push_back(a);
        return add(t);
    }

    uint32_t var() {
        Elm::EcoTypeInfo t{};
        t.kind = Elm::EcoTypeKind::Polymorphic;
        t.data.polymorphic.constraint = Elm::EcoConstraintKind::EcoValue;
        return add(t);
    }

    /// Lays the arrays out and fills the root. Call once, after the last type.
    const Elm::EcoTypeGraph* finish() {
        strPtrs_.clear();
        for (const auto& s : strs_) strPtrs_.push_back(s.c_str());
        items_.clear();
        for (size_t i = 0; i < types_.size(); ++i) {
            metas_[i].first_item = static_cast<uint32_t>(items_.size());
            metas_[i].item_count = static_cast<uint16_t>(itemLists_[i].size());
            for (uint32_t x : itemLists_[i]) items_.push_back(x);
        }
        g_ = Elm::EcoTypeGraph{};
        g_.types = types_.data();
        g_.type_count = static_cast<uint32_t>(types_.size());
        g_.fields = fields_.data();
        g_.field_count = static_cast<uint32_t>(fields_.size());
        g_.ctors = ctors_.data();
        g_.ctor_count = static_cast<uint32_t>(ctors_.size());
        g_.function_arg_type_ids = funcArgs_.data();
        g_.function_arg_type_count = static_cast<uint32_t>(funcArgs_.size());
        g_.strings = strPtrs_.data();
        g_.string_count = static_cast<uint32_t>(strPtrs_.size());
        g_.meta = metas_.data();
        g_.meta_count = static_cast<uint32_t>(metas_.size());
        g_.meta_items = items_.data();
        g_.meta_item_count = static_cast<uint32_t>(items_.size());
        return &g_;
    }

private:
    uint32_t add(Elm::EcoTypeInfo t, Elm::EcoTypeMeta m = Elm::EcoTypeMeta{0xFFFFFFFFu, 0, 0, 0, 0},
                 std::vector<uint32_t> items = {}) {
        uint32_t id = static_cast<uint32_t>(types_.size());
        t.type_id = id;
        types_.push_back(t);
        metas_.push_back(m);
        itemLists_.push_back(std::move(items));
        return id;
    }

    std::vector<Elm::EcoTypeInfo> types_;
    std::vector<Elm::EcoFieldInfo> fields_;
    std::vector<Elm::EcoCtorInfo> ctors_;
    std::vector<uint32_t> funcArgs_;
    std::vector<std::string> strs_;
    std::vector<const char*> strPtrs_;
    std::vector<Elm::EcoTypeMeta> metas_;
    std::vector<std::vector<uint32_t>> itemLists_;
    std::vector<uint32_t> items_;
    Elm::EcoTypeGraph g_{};
};

/// Registers a graph for the life of the object, restoring the previous one after.
class ScopedGraph {
public:
    explicit ScopedGraph(const Elm::EcoTypeGraph* g) : prev_(Elm::tg::graph()) { Elm::tg::setGraph(g); }
    ~ScopedGraph() { Elm::tg::setGraph(prev_); }
    ScopedGraph(const ScopedGraph&) = delete;
    ScopedGraph& operator=(const ScopedGraph&) = delete;

private:
    const Elm::EcoTypeGraph* prev_;
};

}  // namespace fixture

#endif  // TYPE_GRAPH_FIXTURE_HPP
