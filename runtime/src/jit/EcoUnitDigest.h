//===- EcoUnitDigest.h - Content digests and facts of cached units --------===//
//
// What the eco-run object cache stores besides an object, and what makes its
// key a function of the unit (plans/eco-run-jit-13-warm-start-cache.md,
// Design 2):
//
// - The *content digest* of a unit is BLAKE3-256 of its unit module printed in
//   MLIR's generic form, locations included and nothing elided, with every
//   printing flag set explicitly so that no registered command-line option
//   changes the text. The module digested is the very module the engine then
//   lowers, so everything stage 1 puts into it (the members' bodies, the
//   declarations with their attributes and hidden visibility, import copies,
//   module attributes and flags) is covered.
// - The *facts* of a lowered unit are what the engine's link needs besides
//   the object and cannot read back from it: the body names (for the slot
//   stores), the GC-leaf report (for the ledger, CGEN_072), the external
//   names (for the per-unit symbol check, CGEN_102) and the warnings and
//   remarks its lowering printed (printed again when a hit is published, so a
//   warm run's stderr is a cold run's). They are stored as text and decoded
//   with every count and name bounds-checked.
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

// BLAKE3-256 of `module` printed in generic form, locations included, nothing
// elided, with every printing flag set explicitly (no command-line option
// changes the text).
Digest unitContentDigest(mlir::ModuleOp module);

// The facts of `lowered` other than its object (bodies, gcReport,
// externalNames, diagnostics) in the text form of Design 2. Deterministic: the same
// LoweredUnit gives the same bytes.
std::string encodeUnitFacts(const eco::LoweredUnit &lowered);

// Fills `lowered.bodies`, `lowered.gcReport`, `lowered.externalNames` and
// `lowered.diagnostics` from `facts`; leaves `lowered.object` alone. Fails, changing nothing, on any
// malformed or out-of-bounds field.
llvm::Error decodeUnitFacts(llvm::StringRef facts, eco::LoweredUnit &lowered);

} // namespace eco::jit

#endif // ECO_JIT_UNIT_DIGEST_H
