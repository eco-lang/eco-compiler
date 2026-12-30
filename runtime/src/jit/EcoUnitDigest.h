//===- EcoUnitDigest.h - Content digests and facts of cached units --------===//
//
// The JIT compiles a program in units. It can keep the object that lowering a unit produced and use it again in a
// later run, if it can tell that the unit is the same and can recover what it knew about the object. This component
// supplies both: a digest that identifies a unit's content, and a text that carries the facts about its object.
//
// The *content digest* is the BLAKE3 digest of the unit's MLIR module, printed as text. Whatever is part of the printed
// module is covered: function bodies, declarations with their attributes and visibility, copies of functions imported
// from other units, module attributes and source locations. The options of the lowering are not part of the module, so
// the digest does not cover them, and a cache key needs them as well. For the slices of a program's constant data, whose text
// is very long, a digest of the module's structure is used instead. `EcoUnitLoweringKey.h` writes them as text.
//
// The *unit facts* are what the engine needs to know about an object and does not read from the object itself:
//
// - the names of the function bodies, whose addresses the engine publishes;
// - which functions the unit itself defines, which of those were marked as unable to collect garbage, and which
//   functions defined elsewhere it assumes to be so, from which the engine checks that the units agree;
// - the external names that the lowered module uses, which the engine checks before it links the object;
// - the warnings and remarks of the lowering, so that a run that finds the object in the cache can print them too;
// - the loop-swap facts, which describe the loops at which running code can move to a more optimised version;
// - the profile layout, which gives the meaning of the words in which the object counts the targets of its closure
//   calls, where it does so.
//
// Decoding checks the form of the text and refuses one that is malformed. It does not check that the text is
// undamaged, which is the task of the cache (see `UnitObjectCache::lookup`), and it cannot detect a well-formed text
// that belongs to another object.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JIT_UNIT_DIGEST_H
#define ECO_JIT_UNIT_DIGEST_H

#include "EcoUnitCache.h"
#include "EcoUnitLowering.h"

#include "mlir/IR/BuiltinOps.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"

#include <string>

namespace eco::jit {

/// Returns the BLAKE3 digest of `module` printed in MLIR's generic form, with source locations and with no large
/// constant or resource left out.
///
/// To identify the input of a lowering, call this before the lowering, which may rewrite the module. The command-line
/// options that MLIR offers for its printer do not affect the result.
Digest unitContentDigest(mlir::ModuleOp module);

/// Returns a digest of `module` that tells apart what `unitContentDigest` tells apart, but is not equal to it.
///
/// It goes through the operations and prints each attribute and type once, however often the module uses it. For a module
/// that repeats long types in many operations, as those of data slices do, that is many times faster than printing it.
Digest moduleStructureDigest(mlir::ModuleOp module);

/// Returns the facts of `lowered` as text. Equal facts give equal text. `decodeUnitFacts` can read the text back if
/// the swap facts and the profile layout are consistent, as those that `lowerUnitModule` makes are. This function
/// does not check them.
///
/// The text holds `bodies`, `gcReport`, `externalNames`, `diagnostics`, `swap` and `profile`. The other members are
/// left out: the objects themselves, `abiStable`, `abiChanged` and `profileApplied`.
std::string encodeUnitFacts(const eco::LoweredUnit &lowered);

/// Reads `facts`, a text that `encodeUnitFacts` made, and replaces `bodies`, `gcReport`, `externalNames`,
/// `diagnostics`, `swap` and `profile` of `lowered` with what it holds. The other members are left alone.
///
/// Returns an error, and leaves `lowered` unchanged, if the text is malformed or has another version of the format.
llvm::Error decodeUnitFacts(llvm::StringRef facts, eco::LoweredUnit &lowered);

} // namespace eco::jit

#endif // ECO_JIT_UNIT_DIGEST_H
