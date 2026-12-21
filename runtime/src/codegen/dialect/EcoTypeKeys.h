// Stable type keys and their densification (CGEN_099, NAME_001).
//
// With the front end's `names.stable` on, a type id written in a function body is not an index into the program's
// `eco.type_table` but a stable type key: 2^32 plus a hash of the type's layout key, so that adding a type to a
// program does not change the ids written in unrelated functions. The table lists the keys in its `type_keys`
// attribute, one per entry of `types`, and its own ids (inside `types`, `fields`, `func_args` and `type_meta`) are
// indices as before. Every reader of type ids (the native lowering, the runtime, the JVM lowering) wants indices, so
// `densifyTypeIds` rewrites each key outside the table to its index before any of them runs: it is the first pass of
// every native pipeline (`EcoDensifyTypeIds`, `eco::buildEcoToEcoPipeline`) and the first step of eco-jvmc.
//
// `lowerTypeDescsToTable` turns the position-independent form of the type information (one `eco.type_desc` per type,
// named by key, CGEN_109) back into that table form, for the readers that want compile-time dense ids.
//
// They live in the dialect library, not with the passes, because the JVM lowering links the dialect but not the
// native passes.

#ifndef ECO_ECOTYPEKEYS_H
#define ECO_ECOTYPEKEYS_H

#include <cstdint>

#include "mlir/IR/BuiltinOps.h"
#include "mlir/Support/LLVM.h"

namespace eco {

// The least stable type key, 2^32: a key is never a valid index, nor the no-flags sentinel `kNoFlagsType`.
inline constexpr int64_t kTypeKeyBase = int64_t(1) << 32;

// `eco.flags_type` of a program without host flags (ECO_TYPE_NONE): never a key, kept as it is.
inline constexpr int64_t kNoFlagsType = 0xFFFFFFFF;

// The discardable attribute marking an `arith.constant` whose value is a type key.
inline constexpr const char *kTypeKeyMarker = "eco.type_key";

// Rewrites every stable type key outside the module's `eco.type_table` to the index of its entry, and removes the
// table's `type_keys`. The sites are: `eco.dbg`'s `arg_type_ids`; any op's `type_id` attribute (`eco.value.eq`'s
// discardable one, `eco.hash`'s inherent one); the `value` of an `arith.constant` marked `eco.type_key`, whose marker
// is removed; and any op's `eco.flags_type` (on `@main`) other than `kNoFlagsType`.
//
// A module without a type table, or whose table has no `type_keys`, is left unchanged (the front end with
// `names.stable` off, hand-written fixtures, a module already densified). Fails, with an error at the op, on: two
// tables with `type_keys`; a `type_keys` whose length is not that of `types`, or holding a value below `kTypeKeyBase`
// or twice the same key; and a site whose value is not one of the keys (a dense id mixed with keys, or a key of a type
// the table lacks), which would otherwise index the runtime's type graph with a value of 2^32 or more.
mlir::LogicalResult densifyTypeIds(mlir::ModuleOp module);

// Replaces the module's `eco.type_desc` ops (CGEN_109) by the equivalent `eco.type_table` and every symbol use of
// them by the descriptor's rank, its index in ascending (key[0], key[1]) order: the compile-time-ranks form, which
// every reader of the table form understands unchanged. It is the first step of eco-jvmc (JVM_DBG_001, JVM_EQ_002)
// and, under the native `--type-descs=table` fallback only, the first pass of the native pipeline
// (`EcoTypeDescsToTable`); natively descriptors are otherwise lowered to globals (CGEN_110).
//
// The table is laid out exactly as the front end lays out its own (`Compiler.GenerateMlir.TypeTable`) for the same
// types in the same order, so the result equals the table form of the same program: entry i of `types` is the
// descriptor of rank i; for each type in rank order its tuple elements (name index 0), record fields (heap order),
// constructors (each constructor's fields after its name) and function arguments are appended to `fields`,
// `ctors` and `func_args`; strings are deduplicated by content in first-use order, a type's own field and
// constructor names (a Nullable's null then value constructor name) before its `type_name`; `type_meta` has one
// entry per type, `[name index or -1, builtin, flags, items...]`, the items being a record's `name_order` or a
// custom-family type's `type_args` ranks. A bare constructor's field count carries bit 31.
//
// The uses rewritten are: `eco.type_id` (replaced by an `arith.constant` of the rank, i64), `eco.dbg` `arg_types`
// (to `arg_type_ids`), `eco.value.eq`'s discardable `type` (to `type_id`), and an `eco.flags_type` symbol (to an
// i64). The table is inserted where the first descriptor was, and the descriptors are erased.
//
// A module without descriptors is left unchanged. Fails, with an error at the op, on: a module that also has an
// `eco.type_table`; two descriptors with one key; and a reference to a symbol that is not a descriptor.
mlir::LogicalResult lowerTypeDescsToTable(mlir::ModuleOp module);

} // namespace eco

#endif // ECO_ECOTYPEKEYS_H
