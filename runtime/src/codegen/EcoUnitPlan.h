//===- EcoUnitPlan.h - Module-aligned backend units for EcoSplit ----------===//
//
// A *unit* is the backend's cache granularity (incremental-builds docs 06 and
// 11, Stage A): one object file per unit, reusable whenever the unit's bytes
// are. Units follow source ownership, so an edit dirties the units of the
// definitions it changed and not a hardware-sized share of the program. The
// number of units is independent of the number of worker threads, of the
// object cache being on or off, and of build history: the plan is a pure
// function of the module's symbols, their identity metadata, their reference
// graph and their sizes.
//
// Ownership comes from the stable-identity contract
// (contract-stable-ids.txt, revision 1): a defined symbol carrying
// `eco.unit_id` belongs to that unit, and its `eco.owner` (the source
// definition or specialization it was made for) keeps it with its siblings
// when a unit is split. That is the *metadata* policy. A module whose
// definitions carry no identity metadata at all (a producer that predates the
// contract) gets the separate *legacy* policy, which reads the source module
// from the symbol name; its units have their own ids, so a legacy object can
// never be reused under the metadata policy or the reverse.
//
// Under either policy a definition with no unit of its own is a *follower*:
// it joins the unit (and owner) of the symbols that refer to it when they
// all agree. Followers are resolved by rounds that each read only the
// previous round's state, so the result does not depend on module order.
// Whatever is left (entry points nothing refers to, helpers shared across
// units, cycles of followers) goes to the *link unit*, `kLinkUnitId`, which
// also holds every top-level operation that is not a symbol, such as
// `main`'s scaffolding, ports registration and the type table. The link unit
// is regenerated, not reused by identity: like every unit it hits only when
// its bytes are unchanged.
//
// A unit whose functions hold more than `kSplitAboveOps` MLIR operations is
// split into `ceil(ops / kSubUnitOps)` sub-units, each definition placed by a
// jump consistent hash of its owner key. The count depends only on that
// unit's own size, so crossing the boundary re-buckets that unit alone.
//
//===----------------------------------------------------------------------===//
#ifndef ECO_UNIT_PLAN_H
#define ECO_UNIT_PLAN_H

#include "llvm/ADT/StringRef.h"

#include <cstdint>
#include <string>
#include <vector>

namespace eco::units {

// The backend link unit's id.
inline constexpr const char *kLinkUnitId = "eco.unit.v1:link";
// The policies, named in reports.
inline constexpr const char *kPolicyMetadata = "eco.units.meta.v1";
inline constexpr const char *kPolicyLegacy = "eco.units.legacy-names.v1";
// The prefix of legacy unit ids.
inline constexpr const char *kLegacyUnitPrefix = "eco.units.legacy:";
// A unit with more function operations than this is split.
inline constexpr uint64_t kSplitAboveOps = 8192;
// The target size of a sub-unit of a split unit.
inline constexpr uint64_t kSubUnitOps = 4096;

/**
 * What the planner knows of one top-level symbol.
 */
struct SymbolFacts {
    std::string name;     // The symbol name.
    bool isDef = false;   // Whether it is a definition (else not placed).
    bool isFunc = false;  // Whether it is a function (only these have cost).
    std::string unitId;   // `eco.unit_id`, or empty.
    std::string ownerKey; // `eco.owner`, or empty.
    uint64_t cost = 0;    // MLIR operations in its body.
};

/**
 * The planner's input: the symbols and who refers to whom.
 */
struct PlanInput {
    std::vector<SymbolFacts> symbols;
    // Out-edges in compressed sparse row form, as `symgraph::Graph` has them:
    // the targets of symbol `i` are `outTarget[outBegin[i]..outBegin[i+1])`.
    std::vector<uint32_t> outBegin, outTarget;
    // Targets of references from top-level operations that are not symbols.
    std::vector<uint32_t> extraRoots;
    // Whether the module has top-level operations that are not symbols (they
    // live in the link unit, so it must exist).
    bool hasNonSymbolOps = false;
};

/**
 * The units of one module.
 */
struct UnitPlan {
    const char *policy = kPolicyLegacy; // Which policy made it.
    std::vector<std::string> unitIds;   // Sorted, unique.
    std::vector<int> unitOf; // Per symbol: its unit's index, or -1 if not a def.
    int linkUnit = -1;       // The link unit's index, or -1 if there is none.
};

// Plans the units of `in`, as the file comment describes.
UnitPlan planUnits(const PlanInput &in);

// Returns the legacy unit id the symbol name `name` gives, or empty when the
// name names no source module.
std::string legacyUnitOfSymbol(llvm::StringRef name);

// Returns the legacy owner key of `name`: the definition it specializes.
std::string legacyOwnerKey(llvm::StringRef name);

// Returns bucket `[0, buckets)` for `key` by Lamping and Veach's jump
// consistent hash.
uint32_t jumpHash(uint64_t key, uint32_t buckets);

// Returns the 64-bit FNV-1a hash of `s`.
uint64_t fnv1a64(llvm::StringRef s);

// Returns the LLVM module name for unit `unitId`: `eco-unit-` and the first
// 16 hex digits of its SHA-256. It reaches the object's `STT_FILE` symbol.
std::string unitModuleName(llvm::StringRef unitId);

} // namespace eco::units

#endif // ECO_UNIT_PLAN_H
