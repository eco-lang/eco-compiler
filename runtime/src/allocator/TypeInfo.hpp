// A heap object records how it is laid out but not which Elm type it belongs to, and many values are embedded
// constants with no object at all. Code that must know the type, such as printing a value with its constructor and
// field names or converting it to and from JSON, needs a description of the program's types. This header defines the
// binary layout of that description, the type graph.
//
// The type graph describes the types that generated code names, together with the types those are built from. It is
// read-only plain data: a root, `EcoTypeGraph`, and seven flat arrays. An entry refers to another by its index.
//
//   - `types` holds one `EcoTypeInfo` per type. A type is named by its type id, which is its index here. An id means
//     something only together with the graph it was made for.
//   - `fields` holds the elements of tuples, the fields of records and the fields of constructors.
//   - `ctors` holds the constructors of custom types, except those of a `Nullable` type, which its entry in `types`
//     describes.
//   - `function_arg_type_ids` holds the argument types of function types.
//   - `strings` holds the names of fields, constructors and types.
//   - `meta` holds one `EcoTypeMeta` per type, in type id order: the type's name, and whether the runtime treats it
//     specially. A graph may have none.
//   - `meta_items` holds the type arguments and the record name orders that `meta` refers to.
//
// An entry that has several parts, such as a record with its fields, names a contiguous run of another array by a first
// index and a count. Nothing in this header checks an index. The functions of `TypeGraph.hpp` are the usual way to read
// the registered graph.
//
// A program compiled to native code supplies its graph in one of two ways. The compiler's `eco.type_table` op is
// lowered to constant data in this layout, with the root named `__eco_type_graph`, and `eco_register_type_graph`
// registers it. Or the program holds a separate descriptor for each type (`TypeDesc.hpp`), and
// `eco_register_type_descs` builds the graph from them at startup.
//
// Some code repeats this layout and these numbers by hand instead of using the definitions here, so the C++ compiler
// cannot catch a mismatch. The lowering of `eco.type_table`, in `EcoToLLVMGlobals.cpp`, writes the entries as
// little-endian bytes at these offsets and the root as an LLVM struct of the same shape. The compiler, the lowering and
// the JVM runtime write out values of these enumerations as numbers in their own code. So no member may be moved and no
// enumerator renumbered here alone. The assertions below check only the C++ sizes.
//
// A type's entry does not say whether a particular slot holds a heap word or the raw bits of an Int, Float or Char. The
// object that contains the slot says that, in the slot's kind (`Heap.hpp`). A reader needs both: the slot kind to know
// how to read the bits, and the type to know what they mean. Values of the other primitive types, Bool and String among
// them, are never raw.

#ifndef ECO_TYPE_INFO_H
#define ECO_TYPE_INFO_H

#include <cstdint>

namespace Elm {

/// The kind of an Elm type, which selects the member of `EcoTypeInfo::data` that describes it.
///
/// Most kinds are forms of type in the source language. The last three are custom types for which the compiler chose
/// another representation than the usual one, where a constructor with fields makes a heap `Custom`.
///
/// The values are written into the type graph as numbers and must not be renumbered.
enum class EcoTypeKind : uint8_t {
    Primitive,   ///< One of the types `EcoPrimKind` lists. Described by `primitive`.
    List,
    Tuple,       ///< A pair or a triple.
    Record,
    /// Any other custom type, described by its constructors. Where `EcoTypeMeta` marks the type as opaque or as a
    /// builtin, its values may have another shape than the constructors suggest.
    Custom,
    Function,
    Polymorphic, ///< A type variable still open when code was generated. It does not say which type a value has.
    /// A type with one constructor of one field, which the compiler erased. A value is the field's own value, raw if
    /// that is a raw Int, Float or Char, with no heap `Custom` around it. Described by `custom`.
    Wrapper,
    /// A type with one constructor without fields and one with a single field, as `Maybe` has. The first is one
    /// constant word, the type's null word, and any other value is the field's own value. Described by `nullable`.
    Nullable,
    /// A type whose words each carry the index of their constructor, its `EcoCtorInfo::ctor_id`, in bits 43-52. A
    /// constructor of one field may be bare: its value is then the field's own word with the index added, not a heap
    /// `Custom`. Described by `custom`, and `EcoCtorInfo::field_count` marks the bare constructors.
    Tagged,
};

/// The constraint on the type variable that a `Polymorphic` type stands for.
///
/// The compiler writes only `EcoValue`, because it closes every `number` variable to Int before it generates code. The
/// values are written into the type graph as numbers and must not be renumbered.
enum class EcoConstraintKind : uint8_t {
    Number,      ///< The `number` constraint: the value is an Int or a Float.
    EcoValue,    ///< No constraint: the value may be of any type.
};

/// Which primitive Elm type a `Primitive` type is.
///
/// These are not the slot kinds of `Heap.hpp`, in which Int is 1. The values are written into the type graph as numbers
/// and must not be renumbered.
enum class EcoPrimKind : uint8_t {
    Int,
    Float,
    Char,
    Bool,
    String,
    Unit,  ///< Elm's `()`, whose value is an embedded constant rather than a heap object.
};

/// Which type of a known package a type is, for readers that must treat it specially rather than by its declared
/// constructors.
///
/// The compiler recognises these types by package, module and name, and records the result in `EcoTypeMeta::builtin`.
/// The values are written into the type graph as numbers and must not be renumbered.
enum class EcoBuiltin : uint8_t {
    None,       ///< Any other type.
    Maybe,      ///< elm/core's `Maybe`. In a `Custom` entry, `Nothing` is the Empty constant, not a null-cons word.
    Dict,       ///< elm/core's `Dict`.
    Set,        ///< elm/core's `Set`: a `Custom` type, or a `Wrapper` whose value is its Dict.
    Array,      ///< elm/core's `Array`.
    JsonValue,  ///< elm/json's `Json.Encode.Value`.
    Dynamic,    ///< eco/experimental's `Dynamic`.
    Witness,    ///< eco/experimental's `Witness`, of the Dynamic library.
    Type,       ///< eco/experimental's `Type`, of the Dynamic library.
    Bytes,      ///< elm/bytes' `Bytes`.
    /// eco/system's `Hash.Hashed`. A value is a `Tag_Hashed` object that holds the hashed value, or the hashed value's
    /// own word with the view bit set.
    Hashed,
};

/// The bits of `EcoTypeMeta::flags`, combined with `|`. They are written into the type graph and must not change.
enum : uint8_t {
    /// Marks a type whose values might not have the shape that its declared constructors describe. Not every reader of
    /// the type graph checks this bit: the typed debug printer in `RuntimeExports.cpp` does not.
    kTypeOpaque = 1,
    /// The type is opaque and its values may hold closures that its declaration does not show, as those of `Cmd`,
    /// `Task` and `Decoder` may.
    kTypeFunctionBearing = 2,
};

/// What a type is called and what it is recognised as: one entry of `EcoTypeGraph::meta`.
struct EcoTypeMeta {
    uint32_t name_index;  ///< Index in `strings` of a custom type's "Module.Name"; 0xFFFFFFFF for any other type.
    /// Index in `meta_items` of the first of `item_count` items. A custom type's items are the type ids of its type
    /// arguments. A record's are its slot indices, in the order of the field names. Other types have none.
    uint32_t first_item;
    uint16_t item_count;
    uint8_t builtin;      ///< An `EcoBuiltin`.
    uint8_t flags;        ///< `kTypeOpaque` and `kTypeFunctionBearing` bits.
};
static_assert(sizeof(EcoTypeMeta) == 12, "EcoTypeMeta must be 12 bytes");

/// An element of a tuple, a field of a record or a field of a constructor: one entry of `EcoTypeGraph::fields`.
struct EcoFieldInfo {
    /// Index of the field's name in `strings`. A tuple element has no name, and its index, 0, means nothing. The
    /// compiler names the fields of constructors `field0`, `field1` and so on.
    uint32_t name_index;
    uint32_t type_id;
};
static_assert(sizeof(EcoFieldInfo) == 8, "EcoFieldInfo must be 8 bytes");

/// A constructor of a `Custom`, `Wrapper` or `Tagged` type: one entry of `EcoTypeGraph::ctors`.
struct EcoCtorInfo {
    /// The number that identifies the constructor in a value, where the value carries one, such as `Custom::ctor` or
    /// the index in a null-cons word. It need not be the constructor's position in its type's run of entries.
    uint32_t ctor_id;
    uint32_t name_index;   ///< Index of the constructor's name in `strings`.
    uint32_t first_field;  ///< Index in `fields` of the constructor's first field. The fields are in slot order.
    /// The number of fields in bits 0-30. Bit 31 is set for a bare constructor of a `Tagged` type, so the count must be
    /// read with `tg::ctorFieldCount` or masked where the type may be `Tagged`.
    uint32_t field_count;
};
static_assert(sizeof(EcoCtorInfo) == 16, "EcoCtorInfo must be 16 bytes");

/// One Elm type, with its type variables filled in as far as the compiler could: one entry of `EcoTypeGraph::types`.
///
/// `kind` says which member of `data` is meaningful. `type_id` is expected to equal the entry's own index in `types`;
/// nothing checks this. Both ways of making a graph leave the bytes that a kind does not use as zero.
struct EcoTypeInfo {
    uint32_t type_id;
    EcoTypeKind kind;
    uint8_t padding[3];

    union {
        // For `Primitive`.
        struct {
            EcoPrimKind prim_kind;
            uint8_t padding[7];
        } primitive;

        // For `List`.
        struct {
            uint32_t elem_type_id;
            uint32_t padding;
        } list;

        // For `Tuple`.
        struct {
            uint16_t arity;         ///< The number of elements, 2 or 3.
            uint16_t padding1;
            uint32_t first_field;   ///< Index in `fields` of the first element.
        } tuple;

        // For `Record`.
        struct {
            uint32_t first_field;   ///< Index in `fields` of the field in slot 0. The fields are in slot order.
            uint32_t field_count;
        } record;

        // For `Custom`, `Wrapper` and `Tagged`.
        struct {
            uint32_t first_ctor;    ///< Index in `ctors` of the first constructor.
            uint32_t ctor_count;    ///< 1 for a `Wrapper`. May be 0 when the compiler knows no constructors.
        } custom;

        // For `Nullable`.
        struct {
            uint32_t field_type_id;  ///< The type of the one field.
            /// Three things packed together. Bits 0-19 are the index in `strings` of the name of the constructor without
            /// fields. Bits 20-30 are the null word, which is that constructor's value: bit 20 is set for a null-cons
            /// word and clear for Empty or a spare word, and bits 21-30 are its index. `nullableNullWord` in `Heap.hpp`
            /// decodes the word. Bit 31 is set when that constructor is declared before the one with the field
            /// (`nullableNullFirst`).
            uint32_t null_name;
            uint32_t value_name;     ///< Index in `strings` of the name of the constructor with the field.
        } nullable;

        // For `Function`.
        struct {
            uint32_t first_arg_type;   ///< Index in `function_arg_type_ids` of the first argument's type id.
            uint16_t arg_count;
            uint16_t padding;
            uint32_t result_type_id;   ///< May itself be a function type, which takes further arguments.
        } function;

        // For `Polymorphic`.
        struct {
            EcoConstraintKind constraint;
            uint8_t padding[7];
        } polymorphic;
    } data;
};
static_assert(sizeof(EcoTypeInfo) == 20, "EcoTypeInfo must be 20 bytes");

/// Returns whether the constructor without fields of a `Nullable` type is declared before the one with the field, and
/// so has the index 0. `packedNullName` is the type's `null_name`.
inline bool nullableNullFirst(uint32_t packedNullName) {
    return (packedNullName >> 31) != 0;
}

/// The root of a type graph: its seven arrays, each with its number of entries.
///
/// The graph does not own the arrays. The root, the arrays and the strings must stay valid and unchanged for as long as
/// the graph is registered or read. Those emitted with a program last as long as the program's image is loaded. A root
/// and arrays built from descriptors last until the process ends, but the strings are still those of the descriptors.
///
/// By convention the pointer to an empty array is null and its count is 0.
struct EcoTypeGraph {
    const EcoTypeInfo* types;
    uint32_t type_count;
    uint32_t padding1;

    const EcoFieldInfo* fields;
    uint32_t field_count;
    uint32_t padding2;

    const EcoCtorInfo* ctors;
    uint32_t ctor_count;
    uint32_t padding3;

    const uint32_t* function_arg_type_ids;
    uint32_t function_arg_type_count;
    uint32_t padding4;

    const char* const* strings;  ///< Each string ends with a NUL.
    uint32_t string_count;
    uint32_t padding5;

    /// Null when the graph has no metadata. Otherwise it should have one entry per type, but nothing checks this.
    const EcoTypeMeta* meta;
    uint32_t meta_count;
    uint32_t padding6;

    const uint32_t* meta_items;
    uint32_t meta_item_count;
    uint32_t padding7;
};
static_assert(sizeof(EcoTypeGraph) == 112, "EcoTypeGraph must be 112 bytes");

} // namespace Elm

#endif // ECO_TYPE_INFO_H
