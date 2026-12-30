//===- EcoGCPrepare.cpp - GC preparation pass -----------------------------===//
//
// The lowering to the LLVM dialect can make several adjacent objects with one request to the runtime, but it does not
// choose which. This pass chooses, and records its choice in attributes. It also ends the part of the pipeline in
// which a call may be treated as pure. `createEcoGCPreparePass` in Passes.h gives the contract; this comment is about
// how the groups are formed.
//
// An allocation group is a run of allocations that the lowering may make together: it requests one region of their
// combined size and then initialises each object in place. The ops of a group are its members, and the first of them is
// its leader. An allocation that this pass handles and that is made by itself is a group of one; `isMayAllocOp` says
// which it handles.
//
// `processBlock` forms the groups of a block in two steps:
//
// 1. It extends the current group with each allocation that directly follows, for as long as it can. Some allocations,
//    such as an `eco.box`, may not share a group. A group of two or more must stay below `GroupLargeObjectThreshold`,
//    and no member may use the result of another. The last rule comes from the shape of the lowered code, where the
//    members are initialised in blocks that come before the one that defines their results, so such a use would not be
//    dominated by its definition.
// 2. By default it splits a group back into groups of one if every member could be allocated inline, because a group is
//    lowered to runtime calls that the inline form does not need. `splitInlineGroupsEnabled` gives the conditions.
//
// A marked group is not always lowered as one: `lowerAllocGroups` in EcoToLLVMInternal.h says which groups it leaves
// alone or cuts short. That lowering computes the members' sizes with a function of its own, `computeAllocSize` in
// EcoToLLVMHeap.cpp, and those are the sizes that place the objects. `getFixedAllocSizeForGrouping` here must give the
// same sizes, or groups are cut in the wrong places.
//
// Much of the file is the merge census, a measurement that changes no IR. It counts the allocations that could join an
// earlier run of allocations if they were moved up past the ops in between.
//
//===----------------------------------------------------------------------===//

#include "mlir/IR/Threading.h"
#include "EcoToLLVMInternal.h"
#include "../dialect/EcoDialect.h"
#include "../dialect/EcoOps.h"
#include "../Passes.h"
#include "EcoParallel.h"

#include "mlir/Dialect/Func/IR/FuncOps.h"
#include "mlir/IR/Builders.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/Pass/Pass.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/Support/Debug.h"

#define DEBUG_TYPE "eco-gc-prepare"

using namespace mlir;

namespace {

/// Returns whether `op` is an allocation that this pass puts in a group, if only in a group of one.
///
/// Not every op that allocates is one: `eco.papCreate`, `eco.papExtend`, `eco.papCreateGroup`, `eco.make.closure` and
/// `eco.to_heap`, among others, are not. An `eco.box` is, whatever its operand, although a Bool needs no object.
static bool isMayAllocOp(Operation *op) {
    if (op->hasAttr("eco.on_stack")) return false;    // It takes no memory of the nursery.
    return isa<eco::AllocateStringOp>(op) ||
           isa<eco::AllocateClosureOp>(op) ||
           isa<eco::ListConstructOp>(op) ||
           isa<eco::Tuple2ConstructOp>(op) ||
           isa<eco::Tuple3ConstructOp>(op) ||
           isa<eco::RecordConstructOp>(op) ||
           isa<eco::CustomConstructOp>(op) ||
           isa<eco::BoxOp>(op) ||
           isa<eco::AllocateOp>(op);
}

/// Returns whether `op` may share a group with other allocations: whether it is an `eco.allocate_string`, or an
/// `eco.construct.*` op that makes a list cell, a tuple, a record, or a custom value without a hash slot.
///
/// An `eco.box` may not, although its size is known. The lowering makes a box of an Int, Float or Char only by a call
/// of a runtime function, and it has no way to initialise one in a region.
static bool hasFixedAllocSize(Operation *op) {
    if (isa<eco::BoxOp>(op)) return false;
    // A custom with a hash slot, a word after its fields that caches its hash, is allocated alone: the lowering of
    // groups neither counts that word nor sets the header flag that announces it.
    if (auto customOp = dyn_cast<eco::CustomConstructOp>(op))
        return !customOp.getHashSlot();
    return isa<eco::AllocateStringOp>(op) ||
           isa<eco::ListConstructOp>(op) ||
           isa<eco::Tuple2ConstructOp>(op) ||
           isa<eco::Tuple3ConstructOp>(op) ||
           isa<eco::RecordConstructOp>(op);
}

/// Returns the size in bytes, a multiple of 8, of the object that `op` allocates as a member of a group. `op` should be
/// one that `hasFixedAllocSize` accepts. For a custom with a hash slot the result leaves out the slot, and for any
/// other op it is 0.
///
/// For the ops that `hasFixedAllocSize` accepts, the result must equal that of `computeAllocSize` in EcoToLLVMHeap.cpp,
/// from which the lowering takes the size of the region and the place of each member in it.
static int64_t getFixedAllocSizeForGrouping(Operation *op) {
    if (auto allocStr = dyn_cast<eco::AllocateStringOp>(op))
        return static_cast<int64_t>(eco::detail::layout::utf16StringByteSize(allocStr.getLength()));
    if (isa<eco::ListConstructOp>(op)) return 24;
    if (isa<eco::Tuple2ConstructOp>(op)) return 24;
    if (isa<eco::Tuple3ConstructOp>(op)) return 32;
    // Includes the extension kind words that follow the fields of a wide record or custom.
    if (auto recOp = dyn_cast<eco::RecordConstructOp>(op))
        return static_cast<int64_t>(eco::detail::layout::recordByteSize(recOp.getFieldCount()));
    if (auto customOp = dyn_cast<eco::CustomConstructOp>(op))
        return static_cast<int64_t>(eco::detail::layout::customByteSize(customOp.getSize()));
    return 0;
}

/// The size in bytes that a group of two or more must stay below. An allocation that would bring the group to this size
/// or more starts a new group. A group of one may be larger, as a long String is.
///
/// Despite the name, this is not the runtime's large-object threshold, which is 8 KiB by default. EcoToLLVMHeap.cpp and
/// Heap.hpp assert that the widest record and custom are smaller than this, each with its own copy of the number.
static constexpr int64_t GroupLargeObjectThreshold = 32 * 1024;

/// Returns whether `op` is a terminator, `eco.papCreate`, `eco.papExtend`, `eco.call` or `func.call`.
///
/// The answer has no effect on the groups: `processBlock` ends a group at every op that `isMayAllocOp` rejects, and
/// these are among them.
static bool isGroupBarrier(Operation *op) {
    if (op->hasTrait<OpTrait::IsTerminator>())
        return true;
    if (isa<eco::PapCreateOp>(op) || isa<eco::PapExtendOp>(op))
        return true;
    if (isa<eco::CallOp>(op))
        return true;
    if (isa<func::CallOp>(op))
        return true;
    return false;
}

//===----------------------------------------------------------------------===//
// The merge census
//===----------------------------------------------------------------------===//

/// Returns whether the merge census is on, which it is when `ECO_GCPREPARE_CENSUS` is set to any value, even `0`. The
/// environment is read once per process.
static bool censusEnabled() {
    static const bool on = ::getenv("ECO_GCPREPARE_CENSUS") != nullptr;
    return on;
}

/// Returns whether a group whose members could all be allocated inline is to be split into groups of one. True unless
/// `ECO_GCPREPARE_SPLIT_INLINE_GROUPS` is exactly `0`. The environment is read once per process.
///
/// A group is lowered to a call for the region, `eco_gc_alloc_region_fast`, followed by `eco_gc_alloc_region_slow` if
/// that returns null, a call of an `eco_init_*_at` function for each member, and a call to store each field of a record
/// or custom. An op allocated inline takes its memory by advancing the nursery's allocation pointer, stores its fields
/// directly, and calls the runtime for memory only when that fails. The split is therefore made only if
/// `eco::detail::inlineAllocEnabled()` is true as well, which `processBlock` tests.
static bool splitInlineGroupsEnabled() {
    static const bool on = [] {
        const char *e = ::getenv("ECO_GCPREPARE_SPLIT_INLINE_GROUPS");
        return !(e && e[0] == '0' && e[1] == '\0');
    }();
    return on;
}

/// Returns whether `op`, a member of a group of two or more, would be allocated inline if it were lowered by itself
/// while `eco::detail::inlineAllocEnabled()` is true. That holds for a list cell, a tuple, and a record or custom of at
/// most 4096 bytes. It does not hold for an `eco.allocate_string`, which is lowered to a call of a runtime function.
///
/// The answer must agree with the patterns in EcoToLLVMHeap.cpp that lower these ops outside a group.
static bool hasInlineSingletonLowering(Operation *op) {
    if (isa<eco::ListConstructOp>(op) || isa<eco::Tuple2ConstructOp>(op) ||
        isa<eco::Tuple3ConstructOp>(op))
        return true;
    if (isa<eco::RecordConstructOp>(op) || isa<eco::CustomConstructOp>(op))
        return getFixedAllocSizeForGrouping(op) <= 4096;
    return false;
}

namespace {
/// The counts of the merge census, added up over every run of the pass in the process.
///
/// The census has its own notion of a run: allocations that `hasFixedAllocSize` accepts, with no other op between them
/// and, if there are two or more, a total size below `GroupLargeObjectThreshold`. Unlike a group, a run may hold a
/// member that uses another member's result, so one run can cover several groups. `groupableAllocs` counts the
/// allocations, and `runs2plus` and `runObjects` count the runs of two or more and their members.
///
/// A window is the ops between the end of a run and the next such allocation in the block, if there are any and none of
/// them satisfies `isHardMotionBarrier`. `windows` counts them. `winLeafOnly` counts those with a call, which can only
/// be a call marked `eco.callee_gc_leaf`, and `winNoCall` those without. `winHardBarrier` stays 0, because a hard
/// barrier ends the run and no window is counted. Each window is counted once more by what would happen to the
/// allocation after it if it were moved up to the run:
///
/// - `blockedDeps`: it uses a result of the window or of the run.
/// - `blockedSize`: it does not, but it would bring the run to `GroupLargeObjectThreshold` or more.
/// - `mergeableLeaf`, `mergeableFree`: it could join. The window contains a call, or does not.
///
/// The last four members count groups of two or more, not runs: those split into groups of one and those kept, with
/// their members. They count only while both splitting and inline allocation are on.
struct MergeCensus {
    uint64_t blocks = 0, groupableAllocs = 0, runs2plus = 0, runObjects = 0;
    uint64_t windows = 0, winNoCall = 0, winLeafOnly = 0, winHardBarrier = 0;
    uint64_t mergeableFree = 0, mergeableLeaf = 0;
    uint64_t blockedDeps = 0, blockedSize = 0;
    uint64_t splitGroups = 0, splitObjects = 0, keptGroups = 0, keptObjects = 0;
};
} // namespace

/// The census counts since the process started. The pass never resets them, so each run of it prints cumulative totals.
///
/// They have no lock. With the census on, `runOnOperation` handles all functions on one thread, and no other thread may
/// run the pass at the same time.
static MergeCensus gCensus;

/// Returns whether the census takes `op` as one that no allocation could be moved above: a terminator, an op with
/// regions, `eco.papCreate`, `eco.papExtend`, `eco.papCreateGroup`, a `func.call`, or an `eco.call` without
/// `eco.callee_gc_leaf`, the attribute that says that the callee cannot run a collection.
///
/// Other ops that may run a collection, such as `eco.box`, are not in the list.
static bool isHardMotionBarrier(Operation *op) {
    if (op->hasTrait<OpTrait::IsTerminator>())
        return true;
    // An op's regions may hold anything, so the census takes every op with regions as a barrier.
    if (op->getNumRegions() > 0)
        return true;
    if (isa<eco::PapCreateOp>(op) || isa<eco::PapExtendOp>(op) ||
        isa<eco::PapCreateGroupOp>(op))
        return true;
    if (auto callOp = dyn_cast<eco::CallOp>(op)) {
        if (op->hasAttr("eco.callee_gc_leaf"))
            return false;
        auto musttail = callOp.getMusttail();
        if (musttail && *musttail)
            return true;
        return true;
    }
    if (isa<func::CallOp>(op))
        return true;
    return false;
}

/// Returns whether `op` is an `eco.call` or a `func.call`.
static bool isAnyCall(Operation *op) {
    return isa<eco::CallOp>(op) || isa<func::CallOp>(op);
}

//===----------------------------------------------------------------------===//
// EcoGCPreparePass
//===----------------------------------------------------------------------===//

/// The pass behind `eco::createEcoGCPreparePass`. It handles each `func.func` with a body that is directly in the
/// module.
struct EcoGCPreparePass
    : public PassWrapper<EcoGCPreparePass, OperationPass<ModuleOp>> {

    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(EcoGCPreparePass)

    StringRef getArgument() const override { return "eco-gc-prepare"; }
    StringRef getDescription() const override {
        return "Group adjacent allocations and strip call purity attributes";
    }

    /// Prints the census totals to stderr at the end, if the census is on.
    void runOnOperation() override {
        ModuleOp module = getOperation();

        // Handling a function changes only the attributes of its own ops, so functions can be handled in parallel. The
        // census also writes gCensus, which has no lock, so with it on they are handled on one thread.
        SmallVector<func::FuncOp> funcs;
        for (func::FuncOp f : module.getOps<func::FuncOp>())
            if (!f.isExternal())
                funcs.push_back(f);
        if (censusEnabled() || !getContext().isMultithreadingEnabled()) {
            for (func::FuncOp f : funcs)
                processFunction(f);
        } else {
            eco::forEachChunk(&getContext(), funcs.size(),
                              [&](size_t lo, size_t hi) {
                                  for (size_t i = lo; i < hi; ++i)
                                      processFunction(funcs[i]);
                              });
        }

        if (censusEnabled()) {
            llvm::errs() << "[gcprepare-census] blocks=" << gCensus.blocks
                         << " groupable=" << gCensus.groupableAllocs
                         << " runs>=2=" << gCensus.runs2plus
                         << " runObjects=" << gCensus.runObjects << "\n";
            llvm::errs() << "[gcprepare-census] windows=" << gCensus.windows
                         << " noCall=" << gCensus.winNoCall
                         << " leafOnly=" << gCensus.winLeafOnly
                         << " hardBarrier=" << gCensus.winHardBarrier
                         << " mergeableFree=" << gCensus.mergeableFree
                         << " mergeableLeaf=" << gCensus.mergeableLeaf
                         << " blockedDeps=" << gCensus.blockedDeps
                         << " blockedSize=" << gCensus.blockedSize << "\n";
            llvm::errs() << "[gcprepare-census] splitGroups=" << gCensus.splitGroups
                         << " splitObjects=" << gCensus.splitObjects
                         << " keptGroups=" << gCensus.keptGroups
                         << " keptObjects=" << gCensus.keptObjects << "\n";
        }
    }

private:
    /// Calls `processBlock` for every block of `func`, including those nested in the regions of its ops. Does nothing
    /// for a declaration.
    void processFunction(func::FuncOp func) {
        if (func.isExternal()) return;

        LLVM_DEBUG(llvm::dbgs() << "EcoGCPrepare: processing function "
                                << func.getName() << "\n");

        func.walk([&](Block *block) {
            processBlock(*block);
        });
    }

    /// Adds the counts for the runs and windows of `block` to `gCensus`, as `MergeCensus` defines them. `apply` is
    /// ignored.
    void scanBlockForMerges(Block &block, bool apply) {
        (void)apply;
        ++gCensus.blocks;

        Operation *prevAlloc = nullptr;         // last member of the current run
        int64_t runSize = 0;
        unsigned runMembers = 0;
        SmallVector<Operation *, 8> window;     // ops since prevAlloc
        llvm::SmallPtrSet<Operation *, 8> runSet;

        // Counts the current run if it has two or more members, and empties it.
        auto closeRun = [&]() {
            if (runMembers >= 2) {
                ++gCensus.runs2plus;
                gCensus.runObjects += runMembers;
            }
            runMembers = 0;
            runSize = 0;
            runSet.clear();
        };

        for (auto &op : block) {
            if (isMayAllocOp(&op) && hasFixedAllocSize(&op)) {
                ++gCensus.groupableAllocs;
                int64_t opSize = getFixedAllocSizeForGrouping(&op);

                if (prevAlloc && window.empty()) {
                    if (runSize + opSize >= GroupLargeObjectThreshold) {
                        closeRun();
                        runMembers = 1;
                        runSize = opSize;
                    } else {
                        if (runMembers == 0) runMembers = 1;
                        ++runMembers;
                        runSize += opSize;
                    }
                    runSet.insert(&op);
                    prevAlloc = &op;
                    continue;
                }

                if (prevAlloc) {
                    ++gCensus.windows;
                    bool anyCall = false, hardBarrier = false;
                    for (Operation *w : window) {
                        if (isAnyCall(w)) anyCall = true;
                        if (isHardMotionBarrier(w)) hardBarrier = true;
                    }
                    if (hardBarrier)
                        ++gCensus.winHardBarrier;
                    else if (anyCall)
                        ++gCensus.winLeafOnly;
                    else
                        ++gCensus.winNoCall;

                    if (!hardBarrier) {
                        // Only direct operands are looked at. An allocation has no regions that could use a result.
                        bool dep = false;
                        llvm::SmallPtrSet<Operation *, 8> windowSet(window.begin(),
                                                                    window.end());
                        for (Value v : op.getOperands()) {
                            Operation *defOp = v.getDefiningOp();
                            if (defOp && (windowSet.contains(defOp) ||
                                          runSet.contains(defOp))) {
                                dep = true;
                                break;
                            }
                        }
                        if (dep)
                            ++gCensus.blockedDeps;
                        else if (runSize + opSize >= GroupLargeObjectThreshold)
                            ++gCensus.blockedSize;
                        else if (anyCall)
                            ++gCensus.mergeableLeaf;
                        else
                            ++gCensus.mergeableFree;
                    }
                }

                // Nothing is moved, so this allocation starts a new run even if it could have joined the last one.
                closeRun();
                runMembers = 1;
                runSize = opSize;
                runSet.insert(&op);
                prevAlloc = &op;
                window.clear();
                continue;
            }

            if (prevAlloc)
                window.push_back(&op);
            if (isHardMotionBarrier(&op)) {
                closeRun();
                prevAlloc = nullptr;
                window.clear();
            }
        }
        closeRun();
    }

    /// Forms the allocation groups of `block` and marks them, then removes `eco.cse_safe` from each `eco.call` directly
    /// in `block`. Ops in blocks nested in `block` are not touched. With the census on, it also adds the block's counts
    /// to `gCensus`.
    void processBlock(Block &block) {
        if (censusEnabled())
            scanBlockForMerges(block, /*apply=*/false);

        SmallVector<SmallVector<Operation*, 4>> groups;
        SmallVector<Operation*, 4> currentGroup;
        llvm::SmallPtrSet<Operation *, 8> currentGroupSet;
        int64_t runningSize = 0;

        // Returns whether `op` has the result of a member of currentGroup as an operand.
        auto consumesGroupMemberResult = [&](Operation *op) {
            if (currentGroup.empty()) return false;
            for (Value v : op->getOperands()) {
                Operation *defOp = v.getDefiningOp();
                if (defOp && currentGroupSet.contains(defOp))
                    return true;
            }
            return false;
        };

        // Ends the current group, if it has members. currentGroupSet and runningSize always describe currentGroup.
        auto flushGroup = [&]() {
            if (currentGroup.empty()) return;
            groups.push_back(std::move(currentGroup));
            currentGroup.clear();
            currentGroupSet.clear();
            runningSize = 0;
        };

        for (auto &op : block) {
            if (isMayAllocOp(&op)) {
                if (!hasFixedAllocSize(&op)) {
                    flushGroup();
                    groups.push_back(SmallVector<Operation*, 4>{&op});
                    continue;
                }
                int64_t opSize = getFixedAllocSizeForGrouping(&op);
                bool wouldDependOnGroupMember = consumesGroupMemberResult(&op);
                if (runningSize + opSize >= GroupLargeObjectThreshold ||
                    wouldDependOnGroupMember) {
                    flushGroup();
                }
                currentGroup.push_back(&op);
                currentGroupSet.insert(&op);
                runningSize += opSize;
            } else {
                flushGroup();
                if (isGroupBarrier(&op)) {
                    // Nothing to do: flushGroup has already ended the group.
                }
            }
        }
        flushGroup();

        // A group with a member that would not be allocated inline is kept whole.
        if (splitInlineGroupsEnabled() && eco::detail::inlineAllocEnabled()) {
            SmallVector<SmallVector<Operation *, 4>> rebuilt;
            rebuilt.reserve(groups.size());
            for (auto &group : groups) {
                if (group.size() < 2) {
                    rebuilt.push_back(std::move(group));
                    continue;
                }
                bool allInline = llvm::all_of(group, hasInlineSingletonLowering);
                if (censusEnabled()) {
                    if (allInline) {
                        ++gCensus.splitGroups;
                        gCensus.splitObjects += group.size();
                    } else {
                        ++gCensus.keptGroups;
                        gCensus.keptObjects += group.size();
                    }
                }
                if (!allInline) {
                    rebuilt.push_back(std::move(group));
                    continue;
                }
                for (Operation *member : group)
                    rebuilt.push_back(SmallVector<Operation *, 4>{member});
            }
            groups = std::move(rebuilt);
        }

        auto *ctx = block.getParentOp()->getContext();
        for (auto &group : groups) {
            if (group.empty()) continue;

            LLVM_DEBUG({
                llvm::dbgs() << "EcoGCPrepare: alloc group leader "
                             << group.front()->getName()
                             << " at " << group.front()->getLoc()
                             << " — " << group.size() << " members\n";
            });

            group.front()->setAttr("eco.gc_group_size",
                IntegerAttr::get(IntegerType::get(ctx, 64), group.size()));
            for (size_t i = 1; i < group.size(); i++) {
                group[i]->setAttr("eco.gc_group_member",
                    BoolAttr::get(ctx, true));
            }
        }

        // Without the attribute, CallOp::getEffects reports a read and a write for the call.
        for (auto &op : block) {
            if (isa<eco::CallOp>(&op))
                op.removeAttr(eco::kCseSafeAttrName);
        }
    }
};

} // namespace

//===----------------------------------------------------------------------===//
// Pass Creation
//===----------------------------------------------------------------------===//

std::unique_ptr<Pass> eco::createEcoGCPreparePass() {
    return std::make_unique<EcoGCPreparePass>();
}
