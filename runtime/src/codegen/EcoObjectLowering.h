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
