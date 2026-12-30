// Generated code names an Elm type by a number, its type id. Much of the compiler and the runtime wants that number to
// be an index into one table of the program's types, but an index is a bad thing to write into a function: a type
// added anywhere in the program can change the indices of others, and with them the code of functions that have not
// changed. The front end can therefore name types in a form that does not depend on the rest of the program. This
// component turns those names into indices.
//
// The table is the `eco.type_table` operation. Its `types` attribute has one entry per type, and the index of a type is
// the position of its entry. There are two forms of stable name, and one function for each:
//
// - A type key is a number, `kTypeKeyBase` plus a hash of the type. The module still has a type table, whose
//   `type_keys` attribute lists the key of each entry of `types`. Only the ids outside the table are keys. Those inside
//   it, by which one type refers to another, are indices already. `densifyTypeIds` replaces the keys by indices.
//
// - A type descriptor is an `eco.type_desc` operation, a symbol that describes one type and refers to other types by
//   their symbols. The module then has no type table. `lowerTypeDescsToTable` builds the table from the descriptors
//   and replaces references to them by ranks. The rank of a descriptor is its position when all the module's
//   descriptors are sorted by their keys, and is the index of its entry in the new table. A descriptor's key is a pair
//   of numbers, not a type key in the sense above.
//
// The function that a module needs must run before anything that reads its type ids as indices. The native back end can
// also lower descriptors directly, without a table. The JVM lowering always turns them into a table first.
//
// The functions are in the dialect library and not with the passes, because the JVM lowering uses them and links the
// dialect but not the native passes.

#ifndef ECO_ECOTYPEKEYS_H
#define ECO_ECOTYPEKEYS_H

#include <cstdint>

#include "mlir/IR/BuiltinOps.h"
#include "mlir/Support/LLVM.h"

namespace eco {

/// The smallest type key, 2^32. Indices and `kNoFlagsType` fit in 32 bits, so a key cannot be mistaken for either.
inline constexpr int64_t kTypeKeyBase = int64_t(1) << 32;

/// The value of the `eco.flags_type` attribute in a program that takes no flags from its host. It names no type, and
/// `densifyTypeIds` leaves it as it is. It must equal `ECO_TYPE_NONE` in `eco/eco_embed.h`, and the value that the
/// front end writes for such a program.
inline constexpr int64_t kNoFlagsType = 0xFFFFFFFF;

/// The name of the discardable attribute that marks an `arith.constant` whose value is a type key. `densifyTypeIds`
/// takes a constant without it for an ordinary number.
inline constexpr const char *kTypeKeyMarker = "eco.type_key";

/// Replaces the type keys in `module`, outside its type table, by the indices of their entries, and removes the table's
/// `type_keys`.
///
/// Keys are looked for in these places:
///
/// - `arg_type_ids` of `eco.dbg`;
/// - `type_id` of `eco.hash`;
/// - the value of an `arith.constant` marked with `kTypeKeyMarker`, whose mark is removed;
/// - on an operation that is none of these, a discardable `type_id`, such as that of `eco.value.eq`, and a discardable
///   `eco.flags_type`, which the front end puts on `@main`, unless it is `kNoFlagsType`.
///
/// A discardable `type_id` or `eco.flags_type` that is not an integer is left alone. A module in which no type table
/// has `type_keys` is left unchanged, since its ids are taken to be indices already.
///
/// Fails, with an error at the operation concerned, if:
///
/// - two tables have `type_keys`;
/// - `type_keys` differs in length from `types`, holds a value below `kTypeKeyBase`, or holds one key twice;
/// - an id in one of the places above is not in `type_keys`. This also catches an index in a module that uses keys.
///   Left alone, an unknown key would be used as an index of 2^32 or more into the runtime's type graph;
/// - the mark is on a constant that is not an integer, or on an operation other than `arith.constant`, `eco.dbg` and
///   `eco.hash`. On the last two it is ignored.
///
/// After a failure some keys may already have been replaced, so the module must not be used further.
mlir::LogicalResult densifyTypeIds(mlir::ModuleOp module);

/// Replaces the `eco.type_desc` operations of `module` by one `eco.type_table`, and the references to them by ranks.
/// The rank of a descriptor is its position in ascending order of (`key[0]`, `key[1]`).
///
/// These references are replaced:
///
/// - `eco.type_id` becomes an `arith.constant` of the rank;
/// - `arg_types` of `eco.dbg` becomes `arg_type_ids`;
/// - the discardable `type` of `eco.value.eq` becomes `type_id`;
/// - on an operation that is none of these, a discardable `eco.flags_type` that is a symbol becomes an `i64`. An
///   integer there is left alone.
///
/// The table takes the place of the first descriptor in the module. It has no `type_keys`, because its ids are indices
/// from the start. It must be laid out as the front end lays out the tables it writes itself
/// (`Compiler.GenerateMlir.TypeTable`), so that readers need to know only one layout. `Elm::tg::registerTypeDescs`,
/// which builds a type graph from descriptors at run time, must agree with it too. The layout is:
///
/// - Entry i of `types`, and of `type_meta`, belongs to the descriptor of rank i.
/// - `fields`, `ctors` and `func_args` are filled type by type in rank order. `fields` gets a tuple's elements (with
///   name index 0), a record's fields in heap order, and the fields of each constructor.
/// - The field count of a bare constructor, one whose value is its only field's own word with the constructor's index
///   added, has bit 31 set.
/// - `strings` holds each string once, in order of first use. A type's field and constructor names come before its
///   `type_name`. A constructor's own name comes before those of its fields. In a nullable type, the name of the
///   constructor without a field comes before that of the other.
/// - An entry of `type_meta` is `[name index or -1, builtin, flags, items...]`. The items are the `name_order` of a
///   record, or the ranks of the `type_args` of a custom type.
///
/// A module without descriptors is left unchanged. The descriptors must be ones that their verifier accepts, because
/// some of the attributes that a kind requires, and the form of the entries of `fields` and `ctors`, are not
/// checked here.
///
/// Fails, with an error at the operation concerned, if:
///
/// - the module also has an `eco.type_table`;
/// - two descriptors have the same key;
/// - a reference, in a descriptor or in one of the places above, does not name a descriptor of the module;
/// - a descriptor's kind is unknown;
/// - there is an `eco.type_id` to replace and the `arith` dialect is not loaded in the context.
///
/// After a failure some references may already have been replaced, so the module must not be used further.
mlir::LogicalResult lowerTypeDescsToTable(mlir::ModuleOp module);

} // namespace eco

#endif // ECO_ECOTYPEKEYS_H
