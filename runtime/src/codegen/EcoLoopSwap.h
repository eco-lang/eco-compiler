//===- EcoLoopSwap.h - Loop swapping: the loop plan, sites and entries ----===//
//
// A call that spends a long time in one loop would stay in the slow code it
// started in, however good the code compiled for its function later is. Loop
// swapping lets such a call move while the loop is running: it leaves the
// tier-0 code, the form the function's unit first runs in, and goes on in tier-1
// code, a more optimized form. This component changes LLVM IR to make that
// possible.
//
// The move happens on a back edge, the branch from the end of a loop's body to
// its header, the block where each pass begins. On each back edge the tier-0 code
// gets a swap site: a test that is normally false and, behind it, a jump out of
// the function. The tier-1 side of the jump is a loop entry, a copy of the
// function that starts at the loop's header instead of at the top.
//
// The entry needs the values the loop was working with, its live-ins. The jump
// is a guaranteed tail call of the function's own type, so the parameters travel
// as arguments. The other live-ins go through the transfer area, a few words of
// memory that the site writes and the entry reads. The garbage collector neither
// reads nor updates the area, so no collection may happen between the first
// write and the last read. That is why the call is marked as one that never
// collects, and why the entry reads everything in its first block.
//
// The site and the entry are made in two separate lowerings of the unit, and
// must agree on which loop is meant and which word holds which value. Both
// derive this from a plan (`planLoopSwaps`), which is the same for the same IR. The
// functions that add sites and entries must therefore run on the IR as translated
// from MLIR, before any backend pass. There the unit's own functions are still the
// same in both tiers, apart from attributes that the plan does not read. The facts
// they return let the engine check the agreement (see `LoopSwapFacts`). Not every
// loop can be moved, and the plan says why a loop is refused.
//
// `LoopSwap` describes the two schemes, eager and lazy, and the declarations
// after it in `EcoObjectLowering.h` describe the words the added code uses. The
// memory behind those words belongs to the engine.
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

/// A live-in of a loop: a value that a copy of the function needs in order to
/// continue from the loop's header.
///
/// It is a phi of the header, a parameter used in the part of the function
/// reachable from the header, or an instruction outside the header that is used in
/// that part and has already run whenever the header is reached. An alloca is
/// never a live-in.
struct LoopSwapLiveIn {
    /// The phi, parameter or instruction, which belongs to the planned function. Not
    /// null in a plan.
    llvm::Value *value = nullptr;
    bool headerPhi = false;
    /// Whether this is an instruction of an enclosing loop. It can run again after
    /// the header, so in a loop entry the value has two sources: the transfer area
    /// and the instruction itself.
    bool enclosing = false;
    /// The index of the word of the transfer area that carries the value, or -1 for
    /// a parameter, which the swap call passes as an argument.
    int slot = -1;
};

/// A loop that can be swapped, with what its sites and its entry are built from.
///
/// The pointers refer into the planned function, and the record describes it as it
/// was when planned. A pointer dangles once the block or instruction is deleted.
struct LoopSwapLoop {
    unsigned number = 0; ///< The loop's number, as `LoopSwapPlan` defines it.
    llvm::BasicBlock *header = nullptr; ///< Not null in a plan.
    /// The blocks of the loop that branch to its header, one for each back edge.
    llvm::SmallVector<llvm::BasicBlock *, 2> latches;
    std::vector<LoopSwapLiveIn> liveIns;
    /// The allocas used in the part of the function reachable from the header. All
    /// uses of each are in one block. A loop entry gets new ones, and the contents
    /// of the old ones are not carried over.
    std::vector<llvm::AllocaInst *> localAllocas;
    /// The loop's line of `LoopSwapPlan::text`, with its newline.
    std::string line;
};

/// A loop that cannot be swapped, with the first reason found.
struct LoopSwapRefusal {
    unsigned number = 0; ///< The loop's number, as `LoopSwapPlan` defines it.
    unsigned depth = 1;  ///< The nesting depth, 1 for a loop inside no other.
    std::string reason;
};

/// The loops of one function, divided into those that can be swapped and those that
/// cannot, with a text that identifies the former.
///
/// A loop's number is its index among all loops of the function in preorder, where
/// each loop comes before the loops inside it. Refused loops are counted too.
struct LoopSwapPlan {
    std::vector<LoopSwapLoop> loops;
    std::vector<LoopSwapRefusal> refused;
    unsigned found = 0; ///< The number of loops in the function, admitted or not.
    /// A description of the admitted loops, from which the digests of `LoopSwapFacts`
    /// are made. Empty when no loop is admitted.
    ///
    /// Each admitted loop has a line with the function's name and type, the loop's
    /// number, the block indices of the header and latches, the number of local
    /// allocas, and the live-ins in order, each with its type and its parameter or
    /// instruction index. A last line has the function's name and its numbers of
    /// blocks and instructions. Attributes are left out.
    std::string text;
    /// The last line of `text`, with its newline. Empty when no loop is admitted.
    std::string functionLine;
};

/// Returns the plan of `f`'s loops, or an empty plan if `f` is a declaration.
///
/// At most `kSwapMaxLoops` loops are admitted, the first ones by number that meet
/// the other rules. `f` is not changed. The plan holds pointers into it, as
/// `LoopSwapLoop` describes.
LoopSwapPlan planLoopSwaps(llvm::Function &f);

/// Returns the name of the entry of loop `k` of `function`, `__eco_loop.<k>.<function>`.
std::string loopEntryName(unsigned k, llvm::StringRef function);
/// Returns the function part of the loop entry name `name`, or an empty string if
/// `name` does not have the form `loopEntryName` gives. The result points into the
/// characters of `name`.
llvm::StringRef loopEntryFunction(llvm::StringRef name);

/// Adds the swap sites of `LoopSwap::Sites` to tier-0 code: one on each back edge of
/// each admitted loop of each function of `owned` that `m` defines.
///
/// `owned` holds the unit's functions, its head first. A site loads the unit's swap
/// word, with a volatile load because the engine writes the word while the program
/// runs. While the word is 0, the loop goes on. Otherwise the site adds 1 to the
/// unit's transfers word, stores the live-ins that are not parameters into the
/// transfer area and makes the swap call, a `musttail` call through the table that
/// the swap word points at. The call has the call-site attributes
/// `gc-leaf-function` and `eco-swap-site`. `checkLoopSwapSites` finds it later by
/// the second.
///
/// Returns the facts, without site digests.
LoopSwapFacts addLoopSwapSites(llvm::Module &m, llvm::ArrayRef<std::string> owned);

/// Adds the loop entries of `LoopSwap::Entries` to tier-1 code: one for each
/// admitted loop of each function of `owned` that `m` defines.
///
/// An entry has the type, linkage, calling convention and GC strategy of its
/// function. It keeps the function's attributes, except that a parameter that is
/// not a live-in loses `noundef`, `nonnull`, `dereferenceable`,
/// `dereferenceable_or_null`, `range` and, unless it is an `sret` parameter,
/// `align`. Its first block loads the live-ins that are not parameters from the
/// transfer area and branches to the loop's header. An entry of a local function is
/// local too, so the caller must have the backend export it.
///
/// Returns the facts, without site digests. The digest covers the functions in the
/// order of `owned`, so the order must be the one the sites were added with.
LoopSwapFacts addLoopEntries(llvm::Module &m, llvm::ArrayRef<std::string> owned);

/// Returns the digest that identifies `loop`, a loop of `plan`, by itself: 16 hex
/// digits, a hash of the loop's line and the plan's `functionLine`.
std::string loopSiteDigest(const LoopSwapPlan &plan, const LoopSwapLoop &loop);

/// Adds the swap sites of `LoopSwap::LazySites` to tier-0 code: one on each back
/// edge of each admitted loop of each function of `owned` that `m` defines.
///
/// `owned` holds the unit's functions, its head first. Each loop has a loop word of its own, in the order of the
/// returned entries, and the sites on all its back edges use that one. On an ordinary pass a site loads the word
/// once, finds 0 and the loop goes on. Otherwise it acts on the word's value as `kLoopWordNever` describes: it counts
/// down, asks for the loop's entry by adding 1 to the requests word, sets a word of `kLoopWordNever` back to 0 and
/// goes on, or makes the transfer that a site of `addLoopSwapSites` makes, with the entry's address taken from the
/// loop word. If the wait word is not 0 when it asks, it waits in place until the loop word is no longer 0.
///
/// The blocks a site adds have names that begin with `eco.swap.`, and the swap call
/// is the only call in them.
///
/// Returns the facts, with a site digest for each entry.
LoopSwapFacts addLazyLoopSwapSites(llvm::Module &m, llvm::ArrayRef<std::string> owned);

/// Adds the one loop entry of `LoopSwap::Entry` to tier-1 code, and leaves it as the
/// only function among itself and `owned` that the object will define.
///
/// `entry` is the name of the entry, as `loopEntryName` gives it. The entry is made
/// as `addLoopEntries` makes one. Each function of `owned` that `m` defines is then
/// made hidden. If the entry can reach it through direct calls between functions of
/// `owned`, it becomes an `available_externally` definition, so that it can still
/// be inlined. Otherwise it becomes a declaration.
///
/// Returns the facts of that loop. Its site digest is also the digest of the whole.
/// Returns an error, with `m` unchanged, if `entry` does not name an admitted loop of
/// a function that is in `owned` and defined in `m`.
llvm::Expected<LoopSwapFacts> addLoopEntry(llvm::Module &m, llvm::ArrayRef<std::string> owned,
                                           llvm::StringRef entry);

/// Checks that the backend has left the swap calls of the tier-0 module `m` intact,
/// and returns an error if not.
///
/// Every call with the attribute `eco-swap-site` must still be `musttail` and `gc-leaf-function`, and must be
/// followed at once by a return, of its result if the function returns one. Without the second property a collection
/// could happen while live-ins are in the transfer area. There must be at least `minSites` such calls. When the sites
/// are added, each admitted loop gets one for each of its back edges, so there are then at least as many as admitted
/// loops.
///
/// With `lazy`, any other call in a block whose name begins with `eco.swap.` is an
/// error too.
llvm::Error checkLoopSwapSites(const llvm::Module &m, size_t minSites, bool lazy = false);

} // namespace eco

#endif // ECO_LOOP_SWAP_H
