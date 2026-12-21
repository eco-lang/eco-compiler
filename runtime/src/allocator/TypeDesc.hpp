//===- TypeDesc.hpp - Per-type descriptors and their registration ----------===//
//
// A type descriptor is the position-independent form of one entry of the type graph (TypeInfo.hpp): one
// self-contained global per type, named by the type's stable key (`__eco_type_<A>_<B>`, CGEN_109), that refers
// to the types it is built from by address, never by number. No compiled artifact then holds a dense type id or
// a table position, so adding a type to a program changes no other type's descriptor and no function's code.
//
// The runtime still wants the dense flat graph every reader uses (TypeGraph.hpp: the printers, Dynamic,
// Json.Auto, ports, the embedding API). `eco_register_type_descs` builds it once at startup from the program's
// root list (HEAP_107):
//
//   1. it closes the roots over child pointers;
//   2. it merges descriptors with equal keys (two copies of one type, e.g. from two JIT objects); a different
//      `shape_hash` under one key is fatal (an ODR clash);
//   3. it numbers the distinct keys densely in ascending (key_a, key_b) order;
//   4. it writes each number into `runtime_id`, word 0, of EVERY copy, so code that loads word 0 of any copy
//      gets the same id;
//   5. it builds the flat `EcoTypeGraph`, laid out exactly as the compiler's `eco.type_table` for the same types
//      in the same order (`Compiler.GenerateMlir.TypeTable`, and `eco::lowerTypeDescsToTable` in the backend):
//      per type in id order its fields, constructors and argument entries are appended, and strings are
//      deduplicated by content in first-use order (the type's own field and constructor names, then its name);
//   6. it publishes the graph with `tg::setGraph`.
//
// From then on nothing distinguishes the graph from one registered by `eco_register_type_graph`.
//
// Layout. The emitter (the native lowering of `eco.type_desc`) writes these structs as LLVM literal structs, so
// the offsets below are an ABI between the two; the `static_assert`s pin the C++ side and `version` lets the
// runtime reject a descriptor of another layout. Each descriptor is ONE global: its arrays and names live in
// the same global after the header (the emitter's business; this header only follows pointers).
//
// The per-kind meaning of `n`, `a`, `b` and `items`:
//
//   kind         n                         a                              b                   items (n_items)
//   Primitive    EcoPrimKind               -                              -                   -
//   List         -                         elem: const EcoTypeDesc*       -                   -
//   Tuple        arity                     EcoFieldDesc[n] (names null)   -                   -
//   Record       field count               EcoFieldDesc[n], heap order    -                   const uint32_t[]:
//                                                                                             slots in name order
//   Custom,      constructor count         EcoCtorDesc[n], by tag         -                   const EcoTypeDesc*[]:
//   Wrapper,                                                                                  type arguments
//   Tagged
//   Nullable     null word: bit 0 null-    field: const EcoTypeDesc*      const char*[2]:     as Custom
//                cons, bits 1-10 index                                    {null, value} ctor
//                (HEAP_085)                                               names
//   Function     argument count            const EcoTypeDesc*[n]          result desc         -
//   Polymorphic  EcoConstraintKind         -                              -                   -
//
// `name` is the type's "Module.Name" for a custom-family type (the graph's `EcoTypeMeta::name_index`), or null.
// `flags` carries the `kTypeOpaque` / `kTypeFunctionBearing` bits of `EcoTypeMeta::flags` and `kDescHasMeta`:
// the registered graph has a metadata array iff some descriptor has `kDescHasMeta` (the compiler always sets
// it; a descriptor without it gets the "no metadata" entry {none, 0, 0, no items}).
//
//===----------------------------------------------------------------------===//

#ifndef ECO_TYPE_DESC_H
#define ECO_TYPE_DESC_H

#include "TypeInfo.hpp"

#include <cstddef>
#include <cstdint>

namespace Elm {

/// `EcoTypeDesc::version` of this layout.
constexpr uint8_t kTypeDescVersion = 1;

/// `EcoTypeDesc::runtime_id` before registration.
constexpr uint32_t kTypeDescUnregistered = 0xFFFFFFFFu;

/// `EcoTypeDesc::flags` bit: the descriptor carries metadata (`builtin`, `name`, the meta part of `flags`,
/// `items`). The low bits are the `kType*` bits of `EcoTypeMeta::flags`.
constexpr uint8_t kDescHasMeta = 0x80;

/// A record field, a tuple element or a constructor field: its name (null for a tuple element) and its type.
struct EcoFieldDesc {
    const char* name;
    const struct EcoTypeDesc* type;
};

/// A constructor of a Custom, Wrapper or Tagged type.
struct EcoCtorDesc {
    uint32_t tag;          // `EcoCtorInfo::ctor_id`
    uint32_t field_count;  // bit 31 set for a bare constructor of a Tagged type (HEAP_086), as in `EcoCtorInfo`
    const char* name;
    const EcoFieldDesc* fields;  // `field_count & 0x7FFFFFFF` entries
};

/// One type (see the file comment). One writable global per type: `runtime_id` is written at registration.
struct EcoTypeDesc {
    mutable uint32_t runtime_id;  // kTypeDescUnregistered in the image; the dense id once registered
    uint8_t kind;                 // EcoTypeKind
    uint8_t builtin;              // EcoBuiltin
    uint8_t flags;                // kTypeOpaque | kTypeFunctionBearing | kDescHasMeta
    uint8_t version;              // kTypeDescVersion
    uint64_t key_a;               // the stable key: two independent 52-bit lanes; equal keys mean the same type
    uint64_t key_b;
    uint64_t shape_hash;          // hash of the descriptor's own content, children by key; equal under one key
    const char* name;
    uint32_t n;
    uint32_t n_items;
    const void* a;
    const void* b;
    const void* items;
};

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

/// Builds the flat graph of the descriptors reachable from `roots[0..n)` (null entries are skipped), writes every
/// copy's `runtime_id`, registers the graph with `setGraph` and returns it (see the file comment). Registering
/// the same `roots` array again, holding the same pointers, registers the graph built the first time and
/// changes nothing else. The graph lives until the process ends. Fatal (a message on stderr, then abort) on: a
/// descriptor of another `version`, an unknown kind, a null child pointer, two descriptors with one key and
/// different `shape_hash`, or a Nullable constructor name index that does not fit 20 bits.
const EcoTypeGraph* registerTypeDescs(const EcoTypeDesc* const* roots, uint32_t n);

}  // namespace tg
}  // namespace Elm

extern "C" {
/// `Elm::tg::registerTypeDescs` for compiled code: `__eco_init_globals` (or the embedding's load-time setup)
/// calls it once with the program's descriptor roots, before any Elm code runs (HEAP_107).
void eco_register_type_descs(const void* const* roots, uint32_t n);
}

#endif  // ECO_TYPE_DESC_H
