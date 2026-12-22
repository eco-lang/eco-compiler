//===- EcoObjectLowering.h - Object flavour and lowering errors -----------===//
//
// The objects eco lowers come in two flavours that differ only where the
// consumer forces it (CGEN_103, plans/eco-run-jit-05-lazy-engine.md):
//
// - `Linker`: an object a system linker links (an executable, a shared
//   library). The bump state and the root-stack cursor are reached by inline
//   initial-exec TLS.
// - `Jit`: an object the JIT links in memory. TLS is reached by calls,
//   because RuntimeDyld mis-links initial-exec TLS relocations, unless
//   `ObjectLoweringOptions::jitInlineTls` (CGEN_104 JitHostTls: JITLink with
//   the host's thread-pointer offsets); on Apple every function gets a DWARF
//   FDE (`EcoObjectCodegenOptions`).
//
// Both are made by the same partition worker (`runEcoBackend` with
// `EcoBackendJob::partition`) for the same pinned target CPU. This header
// also names the stages a JIT load goes through and the error it reports, so
// that a host can say which stage failed without parsing text.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_OBJECT_LOWERING_H
#define ECO_OBJECT_LOWERING_H

#include "llvm/Support/Error.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdint>
#include <string>
#include <vector>

namespace eco {

// The prefix of a lazy unit's body names (CGEN_106): a tier-0 object names the
// body of its owned function `n` `__eco_body.n`, a tier-1 object (the
// re-lowering of a hot unit at `eco::jit::kTierUpLevel`, CGEN_107)
// `__eco_hot.n`. The set is closed: `lowerUnitModule` takes no other prefix.
// Both are reserved, no program symbol starts with either.
inline constexpr char kLazyBodyPrefix[] = "__eco_body.";
inline constexpr char kHotBodyPrefix[] = "__eco_hot.";

/**
 * What a tier-0 unit object counts (CGEN_108; an experiment beside the
 * sampler, plans/eco-run-tiering-06x5-counting-detector.md). `None` in every
 * shipped host. A counted object adds 1 to its unit's counter word, the i64
 * `__eco_count.<head public name>`, at the entry of each body, and under
 * `EntriesAndLoops` also in each loop latch. A tier-1 object and the data
 * unit never count.
 */
enum class UnitCounting : uint8_t {
    None,
    Entries,
    EntriesAndLoops,
};

// The prefix of a unit's counter symbol (CGEN_108): the engine defines
// `__eco_count.<head public name>` as an absolute symbol naming the unit's
// word in its counter page. Reserved, as the body prefixes are.
inline constexpr char kUnitCounterPrefix[] = "__eco_count.";

// "none", "entries" or "entries+loops": the value of the request key line.
constexpr const char *unitCountingName(UnitCounting c) {
    return c == UnitCounting::Entries           ? "entries"
           : c == UnitCounting::EntriesAndLoops ? "entries+loops"
                                                : "none";
}

/**
 * What a tier-0 unit object records for its tier-1 lowering (CGEN_112,
 * plans/jit-runtime-opt-01-branch-hints-and-guarded-inlining.md). `Targets`:
 * the call-site words of each generic call site (`__eco_sat_begin`) of each
 * owned function, in the unit's block `__eco_prof.<head public name>` (P4;
 * the default of eco-run's tiered runs at base level 0 since user ruling U20,
 * `ECO_RUN_TIER_PROFILE`). The branch form of P3 was removed by U20. A tier-1
 * object and the data unit never record.
 */
enum class UnitProfiling : uint8_t {
    None,
    Targets,
};

// "none" or "targets": the value of the request key line.
constexpr const char *unitProfilingName(UnitProfiling p) {
    return p == UnitProfiling::Targets ? "targets" : "none";
}

// The prefix of a unit's profile block symbol (CGEN_112): the engine defines
// `__eco_prof.<head public name>` as an absolute symbol naming the unit's
// block in the profile arena. Reserved, as the body prefixes are.
inline constexpr char kUnitProfilePrefix[] = "__eco_prof.";

// The call-site string attribute that carries a generic call site's feedback
// arms to `expandSatMarkers` (CGEN_113, P4): "<descriptor> <sat entry> ..."
// on the site's `__eco_sat_begin` call, set at tier 1 by `applyUnitFeedback`.
inline constexpr char kSatArmsAttr[] = "eco-sat-arms";

/**
 * The loop-swap form of a unit request (CGEN_109; an experiment behind a
 * test-host switch, plans/eco-run-tiering-08x5-loop-swapping.md). `None` in
 * every shipped host. `Sites`: a tier-0 object carries a swap site on each
 * back edge of each admitted loop. `Entries`: a tier-1 object carries one
 * loop entry `__eco_loop.<k>.<f>` per admitted loop `k` of owned function
 * `f`. The data unit has neither.
 *
 * The lazy forms (CGEN_110, plans/eco-run-tiering-11-lazy-loop-entries.md):
 * `LazySites`: a tier-0 object carries a lazy swap site on each back edge of
 * each admitted loop, which tests the loop's own word; `Entry`: a tier-1
 * object defines only the one loop entry `UnitRequest::loopEntry`.
 */
enum class LoopSwap : uint8_t {
    None,
    Sites,
    Entries,
    LazySites,
    Entry,
};

// "none", "sites", "entries", "lazy-sites" or "entry": the value of the
// request key line.
constexpr const char *loopSwapName(LoopSwap s) {
    return s == LoopSwap::Sites       ? "sites"
           : s == LoopSwap::Entries   ? "entries"
           : s == LoopSwap::LazySites ? "lazy-sites"
           : s == LoopSwap::Entry     ? "entry"
                                      : "none";
}

// The names of loop swapping (CGEN_109, HEAP_107), reserved as the body
// prefixes are: a loop entry is `__eco_loop.<k>.<f>`; the engine defines
// `__eco_swap.<head public name>` (the unit's swap word, followed by its
// transfers word) and `__eco_swap_area` (the transfer area) as absolute
// symbols inside the code slab.
inline constexpr char kLoopEntryPrefix[] = "__eco_loop.";
inline constexpr char kSwapWordPrefix[] = "__eco_swap.";
inline constexpr char kSwapAreaName[] = "__eco_swap_area";
// The lazy forms' page-wide words (CGEN_110, HEAP_108): the requests word a
// lazy site adds 1 to when it requests its entry, and the wait word, not 0
// only in the wait mode (`lazy-only`). Under the lazy forms
// `__eco_swap.<head>` names the unit's region: its transfers word, then one
// loop word per site.
inline constexpr char kSwapRequestsName[] = "__eco_swap_requests";
inline constexpr char kSwapWaitName[] = "__eco_swap_wait";
// The values of a loop word (HEAP_108): 0 idle; 1 .. kLoopWordNever - 1 a
// countdown; kLoopWordNever (wait mode only) the request ends without an
// entry; kLoopWordLimit and above the armed entry's address.
inline constexpr uint64_t kLoopWordNever = 65535;
inline constexpr uint64_t kLoopWordLimit = 65536;

// The words of the transfer area: the most live-ins of one loop that are not
// parameters of its function. And the most admitted loops of one function
// (each entry is a clone of most of the function).
inline constexpr unsigned kSwapAreaWords = 32;
inline constexpr unsigned kSwapMaxLoops = 4;

/**
 * What a lowering with a loop-swap form made (an output, in the unit facts):
 * the digest of its loop plan and, in site order, the name of the loop entry
 * of each site (`Sites`: the entry each site jumps to through the unit's swap
 * table; `Entries`: the entries the object defines). The engine arms a unit
 * only when its tier-0 and tier-1 facts are equal (HEAP_107).
 *
 * The lazy forms (CGEN_110) add, per site, the digest of that loop's plan
 * text alone (`LazySites`: one per site; `Entry`: the one entry's, which is
 * also `digest`). The eager forms leave it empty.
 */
struct LoopSwapFacts {
    std::string digest;                 // 16 hex digits; empty with no form
    std::vector<std::string> entries;   // `__eco_loop.<k>.<f>`, site order
    std::vector<std::string> siteDigests;   // 16 hex digits each, site order; lazy forms only
    bool empty() const { return digest.empty() && entries.empty(); }
    bool operator==(const LoopSwapFacts &o) const {
        return digest == o.digest && entries == o.entries && siteDigests == o.siteDigests;
    }
};

/**
 * Which consumer an object is lowered for (CGEN_103).
 */
enum class ObjectFlavour {
    Linker,   // a system linker: inline TLS
    Jit,      // the in-memory JIT: TLS by calls; DWARF unwind on Apple
};

/**
 * The options every object of one JIT run is lowered with. 13's cache keys
 * them; `eco::jit::objectLoweringOptionsFor` is their one source.
 */
struct ObjectLoweringOptions {
    unsigned optLevel = 2;                     // 0..3, the backend's level for every unit
    ObjectFlavour flavour = ObjectFlavour::Jit;
    unsigned unitMaxOps = 1024;                // the unit plan's cap (ECO_JIT_UNIT_MAX_OPS; kDefaultUnitMaxOps)
    bool verbose = false;                      // progress lines on stderr
    // Each function in its own section (EcoObjectCodegenOptions). Off only in
    // eco-jit-link-bench's configurations C and D (plans/eco-run-jit-11-jitlink.md).
    bool functionSections = true;
    // At most this many global definitions per data-unit object; 0: one data
    // object. Set under JITLink (kJITLinkDataSliceGlobals, step 0's
    // configuration B of plans/eco-run-jit-11-jitlink.md).
    unsigned dataSliceGlobals = 0;
    // CGEN_104: the Jit flavour with inline TLS, as eco::jit::decideHostTls
    // allows (plans/eco-run-jit-12-tls-fast-paths.md). An error with the
    // Linker flavour, which is always inline. One value per run.
    bool jitInlineTls = false;
};

/**
 * The stage of a JIT load at which a failure happened.
 */
enum class LoweringStage {
    Parse,      // reading, parsing or verifying the MLIR
    Pipeline,   // the MLIR lowering pipeline
    Plan,       // the unit plan and the split facts
    Symbols,    // the up-front missing-symbol check, or the engine's creation
    Backend,    // lowering a unit to an object
    Link,       // linking or publishing an object, or the code slab
};

// Returns the stage's name in lower case ("parse", "pipeline", ...).
inline const char *loweringStageName(LoweringStage stage) {
    switch (stage) {
    case LoweringStage::Parse: return "parse";
    case LoweringStage::Pipeline: return "pipeline";
    case LoweringStage::Plan: return "plan";
    case LoweringStage::Symbols: return "symbols";
    case LoweringStage::Backend: return "backend";
    case LoweringStage::Link: return "link";
    }
    return "unknown";
}

/**
 * A failure of a JIT load, with the stage it happened at. `message()` is the
 * text alone.
 */
class LoweringError : public llvm::ErrorInfo<LoweringError> {
public:
    static char ID;

    // Creates an error of `stage` saying `text`.
    LoweringError(LoweringStage stage, std::string text)
        : stage_(stage), text_(std::move(text)) {}

    // Returns the stage the load failed at.
    LoweringStage stage() const { return stage_; }
    // Returns the error text.
    const std::string &text() const { return text_; }

    void log(llvm::raw_ostream &os) const override { os << text_; }
    std::error_code convertToErrorCode() const override {
        return llvm::inconvertibleErrorCode();
    }

private:
    LoweringStage stage_;
    std::string text_;
};

/**
 * A speculative JIT unit's lowering stopped at a cancellation point because
 * the process is exiting (plans/eco-run-jit-06-speculative-lowering.md,
 * `EcoBackendJob::cancel`). Nothing of the unit is kept.
 */
class LoweringCancelled : public llvm::ErrorInfo<LoweringCancelled> {
public:
    static char ID;
    void log(llvm::raw_ostream &os) const override { os << "lowering cancelled at exit"; }
    std::error_code convertToErrorCode() const override {
        return llvm::inconvertibleErrorCode();
    }
};

} // namespace eco

#endif // ECO_OBJECT_LOWERING_H
