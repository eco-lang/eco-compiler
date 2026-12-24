//===- EcoObjectLowering.h - Object names, forms and lowering errors ------===//
//
// The code that lowers a program for the JIT and the engine that links and
// runs the result are separate components. This header is the vocabulary they
// must agree on: how an object is to be lowered, the symbol names by which an
// object and the engine meet, and the errors a load reports.
//
// The JIT lowers a program in units. A unit is one or more functions lowered together into one object, and its first
// function is its head. One more unit, the data unit, holds the program's global data and owns no function.
//
// A unit can be lowered twice. Its tier-0 object is what it first runs from.
// If the unit turns out to be hot, the engine may lower it again at a higher
// optimization level, into a tier-1 object. It does so only when tiering is on
// and the unit is eligible (see `eco::jit::tierEligible`). The entry into one loop
// can also be a tier-1 object of its own (see `LoopSwap`). The engine gives a
// function's public name to its stub, a fixed address that leads to the
// current code, so the code itself, the function's body, needs a name of its
// own in each tier.
//
// Most of this header serves the move from tier 0 to tier 1. A tier-0 object
// can carry code that counts how often it runs, records which functions its
// call sites reach, or lets a running loop continue in tier-1 code. Which of
// these an object has, and how, is called its form below. The added code
// works on words in memory the engine owns. The object names such a word by an
// undefined symbol, and the engine defines the symbol as an absolute address.
// The prefixes defined below that start with `__eco_` are for such words, for
// bodies and for loop entries. They are reserved: a program symbol must not
// start with one.
//
// `jit/EcoTiering.h` has the defaults that `eco-run` takes for these forms. The
// engine gives them only to units that are eligible for tier 1.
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

/// The prefix of a body's name in a tier-0 object: the body of function `n` is
/// `__eco_body.n`.
///
/// This and `kHotBodyPrefix` are the only body prefixes `lowerUnitModule`
/// accepts.
inline constexpr char kLazyBodyPrefix[] = "__eco_body.";
/// The prefix of a body's name in a tier-1 object: the body of function `n` is
/// `__eco_hot.n`.
inline constexpr char kHotBodyPrefix[] = "__eco_hot.";

/// What a tier-0 object counts, so that hot units can be found.
///
/// Each event adds 1 to a single counter word that all functions of the unit
/// share (see `kUnitCounterPrefix`). A function with the `naked` attribute is
/// not counted. `lowerUnitModule` refuses any form but `None` for a tier-1
/// object and for the data unit.
enum class UnitCounting : uint8_t {
    None,
    Entries,         ///< Each entry to a body.
    /// Each entry to a body, and each pass through a loop latch, which is a block
    /// that jumps back to the start of its loop.
    EntriesAndLoops,
};

/// The prefix of the symbol that names a unit's counter word, an i64. The rest
/// of the symbol is the public name of the unit's head.
inline constexpr char kUnitCounterPrefix[] = "__eco_count.";

/// Returns "none", "entries" or "entries+loops".
///
/// A name other than "none" is part of the key that cached objects are stored
/// under, so changing one makes the objects stored with it unreachable.
constexpr const char *unitCountingName(UnitCounting c) {
    return c == UnitCounting::Entries           ? "entries"
           : c == UnitCounting::EntriesAndLoops ? "entries+loops"
                                                : "none";
}

/// What a tier-0 object records to guide the unit's tier-1 lowering.
///
/// `lowerUnitModule` refuses any form but `None` for a tier-1 object and for
/// the data unit.
enum class UnitProfiling : uint8_t {
    None,
    /// The targets that generic call sites reach, with a count for each, up to a
    /// fixed number of targets per site. A generic call site is one that calls a
    /// closure whose target is not known when the code is compiled. The counts go
    /// to the unit's profile block (see `kUnitProfilePrefix`), whose size is
    /// limited, so some sites may not be recorded.
    Targets,
};

/// Returns "none" or "targets", used in the cache key as the names of
/// `unitCountingName` are.
constexpr const char *unitProfilingName(UnitProfiling p) {
    return p == UnitProfiling::Targets ? "targets" : "none";
}

/// The prefix of the symbol that names a unit's profile block, the words its
/// call sites record into. The rest of the symbol is the public name of the
/// unit's head. `ProfileLayout` describes the words.
inline constexpr char kUnitProfilePrefix[] = "__eco_prof.";

/// The LLVM call-site attribute that tells the backend which targets a generic
/// call site is likely to reach, so that it can test for each and call it
/// directly.
///
/// `applyUnitFeedback` puts it on the site's `__eco_sat_begin` call, the marker
/// that begins the site's call sequence, in a tier-1 lowering. Its value is a list
/// of pairs separated by spaces. Each pair is the symbol of an evaluator
/// descriptor, the record that describes the function a closure calls (see
/// `EvaluatorDesc`), and the symbol of the function to call when the closure has
/// that descriptor.
inline constexpr char kSatArmsAttr[] = "eco-sat-arms";

/// What an object carries for loop swapping, which lets a call that is running a
/// loop in tier-0 code continue it in tier-1 code.
///
/// A tier-0 object has a swap site on each back edge of a loop, and a site can
/// jump to the loop's entry. A loop entry is a tier-1 copy of the function that
/// starts at the loop's header. Only the loops `planLoopSwaps` admits take part.
///
/// There are two schemes, and each has a form for each tier. In the eager one,
/// `Sites` and `Entries`, the tier-1 object of the unit holds the entries of all
/// its admitted loops. In the lazy one, `LazySites` and `Entry`, a loop's entry is
/// lowered into an object of its own when the running loop asks for it.
/// `lowerUnitModule` refuses a form in an object of the wrong tier, and any form
/// but `None` for the data unit.
enum class LoopSwap : uint8_t {
    None,
    Sites,     ///< Tier 0. The sites of a unit test one swap word they share.
    Entries,   ///< Tier 1. The object defines its bodies and every loop entry.
    LazySites, ///< Tier 0. The sites of a loop test that loop's own loop word.
    Entry,     ///< Tier 1. The object defines one loop entry, `UnitRequest::loopEntry`, and no body.
};

/// Returns "none", "sites", "entries", "lazy-sites" or "entry", used in the
/// cache key as the names of `unitCountingName` are.
constexpr const char *loopSwapName(LoopSwap s) {
    return s == LoopSwap::Sites       ? "sites"
           : s == LoopSwap::Entries   ? "entries"
           : s == LoopSwap::LazySites ? "lazy-sites"
           : s == LoopSwap::Entry     ? "entry"
                                      : "none";
}

/// The prefix of a loop entry's name. The entry of loop `k` of function `f` is
/// `__eco_loop.<k>.<f>`, where `k` is the loop's number in `f`.
inline constexpr char kLoopEntryPrefix[] = "__eco_loop.";
/// The prefix of the symbol that names a unit's words for loop swapping. The
/// rest of the symbol is the public name of the unit's head.
///
/// With `Sites` there are two words. The first is the swap word: 0 until the
/// unit's loop entries may be used, then the address of a table of their
/// addresses, in the order of `LoopSwapFacts::entries`. The second counts the
/// transfers made. With `LazySites` the first word counts the transfers, and a
/// loop word for each admitted loop follows, in that same order.
inline constexpr char kSwapWordPrefix[] = "__eco_swap.";
/// The symbol of the transfer area, through which a swap site hands a loop's
/// values to the loop entry. All units share it.
inline constexpr char kSwapAreaName[] = "__eco_swap_area";
/// The symbol of the requests word, to which a lazy swap site adds 1 when it asks
/// for its loop entry. All units share it.
inline constexpr char kSwapRequestsName[] = "__eco_swap_requests";
/// The symbol of the wait word. While it is not 0, a lazy swap site that asks for
/// its loop entry waits until the request is answered, instead of continuing in
/// tier-0 code. All units share it.
inline constexpr char kSwapWaitName[] = "__eco_swap_wait";
/// The value of a loop word that ends the wait of a site whose loop entry will
/// not come. The site sets the word back to 0 and continues in tier-0 code.
///
/// The other values of a loop word are:
/// - 0: no countdown and no entry. The word is 0 before the engine starts a
///   countdown, and again once a site has asked for the entry.
/// - 1 to `kLoopWordNever - 1`: a countdown. Each pass over a back edge of the
///   loop takes 1 off, and the pass that reaches 0 asks for the entry.
/// - `kLoopWordLimit` and above: the address of the loop entry, to which the
///   site jumps.
inline constexpr uint64_t kLoopWordNever = 65535;
/// The smallest value of a loop word that is the address of a loop entry.
inline constexpr uint64_t kLoopWordLimit = 65536;

/// The size of the transfer area in 8-byte words. Each value a loop needs takes
/// one word, except the function's own parameters, which the jump passes as
/// arguments. A loop that needs more words is not admitted.
inline constexpr unsigned kSwapAreaWords = 32;
/// The largest number of loops admitted in one function. It bounds the code size,
/// because each loop entry is a copy of the function.
inline constexpr unsigned kSwapMaxLoops = 4;

/// What a lowering with a loop-swap form made of a unit's loops.
///
/// The jump from a swap site to a loop entry is correct only if both tiers saw
/// the same loop with the same values in the same order. The digests are how
/// that is checked: they are hashes of a text that describes the loops, and the
/// engine lets a site reach an entry only when the facts of the two objects
/// agree.
///
/// Everything is empty when the lowering had no loop-swap form or admitted no
/// loop.
struct LoopSwapFacts {
    /// The digest of all the unit's admitted loops, 16 hex digits. With `Entry`,
    /// the digest of that one loop.
    std::string digest;
    /// The names of the loop entries: those the object defines, or, for a tier-0
    /// object, those its sites jump to, one for each admitted loop.
    std::vector<std::string> entries;
    /// The digest of each loop in `entries` by itself, 16 hex digits. Filled only
    /// with `LazySites` and `Entry`.
    std::vector<std::string> siteDigests;
    /// Returns whether there is neither a digest nor an entry.
    bool empty() const { return digest.empty() && entries.empty(); }
    /// Returns whether the digests, the entries and the site digests are all equal.
    bool operator==(const LoopSwapFacts &o) const {
        return digest == o.digest && entries == o.entries && siteDigests == o.siteDigests;
    }
};

/// The kind of linker a unit's object is meant for, which decides how its code
/// reaches the runtime's thread-local variables.
enum class ObjectFlavour {
    Linker, ///< A system linker. Thread-local variables are accessed inline.
    /// The JIT's in-memory linker. Thread-local variables are reached by calls,
    /// unless `ObjectLoweringOptions::jitInlineTls` is set.
    Jit,
};

/// The options that the objects of one JIT run are lowered with.
///
/// `eco::jit::objectLoweringOptionsFor` makes them for a load. A tier-1 request
/// replaces `optLevel` and keeps the rest. Every field but `verbose` is part of
/// the key that cached objects are stored under.
struct ObjectLoweringOptions {
    unsigned optLevel = 2; ///< The backend's optimization level, 0 to 3.
    ObjectFlavour flavour = ObjectFlavour::Jit;
    /// The size, in operations, up to which functions are grouped into one unit.
    /// A function above it has a unit to itself, and 0 gives every function its
    /// own unit. `buildUnitPlan` takes it as `maxOps`.
    unsigned unitMaxOps = 1024;
    /// Whether the load was asked for progress messages. It does not affect an
    /// object.
    bool verbose = false;
    /// Whether each function gets a section of its own.
    bool functionSections = true;
    /// The most global definitions that an object of the data unit holds on
    /// average, or 0 to make a single object. One object can hold more, because
    /// `dataSliceOf` assigns each global by a hash of its name.
    unsigned dataSliceGlobals = 0;
    /// Whether objects of the `Jit` flavour access thread-local variables inline.
    /// The engine must then link with the host's thread-pointer offsets, which
    /// `eco::jit::decideHostTls` gives where that is possible. `lowerUnitModule`
    /// refuses it together with the `Linker` flavour.
    bool jitInlineTls = false;
};

/// The stage of a JIT load or of a unit's lowering at which a failure happened.
enum class LoweringStage {
    Parse,    ///< Parsing or verifying the MLIR.
    Pipeline, ///< The MLIR lowering pipeline, or one of several load settings that is not valid.
    /// The object options, the unit plan or the split facts. Also a program with no
    /// `main`, and a tier selection with a name that is not a unit's head.
    Plan,
    Symbols,  ///< A symbol the runtime does not provide, or another reason the engine cannot start.
    Backend,  ///< Making the object of a unit.
    Link,     ///< Setting up the engine's code memory or linker, or linking or publishing an object.
};

/// Returns the enumerator's name in lower case, such as "parse", or "unknown" for
/// a value that is not an enumerator.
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

/// A failure to load a program into the JIT or to lower one of its units, with
/// the stage it happened at.
///
/// `message()` gives the text without the stage. A lowering that was cancelled
/// reports `LoweringCancelled` instead, which is not a `LoweringError`.
class LoweringError : public llvm::ErrorInfo<LoweringError> {
public:
    /// The identity of this error class: `llvm::Error` compares its address, not
    /// its value.
    static char ID;

    /// Creates an error of `stage` with the message `text`.
    LoweringError(LoweringStage stage, std::string text)
        : stage_(stage), text_(std::move(text)) {}

    /// Returns the stage that failed.
    LoweringStage stage() const { return stage_; }
    /// Returns the message. The reference is valid as long as this error exists.
    const std::string &text() const { return text_; }

    void log(llvm::raw_ostream &os) const override { os << text_; }
    std::error_code convertToErrorCode() const override {
        return llvm::inconvertibleErrorCode();
    }

private:
    LoweringStage stage_;
    std::string text_;
};

/// The report that a lowering, or the preparation for one, stopped because its
/// cancellation flag was set. It produced no result.
///
/// This is not a failure of the program. It is a class of its own so that a
/// caller can tell it from a `LoweringError`.
class LoweringCancelled : public llvm::ErrorInfo<LoweringCancelled> {
public:
    /// The identity of this error class: `llvm::Error` compares its address, not
    /// its value.
    static char ID;
    void log(llvm::raw_ostream &os) const override { os << "lowering cancelled at exit"; }
    std::error_code convertToErrorCode() const override {
        return llvm::inconvertibleErrorCode();
    }
};

} // namespace eco

#endif // ECO_OBJECT_LOWERING_H
