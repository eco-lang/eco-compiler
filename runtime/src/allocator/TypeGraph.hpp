// A heap object records how its fields are stored but not which Elm type it has, and some values are constants with no
// object at all. The program's type graph (`TypeInfo.hpp`) describes the types but holds no values. Code that prints,
// builds or converts Elm values needs both together. This component joins them, so that such code can walk a value of a
// known type without knowing how the compiler chose to represent it.
//
// It has two parts:
//
//   - `graph` and the accessors after it read the registered type graph. A type is named by its type id, which means
//     something only in the graph it was made for. An accessor given an index the graph does not have returns null,
//     `kNoType` or another fallback, unless its comment asks the caller to check first.
//   - The walker reads a value one level at a time. A value is given as a `Slot`: its bits, its slot kind, which says
//     whether they are a heap word or a raw Int, Float or Char, and its type id. `view` says what the value is, in
//     terms of its source type: a list, a record, a constructor with so many children. `child` reads one child, and
//     the cursors step through the elements of a List and of elm/core's Array, Dict and Set.
//
// The compiler gives some custom types a compact representation, in which a constructor may have no object of its own
// (`EcoTypeKind::Wrapper`, `Nullable` and `Tagged`). `view` still reports the constructors the program declared, or
// `Form::Set` for a Set. A `Hash.Hashed` value, on the other hand, is normally reported as the value inside it. A
// `Hashed` may be stored as that value's own word with one bit set, which `Heap.hpp` also calls a view; it has
// nothing to do with the type `View` here.
//
// The walker neither allocates on the Elm heap nor collects. The heap words and addresses it returns are not rooted,
// so those that refer to the collected heap are stale after a call that may collect. A caller that makes such a call
// during a walk must first copy the slots it still needs into a rooted buffer (`RootedSlots.hpp`). Type entries and
// constructor entries belong to the graph instead, and stay valid for as long as it does. Names stay valid for as
// long as the graph's strings do.
//
// Any thread may call `graph` while another registers a graph. The other functions here may look up the registered
// graph more than once, so it must not be replaced during a call to one of them, or between calls whose results are
// used together.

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

/// The type id that stands for "no type". No graph can have a type with this id.
constexpr uint32_t kNoType = 0xFFFFFFFFu;

namespace detail {
/// The registered graph, or null. It is atomic because threads of a host program read it too, before or while the
/// program runs. It is declared here so that the accessors below can be inline. `setGraph` alone writes it.
extern std::atomic<const EcoTypeGraph*> g_graph;
}  // namespace detail

/// Returns the registered type graph, or null if there is none. How long it stays valid is up to whoever registered it
/// (`setGraph`).
inline const EcoTypeGraph* graph() { return detail::g_graph.load(std::memory_order_acquire); }

/// Makes `g` the registered type graph for every thread. Null leaves no graph registered.
///
/// The graph is not copied, so it must stay valid and unchanged for as long as any thread may read it. Registering the
/// graph that is already registered changes nothing.
void setGraph(const EcoTypeGraph* g);

/// Returns a count that changes each time a graph other than the current one is registered, so that a cache keyed by
/// type id can tell when its ids no longer apply.
///
/// `setGraph` replaces the graph first and changes the count after it, so another thread may briefly see the new graph
/// with the old count.
uint32_t graphGeneration();

/// Returns `g` as text, for comparing two graphs: a heading, a line of counts, then one line for each entry of each
/// array. A null `g` gives a text that says "none".
///
/// The `data` of a type is written as its raw bytes, so a difference in the unused bytes of a `data` shows in the
/// text. Other padding is not written. Strings are escaped. Graphs with equal texts have the same entries, except
/// that a null string is written as an empty one.
std::string dumpText(const EcoTypeGraph* g);

/// Writes `dumpText(g)` to the file that the environment variable `ECO_DUMP_TYPE_GRAPH` names, or to the standard error
/// stream if its value is `stderr`. Does nothing if the variable is unset or empty.
///
/// A file is overwritten, so it ends up holding the last graph written. If it cannot be opened, a message goes to
/// `stderr`; later write errors are not reported. A call with the same address as the last call that found the variable
/// set writes nothing, and nor does a first call with null. `eco_register_type_graph` and `eco_register_type_descs`
/// call this, and `setGraph` does not.
void dumpGraphIfRequested(const EcoTypeGraph* g);

/// Returns whether a graph is registered and `id` is one of its type ids.
inline bool valid(uint32_t id) {
    const EcoTypeGraph* g = graph();
    return g && g->types && id < g->type_count;
}

/// Returns the entry of type `id`, which must be `valid`; nothing checks it. The reference is good for as long as the
/// graph is.
inline const EcoTypeInfo& info(uint32_t id) { return graph()->types[id]; }

/// Returns string `idx` of the graph, or null if it has no such string. The string is good for as long as the graph's
/// strings are.
inline const char* string(uint32_t idx) {
    const EcoTypeGraph* g = graph();
    if (!g || !g->strings || idx >= g->string_count) return nullptr;
    return g->strings[idx];
}

/// Returns entry `i` of the constructors of `t`, or null if there is none. `t` must be a Custom, Wrapper or Tagged type
/// of the registered graph; a Nullable type has no such entries. The entry is good for as long as the graph is.
inline const EcoCtorInfo* ctorAt(const EcoTypeInfo& t, uint32_t i) {
    const EcoTypeGraph* g = graph();
    if (!g || !g->ctors || i >= t.data.custom.ctor_count) return nullptr;
    uint32_t at = t.data.custom.first_ctor + i;
    return at < g->ctor_count ? &g->ctors[at] : nullptr;
}

/// Returns the constructor of `t` whose `ctor_id` is `ctorId`, or null. The requirements on `t` and the lifetime of the
/// result are those of `ctorAt`.
///
/// `ctorId` is the number that values carry, which is not always the constructor's position: a Dict node's is 0xFFFF.
const EcoCtorInfo* findCtor(const EcoTypeInfo& t, uint32_t ctorId);

/// Returns the number of fields of `c`, without the mark that `ctorIsBare` reads. `c` must not be null.
inline uint32_t ctorFieldCount(const EcoCtorInfo* c) { return c->field_count & 0x7FFFFFFFu; }

/// Returns whether `c`, a constructor of a Tagged type, is bare, which means that its value is its one field's own
/// word with the constructor's id added, with no `Custom` for the constructor itself. `c` must not be null.
inline bool ctorIsBare(const EcoCtorInfo* c) { return (c->field_count & 0x80000000u) != 0; }

/// Returns the name of `c`, or null if `c` is null or the graph lacks the name. It is good for as long as `string`'s
/// result is.
inline const char* ctorName(const EcoCtorInfo* c) { return c ? string(c->name_index) : nullptr; }

/// Returns the type id in entry `fieldIndex` of the graph's `fields`, or `kNoType` if there is no such entry.
inline uint32_t fieldType(uint32_t fieldIndex) {
    const EcoTypeGraph* g = graph();
    if (!g || !g->fields || fieldIndex >= g->field_count) return kNoType;
    return g->fields[fieldIndex].type_id;
}

/// Returns the type id of field `i` of `c`, or `kNoType` if `c` is null or has no such field.
inline uint32_t ctorFieldType(const EcoCtorInfo* c, uint32_t i) {
    if (!c || i >= ctorFieldCount(c)) return kNoType;
    return fieldType(c->first_field + i);
}

/// Returns the name in entry `fieldIndex` of the graph's `fields`, or null if there is none. It is good for as long as
/// `string`'s result is. The entry of a tuple element has no name, and the result for it means nothing.
const char* fieldName(uint32_t fieldIndex);

// ---------------------------------------------------------------------------------------------------
// Metadata: what a type is called and whether the runtime treats it specially. A graph may have none. Types then have
// no names, and only Dict, Set and Array are recognised.
// ---------------------------------------------------------------------------------------------------

/// Returns the metadata of type `id`, or null if the graph has none for it. The entry is good for as long as the graph
/// is.
inline const EcoTypeMeta* meta(uint32_t id) {
    const EcoTypeGraph* g = graph();
    if (!g || !g->meta || id >= g->meta_count) return nullptr;
    return &g->meta[id];
}

namespace detail {
/// Returns which of elm/core's Dict, Set and Array type `id` is taken to be, or `EcoBuiltin::None`. A type is taken
/// for one of them if it is of kind Custom or Wrapper and has a constructor with one of the names those types use.
EcoBuiltin builtinByCtorNames(uint32_t id);
}  // namespace detail

/// Returns which of the types that the runtime treats specially type `id` is, or `EcoBuiltin::None`.
///
/// This comes from the type's metadata. Without any, only Dict, Set and Array are recognised, by constructor name.
inline EcoBuiltin builtinOf(uint32_t id) {
    if (const EcoTypeMeta* m = meta(id)) return static_cast<EcoBuiltin>(m->builtin);
    return detail::builtinByCtorNames(id);
}

/// Returns whether the metadata of type `id` marks it opaque, which tells a reader not to take its values apart by the
/// constructors its entry lists. False without metadata.
///
/// The values of an opaque type are often made by kernel code and do not match the Elm declaration, but not always:
/// eco/system's `SeqDict` is opaque and is written in Elm. The types that `builtinOf` names need not be marked, even
/// those that `view` also reports as `Form::Opaque`.
inline bool isOpaque(uint32_t id) {
    const EcoTypeMeta* m = meta(id);
    return m && (m->flags & kTypeOpaque) != 0;
}

/// Returns whether the metadata of type `id` marks it as one whose values may hold closures that its declaration does
/// not show, such as Cmd, Task or Decoder. False without metadata.
///
/// A function type is not marked, and neither is a type for containing one in its fields or arguments.
inline bool isFunctionBearing(uint32_t id) {
    const EcoTypeMeta* m = meta(id);
    return m && (m->flags & kTypeFunctionBearing) != 0;
}

/// Appends type `id` to `out`, written as in Elm source, such as `List Int`, `{ a : String }` or `Main.Box Int`.
///
/// A custom type has its module's name in front, and is `<unknown>` if the graph does not name it. A type variable, and
/// an id that is not `valid`, is written `a`. With `nested`, a List, a function or a custom type with arguments is put
/// in parentheses. `depth` is the number of types already entered around this one; a type more than 32 levels deep is
/// written `...`.
void appendTypeName(uint32_t id, std::string& out, bool nested = false, int depth = 0);

/// Returns the name of the custom type `id` with its module, as "Module.Name", or null for any other type and without
/// metadata. The name is good for as long as `string`'s result is.
const char* typeName(uint32_t id);

/// Returns the number of type arguments of the custom type `id`: 0 without metadata, and for any other type.
uint32_t typeArgCount(uint32_t id);

/// Returns the type id of type argument `i` of the custom type `id`, or `kNoType` if there is none. `id` must not be a
/// record type, for which the result would be a slot index.
uint32_t typeArg(uint32_t id, uint32_t i);

/// Returns the slot that holds field `k` of the record type `id`, counting the fields in the order of their names. The
/// slots themselves are in layout order. Returns `k` if the metadata does not give the order, or has no field `k`.
uint32_t recordSlotInNameOrder(uint32_t id, uint32_t k);

/// Returns the type id of the keys of `dictType`, which must be elm/core's Dict, or `kNoType` if the graph does not
/// describe a Dict's node there.
uint32_t dictKeyType(uint32_t dictType);

/// Returns the type id of the values of `dictType`, as `dictKeyType` does for the keys.
uint32_t dictValueType(uint32_t dictType);

/// Returns the type id of the Dict that holds the elements of `setType`, which must be elm/core's Set, or `kNoType`
/// if its entry does not have one constructor with one field. The elements are the keys of the Dict.
uint32_t setDictType(uint32_t setType);

/// Returns the type id of the elements of `arrayType`, which must be elm/core's Array, or `kNoType` if its entry does
/// not have the constructors and field counts of one.
uint32_t arrayElemType(uint32_t arrayType);

// ---------------------------------------------------------------------------------------------------
// The one-level walker
// ---------------------------------------------------------------------------------------------------

/// An Elm value as it sits in a field, with the type to read it at.
///
/// `kind` says how to read `bits`: 0 for a heap word, 1, 2 or 3 for a raw Int, Float or Char. Nothing checks that
/// `kind` and `type` agree. The slot is not a root, so a heap word in it can go stale. By default a `Slot` holds the
/// null word and no type.
struct Slot {
    uint64_t bits = 0;
    uint32_t kind = 0;
    uint32_t type = kNoType;
};

/// What a value is in terms of its source type, and so how to read its parts. The members of `View` that carry a
/// meaning depend on it.
enum class Form : uint8_t {
    Prim,      ///< An Int, Float, Char, Bool, String or unit, held in `View::slot`.
    List,      ///< Walk it with `ListCursor`.
    Tuple,     ///< Its children are the elements.
    Record,    ///< Its children are the fields, in the order that `recordSlotInNameOrder` gives.
    Ctor,      ///< A constructor of a custom type, `View::ctorName`. Its children are the fields.
    Dict,      ///< Walk it with `DictCursor`.
    Set,       ///< Walk it with `DictCursor`; the keys are the elements.
    Array,     ///< Walk it with `ArrayCursor`.
    /// A value not to be taken apart. Its type is of kind `Custom` and is a Json.Value, Dynamic, Witness, Type or
    /// Bytes, is marked opaque, or has no constructors in the graph; or the value is stored as a `Hash.Hashed` and
    /// its type's entry does not fit one.
    Opaque,
    Function,
    Var,       ///< The type is a type variable, or its id is not `valid`, so there is no type to read the value at.
    Invalid,   ///< The value does not have the shape its type describes. Not every mismatch is found.
};

/// One level of an Elm value: what it is, and where its parts are.
///
/// `view` makes one. A member that has no meaning for the `form` must not be relied on. The heap words and the
/// address in it are not rooted, so they are stale after a call that may collect, unless the value lies outside the
/// collected heap. The constructor entry is good for as long as the graph is, and the name for as long as `string`'s
/// result is.
struct View {
    Form form = Form::Invalid;
    /// The value itself, or the value inside it if it is a `Hash.Hashed` that `view` could open.
    Slot slot;
    const char* ctorName = nullptr;     ///< Ctor: the constructor's name, or null if the graph lacks it.
    uint32_t count = 0;                 ///< Tuple, Record, Ctor: the number of children.
    /// Tuple, Record, Ctor: the heap object whose fields are the children. Null if the one child is `inner`, and may
    /// be null if there are no children.
    const void* obj = nullptr;
    const EcoCtorInfo* ctor = nullptr;  ///< Ctor with an `obj`: the constructor's entry. Otherwise null.
    Slot inner;                         ///< Ctor with one child and no `obj`: that child.
    uint64_t container = 0;             ///< The word of a Dict, of the Dict inside a Set, or of an Array.
    uint32_t keyType = kNoType;         ///< Dict, Set: the type of the keys.
    uint32_t valueType = kNoType;       ///< Dict, Set: the type of the Dict's values (unit in a Set).
    uint32_t elemType = kNoType;        ///< List, Array: the type of the elements.
};

/// Returns what the value `s` is, read at its type, with its parts ready for `child` or a cursor.
///
/// `s` must hold a current value, and its kind must be 0 unless the value is a raw Int, Float or Char; most forms
/// do not check the kind. A value that does not match its type may give `Form::Invalid`, but some forms, such as Prim,
/// List and Dict, take the word as it is.
View view(Slot s);

/// Returns child `i` of `v`: an element of a Tuple, a field of a Record in the order that `recordSlotInNameOrder`
/// gives, or a field of a Ctor. If `i` is not less than `v.count`, returns a default `Slot`. `v` must not be stale.
/// If `v` is a Record, its object must have as many fields as its type, which is not checked: with fewer, `child` can
/// read past the object's end.
Slot child(const View& v, uint32_t i);

/// Returns the name of child `i` of `v`, or null if `v` is not a Record, has no such child, or the graph lacks the
/// name. It is good for as long as `string`'s result is.
const char* childName(const View& v, uint32_t i);

/// A position in an Elm List, moving from the front.
///
/// It refers to the list in the heap without rooting it, so it must not be used after a call that may collect.
class ListCursor {
public:
    /// Starts at the first element of `v`, whose form must be `Form::List`. `v` itself is not kept.
    explicit ListCursor(const View& v) : cur_(hpFromBits(v.slot.bits)), elemType_(v.elemType) {}
    /// Sets `out` to the next element and returns true, or returns false at the end and leaves `out` alone.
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

/// A position in an elm/core Array, moving from index 0 up.
///
/// It refers to the Array's objects in the heap without rooting them, so it must not be used after a call that may
/// collect.
class ArrayCursor {
public:
    /// Starts at the first element of `v`, whose form should be `Form::Array`. `v` itself is not kept. If `container`
    /// does not refer to a `Custom` with four fields, the cursor has no elements.
    explicit ArrayCursor(const View& v);
    /// Sets `out` to the next element and returns true, or returns false at the end and leaves `out` alone. A tree
    /// node that is not a `Custom` with one boxed field referring to a heap array is passed over, and so is an array
    /// more than 16 deep.
    bool next(Slot& out);

private:
    /// A heap array that the walk has entered: one of the tree's, or the tail.
    struct Frame {
        const ElmArray* arr;  ///< In the heap, not rooted. Never null in a frame on the stack.
        uint32_t idx;         ///< The next entry of `arr` to visit.
        bool leaf;            ///< Whether `arr` holds elements of the Array rather than nodes of the tree.
    };
    /// The arrays entered and not yet left, outermost first. A tree of 32-way nodes needs far fewer levels.
    Frame stack_[16];
    int sp_ = 0;       ///< The number of frames in use.
    /// The Array's tail, its last elements, which are kept outside the tree. In the heap, not rooted. Null if the
    /// Array has no such object, or once the walk has entered it.
    const ElmArray* tail_ = nullptr;
    uint32_t elemType_;
    /// Enters the heap array that the word `arrBits` refers to, as a leaf if `leaf`. Does nothing if the word refers to
    /// something else or the stack is full.
    void push(uint64_t arrBits, bool leaf);
};

/// A position among the entries of an elm/core Dict, moving in ascending order of the keys, or among the elements of a
/// Set, which are the keys of the Dict inside it.
///
/// It refers to the Dict's nodes in the heap without rooting them, so it must not be used after a call that may
/// collect.
class DictCursor {
public:
    /// Starts at the first entry of `v`, whose form should be `Form::Dict` or `Form::Set`. `v` itself is not kept. If
    /// `container` does not refer to a `Custom` with five fields, the cursor has no entries.
    explicit DictCursor(const View& v);
    /// Sets `key` and `value` to the next entry and returns true, or returns false at the end and leaves both alone.
    /// For a Set, `value` is the unit value stored with each element. In a tree that is not balanced, entries may be
    /// passed over.
    bool next(Slot& key, Slot& value);

private:
    /// The nodes entered but not yet visited, with the next one last. They are in the heap, not rooted. A red-black
    /// tree of n nodes has a height of at most 2 * log2(n + 1), so 130 is enough for any balanced tree of fewer than
    /// 2^64.
    const Custom* stack_[130];
    int sp_ = 0;  ///< The number of nodes in `stack_`.
    uint32_t keyType_, valueType_;
    /// Enters the node that the word `node` refers to and then each left child down from it. Stops at a word that
    /// does not refer to a `Custom` with five fields, and when the stack is full.
    void pushLeft(uint64_t node);
};

}  // namespace tg
}  // namespace Elm

#endif  // ECO_TYPE_GRAPH_H
