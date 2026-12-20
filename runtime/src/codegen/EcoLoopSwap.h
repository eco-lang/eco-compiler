//===- EcoLoopSwap.h - Loop swapping: the loop plan, sites and entries ----===//
//
// Hot loop swapping of eco-run's tiering (CGEN_109, HEAP_107; an experiment
// behind a test-host switch, plans/eco-run-tiering-08x5-loop-swapping.md).
// A call that is running a loop in tier-0 code moves into tier-1 code at a
// loop back edge: the tier-0 code stores the loop's live-ins into the
// transfer area and makes a guaranteed tail call of the loop's tier-1 entry,
// which loads them and continues at the loop header.
//
// Everything here works on a unit's translated LLVM IR, before any pass of
// the backend ran. That IR is the same for a unit's tier-0 and tier-1
// lowering (CGEN_107), so `planLoopSwaps` gives both the same loops, numbered
// the same, with the same ordered live-ins.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_LOOP_SWAP_H
#define ECO_LOOP_SWAP_H

#include "EcoObjectLowering.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/Error.h"

#include <string>
#include <vector>

namespace llvm {
class AllocaInst;
class BasicBlock;
class Function;
class Module;
class Value;
} // namespace llvm

namespace eco {

/**
 * One live-in of a loop: a value a second copy of the function needs in order
 * to continue from the loop header. A phi of the header, an argument used in
 * the part of the function reachable from the header, or an instruction whose
 * block dominates the header and which is used in that part.
 */
struct LoopSwapLiveIn {
    llvm::Value *value = nullptr;
    bool headerPhi = false;
    // An instruction of an enclosing loop: its block is reachable from the
    // header, so a loop entry has two definitions of it.
    bool enclosing = false;
    // The word of the transfer area that carries it, or -1 for an argument,
    // which the swap call passes in its own position.
    int slot = -1;
};

/**
 * One admitted loop of a function.
 */
struct LoopSwapLoop {
    unsigned number = 0;   // `k`: the loop's index among the function's loops, preorder
    llvm::BasicBlock *header = nullptr;
    llvm::SmallVector<llvm::BasicBlock *, 2> latches;
    std::vector<LoopSwapLiveIn> liveIns;
    // The allocas used in the part reachable from the header; each has all its
    // uses in one block, so its contents are not live across the header, and
    // a loop entry gets a fresh one.
    std::vector<llvm::AllocaInst *> localAllocas;
    // This loop's line of the plan text (`LoopSwapPlan::text`).
    std::string line;
};

/**
 * One loop that is not admitted, with the first rule it fails.
 */
struct LoopSwapRefusal {
    unsigned number = 0;
    unsigned depth = 1;
    std::string reason;
};

/**
 * The loops of one function: the admitted ones (at most `kSwapMaxLoops`), the
 * refused ones, and the text both tiers must agree on.
 */
struct LoopSwapPlan {
    std::vector<LoopSwapLoop> loops;
    std::vector<LoopSwapRefusal> refused;
    unsigned found = 0;   // natural loops of the function
    // For each admitted loop: the function's name and type, the loop number,
    // the header's and latches' block indices and the ordered live-ins (the
    // argument index or the instruction index within the function, and the
    // type); plus the function's block and instruction counts. No attribute
    // is part of it. Empty when no loop is admitted.
    std::string text;
    // The last line of `text`, the function's (empty when no loop is
    // admitted). A loop's site digest (CGEN_110) is the digest of its `line`
    // followed by this one.
    std::string functionLine;
};

// Returns the loop plan of `f`, a definition in translated IR. Pure: it reads
// `f` and changes nothing (it takes a non-const reference because LLVM's loop
// analysis does). Deterministic for a given function.
LoopSwapPlan planLoopSwaps(llvm::Function &f);

// The name of loop `k`'s entry of function `f`: `__eco_loop.<k>.<f>`.
std::string loopEntryName(unsigned k, llvm::StringRef function);
// The function a loop entry name belongs to, or an empty string when `name`
// is not a loop entry name.
llvm::StringRef loopEntryFunction(llvm::StringRef name);

// Tier 0 (`LoopSwap::Sites`): adds a swap site on each back edge of each
// admitted loop of each function of `owned` that `m` defines. A site loads
// the unit's swap word `__eco_swap.<owned[0]>` (volatile) and, when it is not
// null, runs a cold block that adds 1 to the unit's transfers word, stores
// the loop's live-ins into `__eco_swap_area`, and makes a `musttail` call of
// the function's own type through the unit's swap table, with the call-site
// attributes `gc-leaf-function` and `eco-swap-site`. Returns the facts.
LoopSwapFacts addLoopSwapSites(llvm::Module &m, llvm::ArrayRef<std::string> owned);

// Tier 1 (`LoopSwap::Entries`): adds, for each admitted loop `k` of each
// function `f` of `owned` that `m` defines, the function `__eco_loop.<k>.<f>`:
// a clone of `f` (same type, linkage, calling convention, GC strategy and
// attributes) whose entry block loads the loop's live-ins from
// `__eco_swap_area` and branches to the loop header. Returns the facts; the
// caller has the backend export the entries as it exports `owned`.
LoopSwapFacts addLoopEntries(llvm::Module &m, llvm::ArrayRef<std::string> owned);

// The site digest of loop `loop` of a plan (CGEN_110): the digest of the
// loop's line followed by its function's line, 16 hex digits.
std::string loopSiteDigest(const LoopSwapPlan &plan, const LoopSwapLoop &loop);

// Tier 0, lazy (`LoopSwap::LazySites`, CGEN_110): adds a lazy swap site on
// each back edge of each admitted loop of each function of `owned` that `m`
// defines. Site `K` (in the order of the returned entries) tests its own
// loop word, word 1 + K of the unit's region `__eco_swap.<owned[0]>` (word 0
// is the transfers word), with one volatile load and a never-taken branch.
// Its cold blocks, all named `eco.swap.*`, count the word down, request the
// entry when it reaches 0 (adding 1 to `__eco_swap_requests`), spin while
// `__eco_swap_wait` is set until the word is not 0, and, when the word holds
// an address, transfer as a `Sites` site does with the entry taken from the
// word. No block but the transfer's has a call. Returns the facts with one
// site digest per site.
LoopSwapFacts addLazyLoopSwapSites(llvm::Module &m, llvm::ArrayRef<std::string> owned);

// Tier 1, one entry (`LoopSwap::Entry`, CGEN_110): adds the loop entry
// `entry` (`__eco_loop.<k>.<f>`, f one of `owned`), the same clone as
// `addLoopEntries` makes, and isolates it: every function of `owned` becomes
// a hidden declaration, or a hidden `available_externally` definition when
// the entry reaches it by direct calls (transitively), so the object defines
// the entry alone. Returns the facts (the loop's site digest as digest and
// as its one site digest), or an error when `entry` is not an admitted loop
// of a member.
llvm::Expected<LoopSwapFacts> addLoopEntry(llvm::Module &m, llvm::ArrayRef<std::string> owned,
                                           llvm::StringRef entry);

// After the backend, tier 0: returns an error naming CGEN_109 unless every
// call of `m` with the call-site attribute `eco-swap-site` is still
// `musttail`, still `gc-leaf-function` and followed by its `ret`, and there
// are at least `minSites` of them (the number of loops with sites: each has
// one call per back edge). With `lazy` (CGEN_110) it also refuses any other
// call in a block whose name begins with `eco.swap.`.
llvm::Error checkLoopSwapSites(const llvm::Module &m, size_t minSites, bool lazy = false);

} // namespace eco

#endif // ECO_LOOP_SWAP_H
