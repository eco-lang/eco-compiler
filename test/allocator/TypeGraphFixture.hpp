// Code that must know the Elm type of a value reads the registered type graph, which describes the types of a program
// and normally comes from a compiled one. This header lets a unit test make a graph by hand instead, with just the
// types it needs.
//
// `FixtureGraph` builds the graph. Each function that adds a type returns its type id, the number by which later types
// and the readers in `TypeGraph.hpp` refer to it. `ScopedGraph` registers a finished graph for the length of a scope.
// `TypeInfo.hpp` defines the entries of a graph and what their numbers mean.
//
//     fixture::FixtureGraph fg;
//     const uint32_t tInt = fg.prim(Elm::EcoPrimKind::Int);
//     const uint32_t tInts = fg.list(tInt);
//     fixture::ScopedGraph scope(fg.finish());
//
// Nothing here checks that the graph makes sense. A reference to a type id that does not exist, or a constructor
// description that does not fit the kind of its type, goes into the graph as given.

#ifndef TYPE_GRAPH_FIXTURE_HPP
#define TYPE_GRAPH_FIXTURE_HPP

#include "../../runtime/src/allocator/TypeGraph.hpp"
#include "../../runtime/src/allocator/TypeInfo.hpp"

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace fixture {

/// One constructor of a type to be added with `FixtureGraph::custom` or `customAt`.
struct CtorSpec {
    std::string name;
    uint32_t ctorId;  ///< The number that identifies the constructor in a value. It need not be its position.
    std::vector<uint32_t> fieldTypes;  ///< The type ids of the fields, in slot order.
    bool bare = false;  ///< Marks a bare constructor, which only a `Tagged` type can have.
};

/// A type graph under construction, and the owner of its contents once it is finished.
///
/// Types are numbered from 0 in the order in which they are added or reserved. The graph that `finish` returns belongs
/// to this object and points into it, so the object must stay in place, unchanged, for as long as that graph is
/// registered or read. A copy has the same types, but must have its own `finish` called to give a graph independent of
/// the original.
class FixtureGraph {
public:
    /// Creates a graph with no types.
    FixtureGraph() { strs_.reserve(256); }

    /// Returns the index of the string `s` in the graph, adding `s` if it is not there yet. The functions that add
    /// types call this for the names they are given.
    uint32_t str(const std::string& s) {
        for (size_t i = 0; i < strs_.size(); ++i)
            if (strs_[i] == s) return static_cast<uint32_t>(i);
        strs_.push_back(s);
        return static_cast<uint32_t>(strs_.size() - 1);
    }

    /// Adds the primitive type `k` and returns its type id.
    uint32_t prim(Elm::EcoPrimKind k) {
        Elm::EcoTypeInfo t{};
        t.kind = Elm::EcoTypeKind::Primitive;
        t.data.primitive.prim_kind = k;
        return add(t);
    }

    /// Adds the type of lists whose elements have the type id `elem`, and returns its type id.
    uint32_t list(uint32_t elem) {
        Elm::EcoTypeInfo t{};
        t.kind = Elm::EcoTypeKind::List;
        t.data.list.elem_type_id = elem;
        return add(t);
    }

    /// Adds the type of tuples whose elements have the type ids `elems`, in order, and returns its type id. Elm has
    /// only pairs and triples, but the length is not checked.
    uint32_t tuple(const std::vector<uint32_t>& elems) {
        Elm::EcoTypeInfo t{};
        t.kind = Elm::EcoTypeKind::Tuple;
        t.data.tuple.arity = static_cast<uint16_t>(elems.size());
        t.data.tuple.first_field = static_cast<uint32_t>(fields_.size());
        for (uint32_t e : elems) fields_.push_back(Elm::EcoFieldInfo{0, e});
        return add(t);
    }

    /// Adds a record type and returns its type id. `layoutOrder` gives the name and type id of each field, in the order
    /// of the slots in the heap object. The order of the fields by name, which a graph also records, is worked out
    /// here.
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

    /// Returns a new type id whose type is to be given later with `customAt`, so that a recursive type can refer to
    /// itself and mutually recursive types to each other. Until then its entry reads as the primitive type Int.
    uint32_t reserve() { return add(Elm::EcoTypeInfo{}); }

    /// Adds a type described by its constructors, and returns its type id. The parameters are those of `customAt`.
    uint32_t custom(const std::string& name, const std::vector<CtorSpec>& ctors,
                    Elm::EcoTypeKind kind = Elm::EcoTypeKind::Custom, Elm::EcoBuiltin builtin = Elm::EcoBuiltin::None,
                    uint8_t flags = 0, const std::vector<uint32_t>& args = {}) {
        return customAt(reserve(), name, ctors, kind, builtin, flags, args);
    }

    /// Makes `id` a type described by its constructors, replacing what its entry held, and returns `id`.
    ///
    /// `id` must be a type id that this object has returned; nothing checks it. `name` is the type's name in the form
    /// "Module.Name". `kind` must be `Custom`, `Wrapper` or `Tagged`, the kinds that a graph describes by constructors.
    /// `flags` holds `kTypeOpaque` and `kTypeFunctionBearing` bits, and `args` the type ids of the type's arguments.
    /// The fields of each constructor are named `field0`, `field1` and so on.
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

    /// Adds a `Nullable` type and returns its type id. Such a type has a constructor `nullName` without fields and a
    /// constructor `valueName` with one field, of type `fieldType`.
    ///
    /// `nullCons` and `wordIndex` choose the constant word that stands for `nullName`. If `nullCons` is true, it is the
    /// null-cons word with the index `wordIndex`. Otherwise it is Empty if `wordIndex` is 0, and the spare word of that
    /// index if not. `Heap.hpp` defines these words, at `nullConsWordFor` and `spareWordFor`. `wordIndex` must be less
    /// than 1024; nothing checks it. `nullFirst` says that `nullName` is declared before `valueName`.
    uint32_t nullable(uint32_t fieldType, const std::string& nullName, const std::string& valueName,
                      bool nullCons, uint32_t wordIndex, bool nullFirst = false) {
        Elm::EcoTypeInfo t{};
        t.kind = Elm::EcoTypeKind::Nullable;
        t.data.nullable.field_type_id = fieldType;
        t.data.nullable.null_name = str(nullName) | (nullCons ? (1u << 20) : 0u) | (wordIndex << 21) |
                                    (nullFirst ? (1u << 31) : 0u);
        t.data.nullable.value_name = str(valueName);
        return add(t);
    }

    /// Adds the type of functions that take arguments of the types `args` and return `result`, and returns its type id.
    uint32_t function(const std::vector<uint32_t>& args, uint32_t result) {
        Elm::EcoTypeInfo t{};
        t.kind = Elm::EcoTypeKind::Function;
        t.data.function.first_arg_type = static_cast<uint32_t>(funcArgs_.size());
        t.data.function.arg_count = static_cast<uint16_t>(args.size());
        t.data.function.result_type_id = result;
        for (uint32_t a : args) funcArgs_.push_back(a);
        return add(t);
    }

    /// Adds a type variable without a constraint, and returns its type id.
    uint32_t var() {
        Elm::EcoTypeInfo t{};
        t.kind = Elm::EcoTypeKind::Polymorphic;
        t.data.polymorphic.constraint = Elm::EcoConstraintKind::EcoValue;
        return add(t);
    }

    /// Completes the graph and returns it. Call this once, after adding the last type.
    ///
    /// The result is not null. It is valid until this object is destroyed, moved from or assigned to. A call to another
    /// function of this object may change or invalidate it too, and a second call to `finish` rewrites it in place.
    /// Neither must happen while it is registered.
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
    /// Adds the type `t` with the metadata `m`, and returns its type id, which it also writes into the entry. `items`
    /// are the type's metadata items: the type arguments of a custom type, or the slots of a record in the order of the
    /// field names. `finish` sets the members of `m` that locate them. The default `m` is that of a type without a
    /// name.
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
    std::vector<const char*> strPtrs_;  ///< Made by `finish` from `strs_`, so it is out of date once a string is added.
    std::vector<Elm::EcoTypeMeta> metas_;
    std::vector<std::vector<uint32_t>> itemLists_;  ///< The metadata items of each type, by type id.
    std::vector<uint32_t> items_;  ///< Made by `finish`: all of `itemLists_`, end to end.
    Elm::EcoTypeGraph g_{};  ///< Filled in by `finish`. Its pointers refer to the vectors above.
};

/// The registration of a type graph, for the whole process, from construction until destruction.
///
/// The destructor registers again the graph that was registered before, or none if there was none. Scopes that overlap
/// must therefore end in the reverse of the order in which they began. A `ScopedGraph` cannot be copied or moved.
class ScopedGraph {
public:
    /// Registers `g`, or leaves no graph registered if `g` is null. The graph is not copied, so it must outlive this
    /// object.
    explicit ScopedGraph(const Elm::EcoTypeGraph* g) : prev_(Elm::tg::graph()) { Elm::tg::setGraph(g); }
    ~ScopedGraph() { Elm::tg::setGraph(prev_); }
    ScopedGraph(const ScopedGraph&) = delete;
    ScopedGraph& operator=(const ScopedGraph&) = delete;

private:
    /// The graph to restore, or null if there was none. Not owned; it must outlive this object.
    const Elm::EcoTypeGraph* prev_;
};

}  // namespace fixture

#endif  // TYPE_GRAPH_FIXTURE_HPP
