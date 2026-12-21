//===- TypeGraph.hpp - Reading the program's type graph and values by type -===//
//
// The type graph (TypeInfo.hpp) describes every type the program's typed printers and its Dynamic values
// refer to; `eco_register_type_graph` registers it at startup. This header is the one way to reach it:
//
//   - `tg::graph()` and small accessors for types, constructors, fields, strings and the metadata the
//     compiler adds (type names and arguments, builtin kinds, opaque flags, record field-name order);
//   - a one-level walker that reads a value of a given type: `view` classifies it (a primitive, a list, a
//     constructor with its children, ...), `child` reads one child, and the cursors walk the elements of a
//     List, an elm/core Array, Dict or Set.
//
// The walker never allocates. Every pointer it returns into the heap is valid only until the next
// allocation, which may move objects; a caller that allocates while walking must first copy the slots it
// still needs into a rooted buffer (RootedSlots.hpp).
//
// A value of a type the compiler optimised (an erased Wrapper, a Nullable type, a Tagged union, HEAP_086)
// and a Hashed view (HEAP_091) are read as their source types: `view` peels them, so a reader sees the
// constructors the program declared (plans/dynamic.md).
//
//===----------------------------------------------------------------------===//

#ifndef ECO_TYPE_GRAPH_H
#define ECO_TYPE_GRAPH_H

#include "Allocator.hpp"
#include "Heap.hpp"
#include "HeapHelpers.hpp"
#include "TypeInfo.hpp"

#include <atomic>

#include <cstdint>
#include <string>

namespace Elm {
namespace tg {

/// The type id meaning "no type".
constexpr uint32_t kNoType = 0xFFFFFFFFu;

namespace detail {
// The registered graph, shared by every thread. Set at startup on the eco thread, and read by host threads too
// (a host building a value before or while the program runs, plans/native-port-values.md), hence atomic. Read
// only through `graph()`; the accessors below are inline so a kernel walking values calls none of them.
extern std::atomic<const EcoTypeGraph*> g_graph;
}  // namespace detail

/// Returns the registered type graph, or null before `eco_register_type_graph` ran.
inline const EcoTypeGraph* graph() { return detail::g_graph.load(std::memory_order_acquire); }

/// Registers `g` as the type graph for every thread (`eco_register_type_graph`); tests swap fixtures with it.
/// Registering the graph already registered changes nothing.
void setGraph(const EcoTypeGraph* g);

/// Returns a count that rises whenever a different graph is registered.
uint32_t graphGeneration();

/// The text form of `g` (null gives a "none" form): every count, every entry of every array, `data` of each type
/// as its 12 raw bytes and each string escaped, one line per entry. Two graphs are equal for every reader iff
/// their texts are equal; the type-descriptor oracle compares the graph registered from descriptors with the one
/// from the table form of the same program (CGEN_110, HEAP_107).
std::string dumpText(const EcoTypeGraph* g);

/// With `ECO_DUMP_TYPE_GRAPH` set to a path, or to `stderr`, writes `dumpText(g)` there, once per graph. Called by
/// the two registration entry points compiled code uses (`eco_register_type_graph`, `eco_register_type_descs`).
void dumpGraphIfRequested(const EcoTypeGraph* g);

/// Returns whether a graph is registered and `id` is one of its type ids.
inline bool valid(uint32_t id) {
    const EcoTypeGraph* g = graph();
    return g && g->types && id < g->type_count;
}

/// Returns type `id`, which must be `valid`.
inline const EcoTypeInfo& info(uint32_t id) { return graph()->types[id]; }

/// Returns string `idx` of the graph, or null when it has none.
inline const char* string(uint32_t idx) {
    const EcoTypeGraph* g = graph();
    if (!g || !g->strings || idx >= g->string_count) return nullptr;
    return g->strings[idx];
}

/// Returns the `i`th constructor of the Custom, Wrapper or Tagged type `t`, or null.
inline const EcoCtorInfo* ctorAt(const EcoTypeInfo& t, uint32_t i) {
    const EcoTypeGraph* g = graph();
    if (!g || !g->ctors || i >= t.data.custom.ctor_count) return nullptr;
    uint32_t at = t.data.custom.first_ctor + i;
    return at < g->ctor_count ? &g->ctors[at] : nullptr;
}

/// Returns the constructor of the Custom, Wrapper or Tagged type `t` whose id is `ctorId`, or null. A
/// constructor's id is its heap tag, not always its index (Dict nodes are 0xFFFF).
const EcoCtorInfo* findCtor(const EcoTypeInfo& t, uint32_t ctorId);

/// Returns the number of fields of `c` (a Tagged type marks a bare constructor in bit 31).
inline uint32_t ctorFieldCount(const EcoCtorInfo* c) { return c->field_count & 0x7FFFFFFFu; }

/// Returns whether `c`, a constructor of a Tagged type, is bare: its value is its one field's word, tagged.
inline bool ctorIsBare(const EcoCtorInfo* c) { return (c->field_count & 0x80000000u) != 0; }

/// Returns the name of `c`, or null.
inline const char* ctorName(const EcoCtorInfo* c) { return c ? string(c->name_index) : nullptr; }

/// Returns the type of entry `fieldIndex` of the graph's `fields`, or `kNoType`.
inline uint32_t fieldType(uint32_t fieldIndex) {
    const EcoTypeGraph* g = graph();
    if (!g || !g->fields || fieldIndex >= g->field_count) return kNoType;
    return g->fields[fieldIndex].type_id;
}

/// Returns the type of field `i` of `c`, or `kNoType`.
inline uint32_t ctorFieldType(const EcoCtorInfo* c, uint32_t i) {
    if (!c || i >= ctorFieldCount(c)) return kNoType;
    return fieldType(c->first_field + i);
}

/// Returns the name of entry `fieldIndex` of the graph's `fields`, or null.
const char* fieldName(uint32_t fieldIndex);

// ---------------------------------------------------------------------------------------------------
// Metadata (absent in hand-written tables: then nothing is named and only Dict, Set and Array are
// recognised, by their constructor names, as the printer always did)
// ---------------------------------------------------------------------------------------------------

/// Returns the metadata of type `id`, or null.
inline const EcoTypeMeta* meta(uint32_t id) {
    const EcoTypeGraph* g = graph();
    if (!g || !g->meta || id >= g->meta_count) return nullptr;
    return &g->meta[id];
}

namespace detail {
// `builtinOf` for a type without metadata: elm/core's containers recognised by their constructor names.
EcoBuiltin builtinByCtorNames(uint32_t id);
}  // namespace detail

/// Returns which builtin type `id` is.
inline EcoBuiltin builtinOf(uint32_t id) {
    if (const EcoTypeMeta* m = meta(id)) return static_cast<EcoBuiltin>(m->builtin);
    return detail::builtinByCtorNames(id);
}

/// Returns whether `id` is an opaque kernel type: its Elm declaration doesn't describe its values.
inline bool isOpaque(uint32_t id) {
    const EcoTypeMeta* m = meta(id);
    return m && (m->flags & kTypeOpaque) != 0;
}

/// Returns whether `id` is an opaque type whose values hold closures (Cmd, Task, Decoder, ...).
inline bool isFunctionBearing(uint32_t id) {
    const EcoTypeMeta* m = meta(id);
    return m && (m->flags & kTypeFunctionBearing) != 0;
}

/// Appends the Elm text of the type `id` to `out` ("List (Maybe Int)", "{ a : Int }", "Cmd msg"), in
/// parentheses when `nested` and it has arguments or arrows; deeper than 32 levels it gives "...".
void appendTypeName(uint32_t id, std::string& out, bool nested = false, int depth = 0);

/// Returns the qualified name ("Module.Name") of the custom type `id`, or null for a structural type.
const char* typeName(uint32_t id);

/// Returns the number of type arguments of the custom type `id` (0 without metadata).
uint32_t typeArgCount(uint32_t id);

/// Returns type argument `i` of the custom type `id`.
uint32_t typeArg(uint32_t id, uint32_t i);

/// Returns the slot of the `k`th field of the record type `id` in field-name order; without metadata, `k`.
uint32_t recordSlotInNameOrder(uint32_t id, uint32_t k);

/// Returns the key or value type of the elm/core Dict type `dictType` (from its node constructor), or
/// `kNoType`.
uint32_t dictKeyType(uint32_t dictType);
uint32_t dictValueType(uint32_t dictType);

/// Returns the Dict type of the elm/core Set type `setType` (its one constructor's field), or `kNoType`.
uint32_t setDictType(uint32_t setType);

/// Returns the element type of the elm/core Array type `arrayType`, or `kNoType`.
uint32_t arrayElemType(uint32_t arrayType);

// ---------------------------------------------------------------------------------------------------
// The one-level walker
// ---------------------------------------------------------------------------------------------------

/// A value as it sits in a slot: its word, its slot kind (0 boxed, 1 Int, 2 Float, 3 Char) and its type.
struct Slot {
    uint64_t bits = 0;
    uint32_t kind = 0;
    uint32_t type = kNoType;
};

/// What a value is, read at its type.
enum class Form : uint8_t {
    Prim,      // Int, Float, Char, Bool, String or unit: `slot` holds it
    List,      // walk with `ListCursor`
    Tuple,     // `count` children
    Record,    // `count` children, in field-name order
    Ctor,      // a constructor of a custom type: `ctorName`, `count` children
    Dict,      // walk with `DictCursor`
    Set,       // walk with `DictCursor` over `container`, keys only
    Array,     // walk with `ArrayCursor`
    Opaque,    // a kernel type, Json.Value, Dynamic, Witness or Type: not taken apart
    Function,
    Var,       // a leftover type variable: no type to read it at
    Invalid,   // the value doesn't have the shape its type describes
};

/// A value classified by `view`. Valid until the next allocation.
struct View {
    Form form = Form::Invalid;
    Slot slot;                          // the value (after peeling a Hashed wrapper or view)
    const char* ctorName = nullptr;     // Ctor: the constructor's name
    uint32_t count = 0;                 // Tuple, Record, Ctor: the number of children
    const void* obj = nullptr;          // Tuple2/Tuple3, Record or Custom whose slots are the children
    const EcoCtorInfo* ctor = nullptr;  // Ctor with `obj`: the constructor, for its field types
    Slot inner;                         // Ctor without `obj` and one child: that child
    uint64_t container = 0;             // Dict: the tree; Set: its Dict's tree; Array: the Array
    uint32_t keyType = kNoType;         // Dict, Set
    uint32_t valueType = kNoType;       // Dict
    uint32_t elemType = kNoType;        // List, Array
};

/// Classifies `s`. A `s.type` that isn't `valid` gives `Form::Var`. Every path fills one `View`, so it is built
/// in the caller's object (no copy of the struct, which read back fields just written piecewise).
View view(Slot s);

/// Returns child `i` of a Tuple, Record or Ctor view; `i < v.count`.
Slot child(const View& v, uint32_t i);

/// Returns the name of child `i` of a Record view (field-name order), or null.
const char* childName(const View& v, uint32_t i);

/// Walks the elements of a List value (`v.form == Form::List`).
class ListCursor {
public:
    explicit ListCursor(const View& v) : cur_(hpFromBits(v.slot.bits)), elemType_(v.elemType) {}
    /// Sets `out` to the next element and returns true, or returns false at the end.
    bool next(Slot& out) {
        if (cur_.done()) return false;
        Unboxable u = cur_.current();
        std::memcpy(&out.bits, &u, sizeof(out.bits));
        out.kind = cur_.currentKind();
        out.type = elemType_;
        cur_.next();
        return true;
    }

private:
    alloc::ListCursor cur_;
    uint32_t elemType_;
};

/// Walks the elements of an elm/core Array (`Form::Array`): its tree (JsArrays of SubTree/Leaf nodes),
/// then its tail.
class ArrayCursor {
public:
    explicit ArrayCursor(const View& v);
    bool next(Slot& out);

private:
    struct Frame {
        const ElmArray* arr;
        uint32_t idx;
        bool leaf;  // elements, not nodes
    };
    Frame stack_[16];
    int sp_ = 0;
    const ElmArray* tail_ = nullptr;
    uint32_t elemType_;
    void push(uint64_t arrBits, bool leaf);
};

/// Walks the entries of an elm/core Dict (`Form::Dict`) in key order, or the keys of a Set (`Form::Set`).
class DictCursor {
public:
    explicit DictCursor(const View& v);
    /// Sets `key` and `value` (unset for a Set) to the next entry and returns true, or returns false.
    bool next(Slot& key, Slot& value);

private:
    const Custom* stack_[130];
    int sp_ = 0;
    uint32_t keyType_, valueType_;
    void pushLeft(uint64_t node);
};

}  // namespace tg
}  // namespace Elm

#endif  // ECO_TYPE_GRAPH_H
