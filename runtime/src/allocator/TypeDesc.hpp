// A type id is an index into the program's type graph (`TypeInfo.hpp`), so it is known only when all the types of a
// program are, and adding one type can change the ids of others. Code compiled with ids in it would then have to be
// compiled again. A type descriptor avoids this: it describes one type and refers to other types by address, never by
// number. Code refers to a type by its descriptor, and reads the type's id out of the descriptor when it runs. This
// header defines the layout of descriptors, and the registration that gives them their ids at startup.
//
// Each type has a key, a pair of numbers that the compiler computes from the type alone. The native lowering of
// `eco.type_desc`, the MLIR operation that describes one type, emits one writable global per type, named
// `__eco_type_<A>_<B>` after the two halves of its key. Registration accepts several copies of one type's descriptor,
// and takes descriptors with equal keys to describe the same type.
//
// Code that reads type information, such as the printers, works on the type graph and not on descriptors. Registration
// therefore does two things. It numbers the types and writes each type's id into its descriptors, and it builds the
// type graph that those ids index. A graph built this way is read like one that was compiled into the program.
//
// The lowering, `lowerTypeDescs` in `EcoToLLVMGlobals.cpp`, repeats this layout by hand, so the two must be changed
// together. The assertions below check only the C++ side. `EcoTypeDesc::version` lets the runtime refuse a descriptor
// of another layout. The lowering puts a descriptor's arrays and names in the same global, after the `EcoTypeDesc`, but
// registration only follows the pointers and does not depend on that.
//
// The meaning of `n`, `a`, `b` and `items` in an `EcoTypeDesc` depends on its kind. Registration ignores the members
// marked `-`, and the length of `items` is `n_items`:
//
//   kind         n                    a                                b                       items
//   Primitive    an EcoPrimKind       -                                -                       -
//   List         -                    const EcoTypeDesc*: element      -                       -
//   Tuple        arity                EcoFieldDesc[n]                  -                       -
//   Record       number of fields     EcoFieldDesc[n], in slot order   -                       const uint32_t[]: slot
//                                                                                              indices in name order
//   Custom,      number of            EcoCtorDesc[n], in ascending     -                       const EcoTypeDesc*[]:
//   Wrapper,     constructors         tag order                                                type arguments
//   Tagged
//   Nullable     the null word        const EcoTypeDesc*: the field    const char*[2]: names   as for Custom
//   Function     number of arguments  const EcoTypeDesc*[n]            const EcoTypeDesc*:     -
//                                                                      result
//   Polymorphic  an EcoConstraintKind -                                -                       -
//
// The null word of a Nullable type is the value of its constructor without fields. Bits 0-10 of `n` describe it, and
// bit 11 is set when that constructor is declared before the other. Registration copies the twelve bits to bits 20-31
// of `null_name` in the type's `EcoTypeInfo`, which `nullableNullWord` in `Heap.hpp` and `nullableNullFirst` in
// `TypeInfo.hpp` decode. The two names are those of the constructor without fields and of the constructor with the field,
// in that order.

#ifndef ECO_TYPE_DESC_H
#define ECO_TYPE_DESC_H

#include "TypeInfo.hpp"

#include <cstddef>
#include <cstdint>

namespace Elm {

/// The number of the layout defined here, which `EcoTypeDesc::version` must hold.
constexpr uint8_t kTypeDescVersion = 1;

/// The value of `EcoTypeDesc::runtime_id` in a descriptor that has not been registered.
constexpr uint32_t kTypeDescUnregistered = 0xFFFFFFFFu;

/// The bit of `EcoTypeDesc::flags` that says the descriptor carries metadata: `name`, `builtin`, `items` and the other
/// bits of `flags`.
///
/// Without it, registration ignores those members. The graph gets metadata if at least one of its descriptors has this
/// bit, and a type whose descriptor lacks it then gets an entry with no name, no items, `EcoBuiltin::None` and no
/// flags. The native lowering always sets the bit.
constexpr uint8_t kDescHasMeta = 0x80;

/// A field of a record, a field of a constructor or an element of a tuple.
struct EcoFieldDesc {
    /// Ends with a NUL. Ignored for a tuple element, where the lowering writes null. Elsewhere null reads as the empty
    /// string.
    const char* name;
    const struct EcoTypeDesc* type;  ///< Must not be null.
};

/// A constructor of a Custom, Wrapper or Tagged type.
struct EcoCtorDesc {
    uint32_t tag;  ///< Becomes `EcoCtorInfo::ctor_id`.
    /// The number of fields in bits 0-30. Bit 31 is set for a bare constructor of a Tagged type, as in
    /// `EcoCtorInfo::field_count`.
    uint32_t field_count;
    const char* name;            ///< Ends with a NUL. Null reads as the empty string.
    const EcoFieldDesc* fields;  ///< The fields in slot order. May be null if there are none.
};

/// A type descriptor: one Elm type, described by its content and the addresses of other types' descriptors.
///
/// Registration writes `runtime_id` and changes nothing else. A type can have several descriptors, which are copies
/// with the same key. The table in the file comment gives the meaning of `n`, `a`, `b` and `items` for each kind.
struct EcoTypeDesc {
    /// The type's id in the graph built by the registration that last numbered this descriptor, or
    /// `kTypeDescUnregistered` before that. It is mutable because registration receives the descriptors as `const`.
    /// Compiled code reads it with a plain load at offset 0.
    mutable uint32_t runtime_id;
    uint8_t kind;     ///< An `EcoTypeKind`.
    uint8_t builtin;  ///< An `EcoBuiltin`.
    uint8_t flags;    ///< `kDescHasMeta`, and the bits of `EcoTypeMeta::flags`.
    uint8_t version;  ///< Must be `kTypeDescVersion`.
    /// The first half of the type's key. The compiler makes each half a separate 52-bit hash of the type. Descriptors
    /// with equal keys are taken to describe the same type.
    uint64_t key_a;
    uint64_t key_b;       ///< The second half of the type's key.
    /// A hash of the descriptor's content, in which other types count by their keys. The compiler computes it.
    /// Registration compares it between copies of one type, to detect copies that differ.
    uint64_t shape_hash;
    const char* name;     ///< "Module.Name" for a Custom, Wrapper, Tagged or Nullable type; null if there is no name.
    uint32_t n;
    uint32_t n_items;
    const void* a;
    const void* b;
    const void* items;
};

// The layout is defined for 64-bit targets only.
#if UINTPTR_MAX == 0xFFFFFFFFFFFFFFFFu
static_assert(sizeof(EcoFieldDesc) == 16, "EcoFieldDesc must be 16 bytes");
static_assert(sizeof(EcoCtorDesc) == 24, "EcoCtorDesc must be 24 bytes");
static_assert(offsetof(EcoCtorDesc, name) == 8 && offsetof(EcoCtorDesc, fields) == 16, "EcoCtorDesc layout");
static_assert(sizeof(EcoTypeDesc) == 72, "EcoTypeDesc must be 72 bytes");
static_assert(offsetof(EcoTypeDesc, kind) == 4 && offsetof(EcoTypeDesc, version) == 7, "EcoTypeDesc header");
static_assert(offsetof(EcoTypeDesc, key_a) == 8 && offsetof(EcoTypeDesc, key_b) == 16 &&
                  offsetof(EcoTypeDesc, shape_hash) == 24,
              "EcoTypeDesc keys");
static_assert(offsetof(EcoTypeDesc, name) == 32 && offsetof(EcoTypeDesc, n) == 40 &&
                  offsetof(EcoTypeDesc, n_items) == 44 && offsetof(EcoTypeDesc, a) == 48 &&
                  offsetof(EcoTypeDesc, b) == 56 && offsetof(EcoTypeDesc, items) == 64,
              "EcoTypeDesc body");
#endif

namespace tg {

/// Gives an id to each type reachable from the descriptors `roots[0..n)`, builds the type graph that those ids index,
/// registers it with `setGraph`, and returns it.
///
/// The types are the roots, the types these refer to, and so on. Null entries of `roots` are skipped. Descriptors with
/// equal keys count as one type. Ids run from 0 in ascending order of (`key_a`, `key_b`), so they do not depend on the
/// order of `roots`. The id is written into every copy that was reached, not only into one per type, because each piece
/// of code reads the copy it refers to.
///
/// The graph's arrays are filled type by type in id order. A string is stored once, where it is first used, and a
/// type's field and constructor names come before its own name. `eco::lowerTypeDescsToTable` builds the same table at
/// compile time, and the two must agree.
///
/// Calling this again with the same `roots` address and `n` registers and returns the earlier graph and writes no ids,
/// provided that the array holds the same pointers and no root is back at `kTypeDescUnregistered`. Otherwise a new
/// graph is built. Registering a descriptor through a different array can change its id, and the id then no longer
/// fits the graph of the first array.
///
/// The graph and its arrays are never freed. Its strings are the descriptors' own, so the descriptors must stay loaded
/// for as long as the graph is used. The array `roots` is read only during the call.
///
/// Calls are serialized by a lock, but the ids are written with plain stores. No other thread may read them during a
/// call that writes them, and code that uses the ids must not run before the first call has returned. The function does
/// not use the Elm heap.
///
/// Some faults in a descriptor end the program with a message on `stderr` and an abort: an unknown `version` or `kind`,
/// a null pointer where a type, or a non-empty array of fields, constructors or types, is needed, two copies of one
/// type with different `shape_hash`, more than 65,535 `items` where the descriptor has metadata, and a string index too
/// large for the 20 bits that a Nullable type's entry has for it. Other faults are not reported. Among them, the
/// `items` of a record with metadata must not be null unless `n_items` is 0, and the `n` of a tuple or a function must
/// not exceed 65,535. A null field or constructor name is not an error and reads as the empty string,
/// and so do both names of a Nullable type whose `b` is null.
const EcoTypeGraph* registerTypeDescs(const EcoTypeDesc* const* roots, uint32_t n);

}  // namespace tg
}  // namespace Elm

extern "C" {
/// Calls `Elm::tg::registerTypeDescs` on `roots`, whose entries must be pointers to `Elm::EcoTypeDesc` or null, for
/// compiled code and other callers that need a C function. It then calls `Elm::tg::dumpGraphIfRequested` on the graph.
void eco_register_type_descs(const void* const* roots, uint32_t n);
}

#endif  // ECO_TYPE_DESC_H
