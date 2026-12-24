//===- EcoSplit.cpp - Partition in MLIR, translate and lower in parallel --===//
//
// One case has to agree with the partition-worker mode of `runEcoBackend`. Consider a `$cap` function that other
// partitions import and whose address is never taken, so that it is used only by direct calls of its own type. Such a
// function is exported *late*: its owner exports it only if it survives the prepass that inlines `$cap` functions, so
// that a body inlined everywhere can be deleted. The prepass of each partition decides for itself whether to mark the
// function for inlining. The copies start from the same body, so the decisions are expected to agree, but nothing
// checks that they do. If the owner deleted the function, `lowerMlirSplit` returns an error when a copy that an
// importer marked still has its body after the prepass. A copy that was not marked is not reported, and a call left
// to it could be an undefined reference at link time. A `$cap` function judged too big to import is not late, because
// the other partitions declare it and need the owner's body. At level `None` nothing is imported, and a `$cap`
// function that other partitions declare and whose address is never taken is late all the same, which is harmless
// because no prepass runs there to delete it.
//
// A definition that a partition owns is moved, not cloned. The partitions are first built in
// parallel without the definitions they own, while the source is only read, and the copies and
// declarations are made from it. The moves come after, on one thread, since they unlink operations
// from the single block of the source module.
//
//===----------------------------------------------------------------------===//
#include "EcoSplit.h"
#include "EcoByteCodec.h"
#include "dialect/EcoDialect.h"
#include "LoweringStats.h"

#include "Passes/EcoCapHoistCore.h"
#include "Passes/EcoSymbolGraph.h"
#include "Passes/EcoParallel.h"

#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/IR/Builders.h"
#include "mlir/IR/SymbolTable.h"
#include "mlir/IR/Threading.h"
#include "mlir/Interfaces/SideEffectInterfaces.h"
#include "mlir/Target/LLVMIR/Dialect/Builtin/BuiltinToLLVMIRTranslation.h"
#include "mlir/Target/LLVMIR/Dialect/LLVMIR/LLVMToLLVMIRTranslation.h"
#include "mlir/Target/LLVMIR/Export.h"
#include "mlir/Target/LLVMIR/LLVMTranslationInterface.h"
#include "mlir/Target/LLVMIR/ModuleTranslation.h"

#include "llvm/ADT/Sequence.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Module.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/xxhash.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Target/TargetMachine.h"

#include <algorithm>
#include <atomic>
#include <fstream>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <chrono>
#include <cstdlib>
#include <queue>
#include <string>
#include <thread>
#include <vector>

using namespace mlir;

namespace eco {

namespace {

/// Returns whether environment variable `n` is exactly `0`.
bool envZero(const char *n) {
    const char *e = ::getenv(n);
    return e && e[0] == '0' && e[1] == '\0';
}
/// Returns whether environment variable `n` is set, not empty and not `0`.
bool envOn(const char *n) {
    const char *e = ::getenv(n);
    return e && *e && !(e[0] == '0' && e[1] == '\0');
}

/// Returns the limit on instructions that the backend's prepass sets for the `$cap` functions it
/// inlines, from `ECO_CAP_INLINE_MAX_INSTS`, or 64 by default. At 0 the import rules copy no `$cap`
/// function, and the prepass inlines none. When `ECO_CAP_INLINE_LIST` is set, the prepass goes by
/// that list and not by this limit. `runCapInlinePrepass` in EcoBackend.cpp reads the variable for
/// itself, and the two must change together.
unsigned capInlineMaxInsts() {
    if (const char *e = ::getenv("ECO_CAP_INLINE_MAX_INSTS"))
        return (unsigned)strtoul(e, nullptr, 10);
    return 64;
}

/// Returns the highest cost of a leaf import copy, from `ECO_SPLIT_IMPORT_LEAF_MAX_OPS`, or 128 by
/// default; 0 turns these copies off. The variable is read once.
unsigned importLeafMaxOps() {
    static const unsigned k = [] {
        if (const char *e = ::getenv("ECO_SPLIT_IMPORT_LEAF_MAX_OPS"))
            return (unsigned)strtoul(e, nullptr, 10);
        return 128u;
    }();
    return k;
}

/// Returns the inline threshold to stamp on solo callees, from `ECO_SPLIT_SOLO_INLINE_THRESHOLD`,
/// or 15225 by default; 0 turns the stamp off. The variable is read once.
unsigned soloInlineThreshold() {
    static const unsigned t = [] {
        if (const char *e = ::getenv("ECO_SPLIT_SOLO_INLINE_THRESHOLD"))
            return (unsigned)strtoul(e, nullptr, 10);
        return 15225u;
    }();
    return t;
}

/// Appends the entry `[key, value]` to `op`'s `passthrough` attribute, creating it if there is
/// none.
void addPassthroughValue(Operation *op, StringRef key, StringRef value) {
    Builder b(op->getContext());
    SmallVector<Attribute> pt;
    if (auto a = op->getAttrOfType<ArrayAttr>("passthrough"))
        pt.append(a.begin(), a.end());
    pt.push_back(b.getArrayAttr({b.getStringAttr(key), b.getStringAttr(value)}));
    op->setAttr("passthrough", b.getArrayAttr(pt));
}

/// Returns whether `op`'s `passthrough` attribute has the valueless entry `gc-leaf-function`.
bool isGcLeafOp(Operation *op) {
    if (auto pt = op->getAttrOfType<ArrayAttr>("passthrough"))
        for (Attribute a : pt)
            if (auto s = dyn_cast<StringAttr>(a);
                s && s.getValue() == "gc-leaf-function")
                return true;
    return false;
}

/// Returns the `eco-cap-*` entries of `op`'s `passthrough` attribute as one sorted string, so that
/// the facts of two operations can be compared for equality.
std::string capFacts(Operation *op) {
    std::vector<std::string> facts;
    if (auto pt = op->getAttrOfType<ArrayAttr>("passthrough"))
        for (Attribute a : pt) {
            if (auto s = dyn_cast<StringAttr>(a)) {
                if (s.getValue().starts_with("eco-cap-"))
                    facts.push_back(s.getValue().str());
            } else if (auto kv = dyn_cast<ArrayAttr>(a)) {
                if (kv.size() == 2)
                    if (auto k = dyn_cast<StringAttr>(kv[0]))
                        if (k.getValue().starts_with("eco-cap-"))
                            if (auto v = dyn_cast<StringAttr>(kv[1]))
                                facts.push_back(k.getValue().str() + "=" +
                                                v.getValue().str());
            }
        }
    std::sort(facts.begin(), facts.end());
    std::string out;
    for (auto &f : facts)
        out += f + ";";
    return out;
}

/// Removes every valueless entry `key` from `op`'s `passthrough` attribute.
void dropPassthrough(Operation *op, StringRef key) {
    auto pt = op->getAttrOfType<ArrayAttr>("passthrough");
    if (!pt)
        return;
    SmallVector<Attribute> keep;
    for (Attribute a : pt)
        if (!(isa<StringAttr>(a) && cast<StringAttr>(a).getValue() == key))
            keep.push_back(a);
    op->setAttr("passthrough", ArrayAttr::get(op->getContext(), keep));
}

/// The clock that the split's timings use.
using Clock = std::chrono::steady_clock;
/// Returns how many partition workers may run at once, from `ECO_SPLIT_MAX_WORKERS`, or one per
/// core by default; 0 means no limit.
///
/// A running worker holds the LLVM module of its partition. There can be more partitions than
/// cores, so the default bounds the memory in use while still allowing one worker per core.
unsigned maxConcurrentWorkers() {
    if (const char *e = ::getenv("ECO_SPLIT_MAX_WORKERS"))
        return (unsigned)strtoul(e, nullptr, 10);
    return std::max(1u, std::thread::hardware_concurrency());
}

/// A gate that admits partition workers in the order of their indices, at most a given number at a
/// time.
///
/// Every worker from 0 up must call `enter` once, with its own index, and `leave` when it is done.
/// A worker that never enters blocks those after it. Workers start in partition order because the
/// assignment of owners deals the functions that it counts as costliest to partitions 0, 1, 2 and
/// so on, and those are best started first. The calls may come from different threads.
class WorkerGate {
public:
    /// Creates a gate for `limit` workers at a time. With 0 it admits every worker at once, in any
    /// order.
    explicit WorkerGate(unsigned limit) : limit(limit) {}
    /// Blocks until it is partition `i`'s turn and fewer than the limit are inside.
    void enter(unsigned i) {
        if (!limit)
            return;
        std::unique_lock<std::mutex> l(m);
        cv.wait(l, [&] { return next == i && running < limit; });
        ++next;
        ++running;
        cv.notify_all();
    }
    /// Gives up the place taken by `enter`.
    void leave() {
        if (!limit)
            return;
        std::lock_guard<std::mutex> l(m);
        --running;
        cv.notify_all();
    }

private:
    const unsigned limit;
    /// Guards `next` and `running`.
    std::mutex m;
    std::condition_variable cv;
    /// The index of the worker to admit next, and the number now inside.
    unsigned next = 0, running = 0;
};

/// The name of the operation that stands for a plain direct call to a function that is only
/// declared, a *compact call*.
///
/// An `llvm.call` has storage for every optional attribute of a call, used or not, and a program
/// can hold a great many plain calls to markers and runtime functions. Replacing each by an
/// unregistered operation with just its operands, its results and a `callee` attribute saves that
/// memory. Translation to LLVM IR turns it back into the same call.
constexpr llvm::StringLiteral kCompactCall = "eco.mcall";

/// Returns whether `c` is a direct call with nothing but default properties and no discardable
/// attributes, so that `IRBuilder::CreateCall` with the callee and the operands translates it
/// exactly.
bool isPlainCall(LLVM::CallOp c) {
    if (!c.getCalleeAttr() || !c->getDiscardableAttrDictionary().empty() ||
        !c.getOpBundleOperands().empty() || c.getOpBundleTags())
        return false;
    NamedAttrList inherent;
    c->getName().populateInherentAttrs(c, inherent);
    for (NamedAttribute na : inherent) {
        StringRef k = na.getName().getValue();
        if (k == "callee" || k == "operandSegmentSizes")
            continue;
        if (k == "op_bundle_sizes")
            if (auto a = dyn_cast<DenseI32ArrayAttr>(na.getValue());
                a && a.empty())
                continue;
        if (k == "CConv" && c.getCConv() == LLVM::cconv::CConv::C)
            continue;
        if (k == "TailCallKind" &&
            c.getTailCallKind() == LLVM::tailcallkind::TailCallKind::None)
            continue;
        if (k == "fastmathFlags" &&
            c.getFastmathFlags() == LLVM::FastmathFlags::none)
            continue;
        return false;
    }
    return true;
}

/// Replaces every plain call (`isPlainCall`) to a function that `module` only declares with a
/// compact call. Calls to defined functions stay as they are, because the symbol graph sees a call
/// only in an `llvm.call` and takes the callee of a compact call for a function whose address is
/// taken. The functions are changed in parallel.
void compactCalls(ModuleOp module) {
    MLIRContext *ctx = module.getContext();
    llvm::DenseSet<StringAttr> decls;
    std::vector<LLVM::LLVMFuncOp> defs;
    for (auto f : module.getOps<LLVM::LLVMFuncOp>()) {
        if (f.isExternal())
            decls.insert(f.getSymNameAttr());
        else
            defs.push_back(f);
    }
    OperationName name(kCompactCall, ctx);
    StringAttr calleeKey = StringAttr::get(ctx, "callee");
    eco::forEachChunk(ctx, defs.size(), [&](size_t lo, size_t hi) {
        std::vector<LLVM::CallOp> calls;
        for (size_t k = lo; k < hi; ++k) {
            calls.clear();
            defs[k].walk([&](LLVM::CallOp c) {
                if (c.getCalleeAttr() &&
                    decls.contains(c.getCalleeAttr().getAttr()) &&
                    isPlainCall(c))
                    calls.push_back(c);
            });
            for (LLVM::CallOp c : calls) {
                OperationState st(c.getLoc(), name);
                st.addOperands(c->getOperands());
                st.addTypes(c->getResultTypes());
                st.addAttribute(calleeKey, c.getCalleeAttr());
                OpBuilder b(c);
                Operation *n = b.create(st);
                c->replaceAllUsesWith(n->getResults());
                c->erase();
            }
        }
    });
}

/// The translation of compact calls to LLVM IR, an interface to be attached to the `eco` dialect.
struct CompactCallTranslation : public LLVMTranslationDialectInterface {
    using LLVMTranslationDialectInterface::LLVMTranslationDialectInterface;

    /// Fails without a message for any operation but a compact call, and with one if the callee is
    /// not in the module.
    LogicalResult
    convertOperation(Operation *op, llvm::IRBuilderBase &builder,
                     LLVM::ModuleTranslation &mt) const final {
        if (op->getName().getStringRef() != kCompactCall)
            return failure();
        auto callee = op->getAttrOfType<FlatSymbolRefAttr>("callee");
        llvm::Function *fn = callee ? mt.lookupFunction(callee.getValue())
                                    : nullptr;
        if (!fn)
            return op->emitError("eco.mcall: no function ") << callee;
        SmallVector<llvm::Value *> args = mt.lookupValues(op->getOperands());
        llvm::CallInst *call = builder.CreateCall(fn, args);
        if (op->getNumResults() == 1)
            mt.mapValue(op->getResult(0), call);
        return success();
    }
};

/// Returns the seconds elapsed since `t`.
double secs(Clock::time_point t) {
    return std::chrono::duration<double>(Clock::now() - t).count();
}

} // namespace

// The members have the values that `computeSplitFacts` gives them, or `decodeSplitFactsUnbound` and
// then `bindSplitFacts`. A "per node" array has one entry for each node of `g`.
struct SplitFacts {
    ~SplitFacts();
    /// The source module; null while the facts are unbound.
    ModuleOp src;
    /// The context in which the names are interned. Set in unbound facts too, not owned, and must
    /// outlive them.
    MLIRContext *ctx = nullptr;
    symgraph::Graph g;
    /// The number of nodes in `g`.
    size_t n = 0;
    /// The defined functions, in module order.
    std::vector<uint32_t> defFns;
    /// Per node, the cost of a defined function; 0 for any other node.
    std::vector<uint64_t> cost;
    /// The settings, as in `SplitFactsParams`.
    bool imports = false;
    unsigned leafMaxOps = 0, soloThreshold = 0;
    /// Per node, whether it is a solo callee, whether it is a `$cap` function judged too big to
    /// import, and whether its address is taken.
    std::vector<char> solo, capTooBig, addressTaken;
    /// Whether any symbol refers to `eco_enable_list_chunks`, which says that the program may build
    /// chunked lists. Each piece then gets the module flag `eco-list-chunks`, since it may not hold
    /// that reference itself.
    bool listChunks = false;
    /// The source's top-level operations that are not symbols; empty while the facts are unbound.
    std::vector<Operation *> nonSymbol;
    /// For decoded facts, the number of operations that `bindSplitFacts` must find for `nonSymbol`;
    /// 0 for computed ones.
    uint32_t unboundNonSymbol = 0;
    /// When the computing or decoding of these facts began, for the statistics.
    Clock::time_point started;

    /// Returns whether node `i` is a defined `$cap` function.
    bool isCap(uint32_t i) const {
        return g.nodes[i].isFunc && g.nodes[i].isDef &&
               g.nodes[i].name.getValue().ends_with("$cap");
    }
    /// Returns whether node `i` is a candidate for a leaf import copy: a defined function stamped
    /// `gc-leaf-function` that is cheap enough and is not a `$cap`. The facts must be bound.
    bool isSmallLeaf(uint32_t i) const {
        return leafMaxOps > 0 && g.nodes[i].isFunc && g.nodes[i].isDef &&
               !isCap(i) && cost[i] <= leafMaxOps && isGcLeafOp(g.nodes[i].op);
    }
    /// Returns whether a piece that calls node `i` directly, and does not own it, gets an import
    /// copy of it. The facts must be bound.
    bool importCandidate(uint32_t i) const {
        return (imports && isCap(i) && !capTooBig[i]) || isSmallLeaf(i);
    }
};

namespace {

/// Computes the facts for `buildSplitFacts`, whose parameters these are. Returns null if `cancel`
/// was found set.
std::unique_ptr<SplitFacts> computeSplitFacts(ModuleOp src, bool imports,
                                              unsigned leafMaxOps,
                                              unsigned soloThreshold,
                                              const std::atomic<bool> *cancel = nullptr,
                                              bool serial = false) {
    auto cancelled = [cancel] {
        return cancel && cancel->load(std::memory_order_relaxed);
    };
    auto F = std::make_unique<SplitFacts>();
    F->started = Clock::now();
    F->src = src;
    F->ctx = src.getContext();
    F->imports = imports;
    F->leafMaxOps = leafMaxOps;
    F->soloThreshold = soloThreshold;
    MLIRContext *ctx = src.getContext();
    F->g = symgraph::build(src, /*keepUnusedAddressOf=*/true, serial, cancel);
    if (cancelled())
        return nullptr;
    symgraph::Graph &g = F->g;
    const size_t n = F->n = g.nodes.size();

    std::vector<uint32_t> &defFns = F->defFns;
    for (uint32_t i = 0; i < n; ++i)
        if (g.nodes[i].isFunc && g.nodes[i].isDef)
            defFns.push_back(i);
    std::vector<uint64_t> &cost = F->cost;
    cost.assign(n, 0);
    eco::forEachChunk(ctx, defFns.size(), [&](size_t lo, size_t hi) {
        for (size_t k = lo; k < hi; ++k) {
            if (cancelled())
                return;
            uint32_t i = defFns[k];
            uint64_t c = 1;
            g.nodes[i].op->walk([&](Operation *) { ++c; });
            cost[i] = c;
        }
    }, 16, serial);
    if (cancelled())
        return nullptr;

    // Solo callees. `bad` marks a node that is referred to in any way but by `Call` edges from one
    // other defined function.
    std::vector<char> &solo = F->solo;
    solo.assign(n, 0);
    if (soloThreshold > 0) {
        std::vector<int> caller(n, -1);
        std::vector<char> bad(n, 0);
        for (uint32_t t : g.extraRoots)
            bad[t] = 1;
        for (uint32_t i = 0; i < n; ++i)
            for (uint32_t e = g.outBegin[i]; e < g.outBegin[i + 1]; ++e) {
                uint32_t t = g.outTarget[e];
                if (symgraph::takesAddress(g.outKind[e]) || t == i ||
                    caller[t] >= 0 || !g.nodes[i].isFunc ||
                    !g.nodes[i].isDef)
                    bad[t] = 1;
                else
                    caller[t] = (int)i;
            }
        std::vector<uint32_t> cand;
        for (uint32_t t = 0; t < n; ++t)
            if (!bad[t] && caller[t] >= 0 && g.nodes[t].isFunc &&
                g.nodes[t].isDef && isGcLeafOp(g.nodes[t].op) &&
                g.nodes[t].name.getValue() != "main")
                cand.push_back(t);
        // That one function may still call it from several places.
        eco::forEachChunk(ctx, cand.size(), [&](size_t lo, size_t hi) {
            for (size_t k = lo; k < hi; ++k) {
                if (cancelled())
                    return;
                uint32_t t = cand[k];
                unsigned sites = 0;
                g.nodes[caller[t]].op->walk([&](LLVM::CallOp c) {
                    if (auto cal = c.getCalleeAttr())
                        if (cal.getAttr() == g.nodes[t].name)
                            ++sites;
                });
                solo[t] = sites == 1;
            }
        }, 16, serial);
        if (cancelled())
            return nullptr;
    }

    // `$cap` bodies estimated to have more instructions than the backend's prepass inlines. They
    // are not imported, because the prepass is then taken to leave the copy, and the backend keeps
    // such a copy after the prepass only if it is stamped `gc-leaf-function`. Operations expected
    // to fold into constants while translating are not counted.
    std::vector<char> &capTooBig = F->capTooBig;
    capTooBig.assign(n, 0);
    if (imports && !envZero("ECO_SPLIT_SKIP_BIG_CAP")) {
        const uint64_t limit = capInlineMaxInsts();
        std::vector<uint32_t> caps;
        for (uint32_t i : defFns)
            if (F->isCap(i) && cost[i] > limit)
                caps.push_back(i);
        eco::forEachChunk(ctx, caps.size(), [&](size_t lo, size_t hi) {
            for (size_t k = lo; k < hi; ++k) {
                if (cancelled())
                    return;
                uint32_t i = caps[k];
                llvm::DenseMap<Operation *, bool> folds;
                std::function<bool(Operation *)> foldable =
                    [&](Operation *op) -> bool {
                    if (op->hasTrait<OpTrait::ConstantLike>() ||
                        isa<LLVM::AddressOfOp, LLVM::UndefOp, LLVM::PoisonOp,
                            LLVM::ZeroOp>(op))
                        return true;
                    if (op->getNumRegions() || op->getNumResults() == 0 ||
                        isa<LLVM::CallOp, LLVM::CallIntrinsicOp>(op) ||
                        !isMemoryEffectFree(op))
                        return false;
                    auto it = folds.find(op);
                    if (it != folds.end())
                        return it->second;
                    folds[op] = false; // Ends the recursion if operands form a cycle.
                    bool f = true;
                    for (Value v : op->getOperands()) {
                        Operation *d = v.getDefiningOp();
                        if (!d || !foldable(d)) {
                            f = false;
                            break;
                        }
                    }
                    return folds[op] = f;
                };
                uint64_t insts = 0;
                g.nodes[i].op->walk([&](Operation *op) {
                    if (isa<LLVM::LLVMFuncOp>(op) ||
                        op->getName().getStringRef().starts_with("llvm.intr.dbg"))
                        return;
                    if (!foldable(op))
                        ++insts;
                });
                capTooBig[i] = insts > limit;
            }
        }, 16, serial);
        if (cancelled())
            return nullptr;
    }

    std::vector<char> &addressTaken = F->addressTaken;
    addressTaken.assign(n, 0);
    for (uint32_t i = 0; i < n; ++i)
        for (uint32_t e = g.outBegin[i]; e < g.outBegin[i + 1]; ++e)
            if (symgraph::takesAddress(g.outKind[e]))
                addressTaken[g.outTarget[e]] = 1;
    for (uint32_t t : g.extraTakes)
        addressTaken[t] = 1;

    {
        int ce = g.lookup(StringAttr::get(ctx, "eco_enable_list_chunks"));
        if (ce >= 0)
            for (uint32_t e = 0; e < g.outTarget.size() && !F->listChunks; ++e)
                if (g.outTarget[e] == (uint32_t)ce)
                    F->listChunks = true;
    }

    for (Operation &op : *src.getBody())
        if (!op.getAttrOfType<StringAttr>(SymbolTable::getSymbolAttrName()))
            F->nonSymbol.push_back(&op);
    return F;
}

/// What `buildModuleFromRoles` does with the symbols that a module owns.
enum class OwnedOps {
    Move, ///< Leaves them out and lists them in `BuiltModule::moves`.
    Clone, ///< Clones them, solo stamp included.
};

/// A module made by `buildModuleFromRoles`, with what its caller must still do.
struct BuiltModule {
    OwningOpRef<ModuleOp> mod;
    /// With `OwnedOps::Move`, the nodes still to be moved into `mod`, in order. Each comes with the
    /// operation of `mod` it goes after, which is the last one made before it, or null if it goes
    /// at the front.
    std::vector<std::pair<uint32_t, Operation *>> moves;
    /// The first function whose declaration or copy fails the fact check, or empty if none does.
    std::string factFailure;
};

/// Builds a module from `members` and stores it in `out`.
///
/// `members` lists node indices of `F.g` in the order the module is to have, each with its role:
///
/// - 1: owned, treated as `owned` says.
///
/// - 2: an import copy, which must be a function.
///
/// - 3: a declaration. A symbol that is neither a function nor a global is cloned without its
///   regions instead.
///
/// - 4: a demoted global definition, as `DataSlicePlan` defines it.
///
/// The module gets the source's attributes, apart from its name, and its module flags, with
/// `eco-list-chunks` added when `F.listChunks` is set. With `withNonSymbolOps` it also gets clones
/// of the source's other top-level operations that are not symbols. `hiddenProgramDecls` is as in
/// `UnitModuleSpec`.
///
/// `F` must be bound. It and its source are only read, so several threads may call this at once,
/// each with its own `out`, on the condition that `SplitFacts` gives in EcoSplit.h.
void buildModuleFromRoles(const SplitFacts &F,
                          llvm::ArrayRef<std::pair<uint32_t, uint8_t>> members,
                          bool withNonSymbolOps, OwnedOps owned,
                          bool hiddenProgramDecls, BuiltModule &out) {
    const symgraph::Graph &g = F.g;
    ModuleOp src = F.src;
    MLIRContext *ctx = src.getContext();
    // The fault that `ECO_SPLIT_FAULT_DROP_COVERED` injects, for tests of the fact check.
    const char *faultCovered = ::getenv("ECO_SPLIT_FAULT_DROP_COVERED");
    auto faultHits = [&](StringRef name) {
        return faultCovered &&
               (StringRef(faultCovered) == "*" || name == faultCovered);
    };
    const unsigned soloThreshold = F.soloThreshold;

    OpBuilder b(ctx);
    ModuleOp m = ModuleOp::create(src.getLoc());
    for (NamedAttribute na : src->getAttrs())
        if (na.getName() != SymbolTable::getSymbolAttrName())
            m->setAttr(na.getName(), na.getValue());
    b.setInsertionPointToEnd(m.getBody());
    Operation *last = nullptr; // The last operation made in `m`.
    for (auto [i, role] : members) {
        Operation *op = g.nodes[i].op;
        switch (role) {
        case 1:
            if (owned == OwnedOps::Move) {
                out.moves.push_back({i, last});
            } else {
                Operation *c = b.clone(*op);
                if (F.solo[i])
                    addPassthroughValue(c, "function-inline-threshold",
                                        std::to_string(soloThreshold));
                last = c;
            }
            break;
        case 2: {
            Operation *c = b.clone(*op);
            if (F.solo[i])
                addPassthroughValue(c, "function-inline-threshold",
                                    std::to_string(soloThreshold));
            cast<LLVM::LLVMFuncOp>(c).setLinkage(
                LLVM::Linkage::AvailableExternally);
            // The backend may turn the copy back into a declaration, which must then be known as a
            // function of the program, as the declarations made here are.
            if (hiddenProgramDecls)
                cast<LLVM::LLVMFuncOp>(c).setVisibility_(LLVM::Visibility::Hidden);
            if (faultHits(g.nodes[i].name.getValue()))
                dropPassthrough(c, caphoist::kAttrCovered);
            if (capFacts(c) != capFacts(op) && out.factFailure.empty())
                out.factFailure = g.nodes[i].name.getValue().str();
            last = c;
            break;
        }
        case 3: {
            const auto vis = hiddenProgramDecls && g.nodes[i].isDef
                                 ? LLVM::Visibility::Hidden
                                 : LLVM::Visibility::Default;
            Operation *d = op->cloneWithoutRegions();
            if (auto f = dyn_cast<LLVM::LLVMFuncOp>(d)) {
                f.setLinkage(LLVM::Linkage::External);
                f.setVisibility_(vis);
                if (faultHits(g.nodes[i].name.getValue()))
                    dropPassthrough(d, caphoist::kAttrCovered);
                if (capFacts(d) != capFacts(op) && out.factFailure.empty())
                    out.factFailure = g.nodes[i].name.getValue().str();
            } else if (auto gv = dyn_cast<LLVM::GlobalOp>(d)) {
                gv.removeValueAttr();
                gv.setLinkage(LLVM::Linkage::External);
                gv.setVisibility_(vis);
                // A declaration is used only for its address. A length would make this unit's
                // digest depend on the size of the definition, and an array such as
                // `__eco_type_roots` grows with every type added.
                if (hiddenProgramDecls)
                    if (auto at = dyn_cast<LLVM::LLVMArrayType>(gv.getGlobalType()))
                        gv.setGlobalType(LLVM::LLVMArrayType::get(at.getElementType(), 0));
            }
            m.getBody()->push_back(d);
            last = d;
            break;
        }
        case 4: {
            Operation *d = op->cloneWithoutRegions();
            auto gv = cast<LLVM::GlobalOp>(d);
            gv.removeValueAttr();
            gv.setLinkage(LLVM::Linkage::External);
            gv.setVisibility_(LLVM::Visibility::Hidden);
            gv.removeComdatAttr();
            if (auto at = dyn_cast<LLVM::LLVMArrayType>(gv.getGlobalType()))
                gv.setGlobalType(LLVM::LLVMArrayType::get(at.getElementType(), 0));
            m.getBody()->push_back(d);
            last = d;
            break;
        }
        default:
            break;
        }
    }
    bool sawFlags = false;
    for (Operation *op : F.nonSymbol) {
        if (auto mf = dyn_cast<LLVM::ModuleFlagsOp>(op)) {
            auto c = cast<LLVM::ModuleFlagsOp>(b.clone(*mf));
            if (F.listChunks && !sawFlags) {
                SmallVector<Attribute> flags(c.getFlags().begin(),
                                             c.getFlags().end());
                flags.push_back(LLVM::ModuleFlagAttr::get(
                    ctx, LLVM::ModFlagBehavior::Warning,
                    StringAttr::get(ctx, "eco-list-chunks"),
                    StringAttr::get(ctx, "1")));
                c.setFlagsAttr(ArrayAttr::get(ctx, flags));
            }
            sawFlags = true;
        } else if (withNonSymbolOps) {
            b.clone(*op);
        }
    }
    if (F.listChunks && !sawFlags)
        LLVM::ModuleFlagsOp::create(b,
            src.getLoc(),
            ArrayAttr::get(ctx, {LLVM::ModuleFlagAttr::get(
                                    ctx, LLVM::ModFlagBehavior::Warning,
                                    StringAttr::get(ctx, "eco-list-chunks"),
                                    StringAttr::get(ctx, "1"))}));
    out.mod = OwningOpRef<ModuleOp>(m);
}

/// The partitions of a module, with what each must export. Each vector has one entry per partition.
struct SplitPlan {
    std::vector<OwningOpRef<ModuleOp>> mods;
    /// The owned functions that another partition declares or copies, except those in
    /// `exportsLate`.
    std::vector<std::vector<std::string>> exports;
    /// The owned functions to export only if they survive the owner's prepass, as the file comment
    /// explains.
    std::vector<std::vector<std::string>> exportsLate;
};

/// Returns whether `name` is `__eco_type_<13 hex digits>_<13 hex digits>`, the name of a type
/// descriptor global, or is the name of the array of the descriptors' roots or of its count.
bool isTypeDescriptorGlobalName(llvm::StringRef name) {
    if (name == "__eco_type_roots" || name == "__eco_type_root_count")
        return true;
    if (!name.consume_front("__eco_type_") || name.size() != 27 || name[13] != '_')
        return false;
    for (size_t k = 0; k < name.size(); ++k)
        if (k != 13 && !llvm::isHexDigit(name[k]))
            return false;
    return true;
}

/// Builds `N` partitions, at least 1, of the source of `F`, by the rules in EcoSplit.h, and says
/// what each must export. The owned definitions are moved out of the source, in the source's order,
/// so afterwards the source is incomplete and `F` must not be used.
///
/// Returns an error if the fact check fails; the definitions have been moved by then. The
/// environment variable `ECO_MLIR_SPLIT_OWNERS` names a file to write the owners to, and
/// `ECO_MLIR_SPLIT_STATS`, set to anything but empty or `0`, prints a summary to stderr.
llvm::Expected<SplitPlan> buildPartitions(SplitFacts &F, unsigned N) {
    ModuleOp src = F.src;
    MLIRContext *ctx = src.getContext();
    const symgraph::Graph &g = F.g;
    const size_t n = F.n;
    const std::vector<uint32_t> &defFns = F.defFns;
    const std::vector<uint64_t> &cost = F.cost;
    const bool imports = F.imports;
    const unsigned leafMaxOps = F.leafMaxOps;

    // Owners of functions. A function above a tenth of the average load counts as at least a whole
    // partition's worth, so that its partition is given little else: the time to generate code is
    // taken to grow faster than the size of a function, and the partition would otherwise finish
    // long after the rest.
    std::vector<int> owner(n, -1);
    {
        std::vector<uint64_t> lptCost(cost);
        if (!envZero("ECO_SPLIT_SOLO_BIG") && N > 1) {
            uint64_t total = 0;
            for (uint32_t i : defFns)
                total += cost[i];
            const uint64_t avg = total / N;
            for (uint32_t i : defFns)
                if (cost[i] * 10 > avg)
                    lptCost[i] = std::max(cost[i], avg);
        }
        std::vector<uint32_t> order = defFns;
        std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
            if (lptCost[a] != lptCost[b])
                return lptCost[a] > lptCost[b];
            return g.nodes[a].name.getValue() < g.nodes[b].name.getValue();
        });
        using Load = std::pair<uint64_t, unsigned>;
        std::priority_queue<Load, std::vector<Load>, std::greater<Load>> heap;
        for (unsigned p = 0; p < N; ++p)
            heap.push({0, p});
        for (uint32_t f : order) {
            Load l = heap.top();
            heap.pop();
            owner[f] = (int)l.second;
            heap.push({l.first + lptCost[f], l.second});
        }
    }
    // Owners of globals. Type descriptors are passed over here, and so go to partition 0 below.
    for (uint32_t i = 0; i < n; ++i) {
        if (owner[i] < 0)
            continue;
        for (uint32_t e = g.outBegin[i]; e < g.outBegin[i + 1]; ++e) {
            uint32_t t = g.outTarget[e];
            if (g.nodes[t].isGlobal && g.nodes[t].isDef && owner[t] < 0 &&
                !isTypeDescriptorGlobalName(g.nodes[t].name.getValue()))
                owner[t] = owner[i];
        }
    }
    for (uint32_t i = 0; i < n; ++i)
        if (g.nodes[i].isDef && owner[i] < 0)
            owner[i] = 0;

    // Per partition and node, the role as in `buildModuleFromRoles`, or 0 if the partition does not
    // name it.
    std::vector<std::vector<uint8_t>> role(N, std::vector<uint8_t>(n, 0));
    for (uint32_t i = 0; i < n; ++i)
        if (owner[i] >= 0)
            role[owner[i]][i] = 1;

    // Import copies: everything reachable by direct calls through import candidates.
    std::vector<uint64_t> importCount(N, 0), leafImportCount(N, 0);
    if (imports || leafMaxOps > 0) {
        parallelForEach(ctx, llvm::seq<unsigned>(0, N), [&](unsigned p) {
            std::vector<uint32_t> work;
            auto visit = [&](uint32_t src) {
                for (uint32_t e = g.outBegin[src]; e < g.outBegin[src + 1];
                     ++e) {
                    uint32_t t = g.outTarget[e];
                    if ((g.outKind[e] & symgraph::Call) && role[p][t] == 0 &&
                        F.importCandidate(t)) {
                        role[p][t] = 2;
                        work.push_back(t);
                    }
                }
            };
            for (uint32_t i = 0; i < n; ++i)
                if (role[p][i] == 1)
                    visit(i);
            while (!work.empty()) {
                uint32_t t = work.back();
                work.pop_back();
                ++(F.isCap(t) ? importCount : leafImportCount)[p];
                visit(t);
            }
        });
    }

    // Declarations: what the owned definitions and the copies name and the partition does not hold.
    parallelForEach(ctx, llvm::seq<unsigned>(0, N), [&](unsigned p) {
        for (uint32_t i = 0; i < n; ++i) {
            if (role[p][i] != 1 && role[p][i] != 2)
                continue;
            for (uint32_t e = g.outBegin[i]; e < g.outBegin[i + 1]; ++e) {
                uint32_t t = g.outTarget[e];
                if (role[p][t] == 0)
                    role[p][t] = 3;
            }
        }
        if (p == 0)
            for (uint32_t t : g.extraRoots)
                if (role[0][t] == 0)
                    role[0][t] = 3;
    });

    // A function that another partition copies counts too, because an import copy is not emitted,
    // so a call to it that is not inlined needs the owner's definition.
    std::vector<std::vector<char>> exported(N);
    for (unsigned p = 0; p < N; ++p)
        exported[p].assign(n, 0);
    for (unsigned p = 0; p < N; ++p)
        for (uint32_t i = 0; i < n; ++i)
            if ((role[p][i] == 2 || role[p][i] == 3) && owner[i] >= 0 &&
                g.nodes[i].isFunc)
                exported[owner[i]][i] = 1;

    SplitPlan plan;
    plan.mods.resize(N);
    plan.exports.resize(N);
    plan.exportsLate.resize(N);
    std::vector<std::string> s6(N);
    // Per partition, what `BuiltModule::moves` lists.
    std::vector<std::vector<std::pair<uint32_t, Operation *>>> moves(N);
    parallelForEach(ctx, llvm::seq<unsigned>(0, N), [&](unsigned p) {
        std::vector<std::pair<uint32_t, uint8_t>> members;
        for (uint32_t i = 0; i < n; ++i)
            if (role[p][i])
                members.push_back({i, role[p][i]});
        BuiltModule built;
        buildModuleFromRoles(F, members, /*withNonSymbolOps=*/p == 0,
                             OwnedOps::Move, /*hiddenProgramDecls=*/false,
                             built);
        plan.mods[p] = std::move(built.mod);
        moves[p] = std::move(built.moves);
        s6[p] = std::move(built.factFailure);
        for (uint32_t i = 0; i < n; ++i)
            if (exported[p][i]) {
                // The callers of a `$cap` judged too big to import only declare it, so its owner
                // must keep it whatever the prepass does.
                if (F.isCap(i) && !F.addressTaken[i] && !F.capTooBig[i])
                    plan.exportsLate[p].push_back(
                        g.nodes[i].name.getValue().str());
                else
                    plan.exports[p].push_back(g.nodes[i].name.getValue().str());
            }
    });

    // An operation whose anchor is also that of the one moved before it goes after that one, which
    // keeps the source's order.
    for (unsigned p = 0; p < N; ++p) {
        Block *body = plan.mods[p]->getBody();
        Operation *prevAnchor = nullptr, *prevMoved = nullptr;
        bool first = true;
        for (auto [i, anchor] : moves[p]) {
            Operation *op = g.nodes[i].op;
            Operation *after = (!first && anchor == prevAnchor) ? prevMoved : anchor;
            if (after)
                op->moveAfter(after);
            else
                op->moveBefore(body, body->begin());
            if (F.solo[i])
                addPassthroughValue(op, "function-inline-threshold",
                                    std::to_string(F.soloThreshold));
            prevAnchor = anchor;
            prevMoved = op;
            first = false;
        }
    }

    // An error in every build type, not an assertion, because a program built from such a partition
    // could corrupt its heap.
    for (unsigned p = 0; p < N; ++p)
        if (!s6[p].empty())
            return llvm::createStringError(
                std::errc::invalid_argument,
                "EcoSplit: partition %u's declaration or copy of '%s' does "
                "not carry its owner's eco-cap facts (01 S6)",
                p, s6[p].c_str());

    // One line per defined function: its name, its owner, its cost, `leaf` or `gc` for whether it
    // is stamped `gc-leaf-function`, and the partitions that hold an import copy of it, or `-`.
    if (const char *path = ::getenv("ECO_MLIR_SPLIT_OWNERS"); path && *path) {
        std::ofstream os(path);
        for (uint32_t i : defFns) {
            bool leaf = isGcLeafOp(g.nodes[i].op);
            os << g.nodes[i].name.getValue().str() << ' ' << owner[i] << ' '
               << cost[i] << ' ' << (leaf ? "leaf" : "gc") << ' ';
            bool any = false;
            for (unsigned p = 0; p < N; ++p)
                if (role[p][i] == 2) {
                    os << (any ? "," : "") << p;
                    any = true;
                }
            os << (any ? "\n" : "-\n");
        }
    }

    if (envOn("ECO_MLIR_SPLIT_STATS")) {
        uint64_t imin = UINT64_MAX, imax = 0, isum = 0, decls = 0, exps = 0,
                 lsum = 0, lmax0 = 0;
        for (unsigned p = 0; p < N; ++p) {
            imin = std::min(imin, importCount[p]);
            imax = std::max(imax, importCount[p]);
            isum += importCount[p];
            lsum += leafImportCount[p];
            lmax0 = std::max(lmax0, leafImportCount[p]);
            exps += plan.exports[p].size();
            for (uint32_t i = 0; i < n; ++i)
                decls += role[p][i] == 3;
        }
        std::vector<uint64_t> load(N, 0);
        for (uint32_t i : defFns)
            load[owner[i]] += cost[i];
        uint64_t lmin = *std::min_element(load.begin(), load.end());
        uint64_t lmax = *std::max_element(load.begin(), load.end());
        llvm::errs() << "[mlir-split] N=" << N << " defined=" << defFns.size()
                     << " imports(min/avg/max)=" << imin << "/" << isum / N
                     << "/" << imax << " leafImports(avg/max)=" << lsum / N
                     << "/" << lmax0 << " solo="
                     << std::count(F.solo.begin(), F.solo.end(), 1)
                     << " exports=" << exps
                     << " decls=" << decls << " ops(min/max)=" << lmin << "/"
                     << lmax << " chunks=" << F.listChunks
                     << " build=" << secs(F.started) << "s\n";
    }
    return std::move(plan);
}

} // namespace

SplitFacts::~SplitFacts() = default;

} // namespace eco

void std::default_delete<eco::SplitFacts>::operator()(eco::SplitFacts *facts) const {
    delete facts;
}

namespace eco {

SplitFactsParams splitFactsParamsForLevel(unsigned optLevel) {
    SplitFactsParams p;
    p.imports = optLevel > 0 && capInlineMaxInsts() != 0;
    p.leafMaxOps = optLevel > 0 ? importLeafMaxOps() : 0;
    p.soloThreshold = optLevel > 0 ? soloInlineThreshold() : 0;
    return p;
}

void registerSplitTranslations(MLIRContext &ctx) {
    registerBuiltinDialectTranslation(ctx);
    registerLLVMDialectTranslation(ctx);
    DialectRegistry reg;
    reg.addExtension(+[](MLIRContext *, eco::EcoDialect *d) {
        d->addInterfaces<CompactCallTranslation>();
    });
    ctx.appendDialectRegistry(reg);
}

void prepareSplitSource(ModuleOp module) {
    registerSplitTranslations(*module.getContext());
    compactCalls(module);
}

namespace {

/// The first bytes of encoded facts: the name of the format and its version. Bytes with another
/// version are refused, so the number must change whenever the format does.
constexpr llvm::StringLiteral kFactsMagic("eco-split-facts=2\n");
/// The flags of a `symgraph::Node`, as bits combined with `|`. They are stored in encoded facts, so
/// changing one changes the format.
enum NodeBits : uint8_t { kFunc = 1, kGlobal = 2, kDef = 4, kInterposable = 8, kLocalGlobal = 16 };
/// All the bits of `NodeBits` together, for refusing a byte with others.
constexpr uint8_t kAllNodeBits = 31;

/// Returns the flags of `n` as `NodeBits`.
uint8_t nodeBits(const symgraph::Node &n) {
    return (n.isFunc ? kFunc : 0) | (n.isGlobal ? kGlobal : 0) | (n.isDef ? kDef : 0) |
           (n.interposable ? kInterposable : 0) | (n.localGlobal ? kLocalGlobal : 0);
}

/// Returns a node with the name `name`, the flags `bits` and no operation.
symgraph::Node nodeFromBits(StringAttr name, uint8_t bits) {
    symgraph::Node n;
    n.name = name;
    n.isFunc = bits & kFunc;
    n.isGlobal = bits & kGlobal;
    n.isDef = bits & kDef;
    n.interposable = bits & kInterposable;
    n.localGlobal = bits & kLocalGlobal;
    return n;
}

/// Sets `n` to the node that `symgraph::build` makes for the top-level operation `op`, and returns
/// true. Returns false, leaving `n` alone, if `op` is not a symbol. The two must agree on every
/// flag, or facts that were stored would not bind.
bool nodeOf(Operation &op, symgraph::Node &n) {
    auto nameAttr = op.getAttrOfType<StringAttr>(SymbolTable::getSymbolAttrName());
    if (!nameAttr)
        return false;
    n = symgraph::Node();
    n.op = &op;
    n.name = nameAttr;
    if (auto f = dyn_cast<LLVM::LLVMFuncOp>(op)) {
        n.isFunc = true;
        n.isDef = !f.isExternal();
        auto l = f.getLinkage();
        n.interposable = l == LLVM::Linkage::Weak || l == LLVM::Linkage::Linkonce ||
                         l == LLVM::Linkage::ExternWeak || l == LLVM::Linkage::Common;
    } else if (auto gv = dyn_cast<LLVM::GlobalOp>(op)) {
        n.isGlobal = true;
        n.isDef = gv.getValueAttr() || !gv.getInitializerRegion().empty();
        auto l = gv.getLinkage();
        n.localGlobal = l == LLVM::Linkage::Private || l == LLVM::Linkage::Internal ||
                        l == LLVM::Linkage::AvailableExternally;
    }
    return true;
}

} // namespace

std::string encodeSplitFacts(const SplitFacts &F) {
    bytes::Writer w;
    w.raw(kFactsMagic);
    w.u8(F.imports ? 1 : 0);
    w.u32(F.leafMaxOps);
    w.u32(F.soloThreshold);
    w.u8(F.listChunks ? 1 : 0);
    w.u32((uint32_t)F.n);
    for (const symgraph::Node &n : F.g.nodes) {
        w.str(n.name.getValue());
        w.u8(nodeBits(n));
    }
    w.u32s(F.g.outBegin);
    w.u32s(F.g.outTarget);
    w.u8s(F.g.outKind);
    w.u32s(F.g.extraRoots);
    w.u32s(F.g.extraTakes);
    w.u32s(F.defFns);
    w.u64s(F.cost);
    w.u8s(F.solo);
    w.u8s(F.capTooBig);
    w.u8s(F.addressTaken);
    w.u32((uint32_t)F.nonSymbol.size());
    return w.take();
}

llvm::Expected<std::unique_ptr<SplitFacts>> decodeSplitFactsUnbound(MLIRContext *ctx,
                                                                    llvm::StringRef in) {
    auto bad = [](const llvm::Twine &why) {
        return llvm::createStringError(llvm::Twine("split facts: ") + why);
    };
    bytes::Reader r(in);
    r.expect(kFactsMagic);
    auto F = std::make_unique<SplitFacts>();
    F->started = Clock::now();
    F->ctx = ctx;
    F->imports = r.flag();
    F->leafMaxOps = r.u32();
    F->soloThreshold = r.u32();
    F->listChunks = r.flag();
    const uint32_t n = r.count(5);
    std::vector<std::string> names(n);
    std::vector<uint8_t> bits(n);
    for (uint32_t i = 0; i < n && r.ok(); ++i) {
        names[i] = r.str();
        bits[i] = r.u8();
    }
    symgraph::Graph &g = F->g;
    g.outBegin = r.u32s();
    g.outTarget = r.u32s();
    g.outKind = r.u8s();
    g.extraRoots = r.u32s();
    g.extraTakes = r.u32s();
    F->defFns = r.u32s();
    F->cost = r.u64s();
    std::vector<uint8_t> solo = r.u8s(), capTooBig = r.u8s(), addressTaken = r.u8s();
    const uint32_t nonSymbol = r.u32();
    if (!r.atEnd())
        return bad("truncated, malformed or trailing bytes");
    const size_t m = g.outTarget.size();
    if (g.outBegin.size() != (size_t)n + 1 || g.outBegin.front() != 0 || g.outBegin.back() != m ||
        g.outKind.size() != m)
        return bad("edge arrays of the wrong size");
    for (uint32_t i = 0; i < n; ++i)
        if (g.outBegin[i] > g.outBegin[i + 1])
            return bad("edge offsets decrease");
    for (size_t e = 0; e < m; ++e)
        if (g.outTarget[e] >= n || g.outKind[e] == 0 || (g.outKind[e] & ~symgraph::AllEdgeKinds))
            return bad("edge " + llvm::Twine(e) + " out of range");
    for (const std::vector<uint32_t> *v : {&g.extraRoots, &g.extraTakes, &F->defFns})
        for (uint32_t x : *v)
            if (x >= n)
                return bad("node index out of range");
    if (F->cost.size() != n || solo.size() != n || capTooBig.size() != n || addressTaken.size() != n)
        return bad("per-node arrays of the wrong size");
    for (const std::vector<uint8_t> *v : {&solo, &capTooBig, &addressTaken})
        for (uint8_t x : *v)
            if (x > 1)
                return bad("a flag is not 0 or 1");
    g.nodes.reserve(n);
    for (uint32_t i = 0; i < n; ++i) {
        if (bits[i] & ~kAllNodeBits)
            return bad("node " + llvm::Twine(i) + " has unknown bits");
        StringAttr name = StringAttr::get(ctx, names[i]);
        if (!g.index.try_emplace(name, i).second)
            return bad("node name " + names[i] + " twice");
        g.nodes.push_back(nodeFromBits(name, bits[i]));
    }
    {
        std::vector<uint32_t> defFns;
        for (uint32_t i = 0; i < n; ++i)
            if (g.nodes[i].isFunc && g.nodes[i].isDef)
                defFns.push_back(i);
        if (defFns != F->defFns)
            return bad("the defined functions do not match the nodes");
    }
    F->n = n;
    F->solo.assign(solo.begin(), solo.end());
    F->capTooBig.assign(capTooBig.begin(), capTooBig.end());
    F->addressTaken.assign(addressTaken.begin(), addressTaken.end());
    F->unboundNonSymbol = nonSymbol;
    return std::move(F);
}

llvm::Error bindSplitFacts(SplitFacts &F, ModuleOp module) {
    auto bad = [](const llvm::Twine &why) {
        return llvm::createStringError(llvm::Twine("split facts: ") + why);
    };
    if (F.src)
        return bad("already bound");
    if (module.getContext() != F.ctx)
        return bad("the module is in another context");
    std::vector<Operation *> ops, nonSymbol;
    ops.reserve(F.n);
    for (Operation &op : *module.getBody()) {
        symgraph::Node node;
        if (!nodeOf(op, node)) {
            nonSymbol.push_back(&op);
            continue;
        }
        const uint32_t i = (uint32_t)ops.size();
        if (i >= F.n || node.name != F.g.nodes[i].name || nodeBits(node) != nodeBits(F.g.nodes[i]))
            return bad("node " + llvm::Twine(i) + " (" +
                       (i < F.n ? F.g.nodes[i].name.getValue().str() : std::string("?")) +
                       ") does not match the module");
        ops.push_back(&op);
    }
    if (ops.size() != F.n || nonSymbol.size() != F.unboundNonSymbol)
        return bad("the module has other symbols or non-symbol operations");
    for (uint32_t i = 0; i < F.n; ++i)
        F.g.nodes[i].op = ops[i];
    F.nonSymbol = std::move(nonSymbol);
    F.src = module;
    return llvm::Error::success();
}

llvm::Expected<std::unique_ptr<SplitFacts>> decodeSplitFacts(ModuleOp module, llvm::StringRef in) {
    auto F = decodeSplitFactsUnbound(module.getContext(), in);
    if (!F)
        return F.takeError();
    if (llvm::Error err = bindSplitFacts(**F, module))
        return std::move(err);
    return std::move(*F);
}

bool splitFactsEqual(const SplitFacts &a, const SplitFacts &b, std::string &why) {
    auto differ = [&](const char *what) {
        why = what;
        return false;
    };
    if (a.imports != b.imports || a.leafMaxOps != b.leafMaxOps || a.soloThreshold != b.soloThreshold)
        return differ("parameters");
    if (a.listChunks != b.listChunks)
        return differ("listChunks");
    if (a.n != b.n || a.g.nodes.size() != b.g.nodes.size())
        return differ("node count");
    for (size_t i = 0; i < a.g.nodes.size(); ++i)
        if (a.g.nodes[i].name.getValue() != b.g.nodes[i].name.getValue() ||
            nodeBits(a.g.nodes[i]) != nodeBits(b.g.nodes[i])) {
            why = "node " + std::to_string(i) + " (" + a.g.nodes[i].name.getValue().str() + ")";
            return false;
        }
    if (a.g.outBegin != b.g.outBegin || a.g.outTarget != b.g.outTarget || a.g.outKind != b.g.outKind)
        return differ("edges");
    if (a.g.extraRoots != b.g.extraRoots)
        return differ("extraRoots");
    if (a.g.extraTakes != b.g.extraTakes)
        return differ("extraTakes");
    if (a.defFns != b.defFns)
        return differ("defFns");
    if (a.cost != b.cost)
        return differ("cost");
    if (a.solo != b.solo)
        return differ("solo");
    if (a.capTooBig != b.capTooBig)
        return differ("capTooBig");
    if (a.addressTaken != b.addressTaken)
        return differ("addressTaken");
    if (a.nonSymbol.size() != b.nonSymbol.size())
        return differ("non-symbol operations");
    return true;
}

llvm::Expected<std::unique_ptr<SplitFacts>>
buildSplitFacts(ModuleOp module, bool imports, unsigned leafMaxOps,
                unsigned soloThreshold, const std::atomic<bool> *cancel,
                bool serial) {
    std::unique_ptr<SplitFacts> facts = computeSplitFacts(
        module, imports, leafMaxOps, soloThreshold, cancel, serial);
    if (!facts)
        return llvm::make_error<LoweringCancelled>();
    return std::move(facts);
}

std::vector<uint32_t> splitFactsNodes(const SplitFacts &facts,
                                      llvm::ArrayRef<llvm::StringRef> names) {
    std::vector<uint32_t> out;
    out.reserve(names.size());
    for (llvm::StringRef name : names) {
        int i = facts.g.lookup(StringAttr::get(facts.ctx, name));
        out.push_back(i < 0 ? UINT32_MAX : (uint32_t)i);
    }
    return out;
}

std::vector<std::vector<uint32_t>> referencedUnits(
    const SplitFacts &F, llvm::ArrayRef<std::vector<llvm::StringRef>> members,
    llvm::function_ref<uint32_t(llvm::StringRef)> unitOf, const std::atomic<bool> *cancel,
    uint8_t edgeKinds) {
    const symgraph::Graph &g = F.g;
    std::vector<uint32_t> nodeUnit(F.n, UINT32_MAX);
    for (uint32_t i = 0; i < F.n; ++i)
        if (g.nodes[i].isFunc && g.nodes[i].isDef)
            nodeUnit[i] = unitOf(g.nodes[i].name.getValue());
    std::vector<std::vector<uint32_t>> out(members.size());
    std::vector<uint32_t> seenGlobal(F.n, UINT32_MAX); // Per node, the last unit that visited it.
    for (uint32_t u = 0; u < members.size(); ++u) {
        if (cancel && cancel->load(std::memory_order_relaxed))
            break;
        std::vector<char> refs;
        std::vector<uint32_t> found;
        std::vector<uint32_t> work;
        auto take = [&](uint32_t e) {
            if (!(g.outKind[e] & edgeKinds))
                return;
            const uint32_t t = g.outTarget[e];
            if (nodeUnit[t] != UINT32_MAX) {
                if (nodeUnit[t] != u)
                    found.push_back(nodeUnit[t]);
            } else if (g.nodes[t].isGlobal && seenGlobal[t] != u) {
                seenGlobal[t] = u;
                work.push_back(t);
            }
        };
        for (llvm::StringRef name : members[u]) {
            int i = g.lookup(StringAttr::get(F.ctx, name));
            if (i < 0)
                continue;
            for (uint32_t e = g.outBegin[i]; e < g.outBegin[i + 1]; ++e)
                take(e);
        }
        while (!work.empty()) {
            uint32_t gidx = work.back();
            work.pop_back();
            for (uint32_t e = g.outBegin[gidx]; e < g.outBegin[gidx + 1]; ++e)
                take(e);
        }
        std::sort(found.begin(), found.end());
        found.erase(std::unique(found.begin(), found.end()), found.end());
        out[u] = std::move(found);
    }
    return out;
}

namespace {

/// Returns the members of the module that `cloneUnitModule` builds for `spec`, with their roles as
/// in `buildModuleFromRoles`: owned symbols, then import copies, then declarations, each group in
/// byte order of the names. Returns an error if an index in `spec.owned` is not that of a defined
/// function. `F` must be bound.
llvm::Expected<std::vector<std::pair<uint32_t, uint8_t>>>
unitModuleRoles(const SplitFacts &F, const UnitModuleSpec &spec) {
    const symgraph::Graph &g = F.g;
    llvm::DenseMap<uint32_t, uint8_t> role;
    std::vector<uint32_t> held; // The owned and copied symbols, whose references must be resolved.
    for (uint32_t i : spec.owned) {
        if (i >= F.n || !g.nodes[i].isFunc || !g.nodes[i].isDef)
            return llvm::createStringError(std::errc::invalid_argument,
                                           "cloneUnitModule: node %u is not a "
                                           "defined function",
                                           i);
        if (role.try_emplace(i, 1).second)
            held.push_back(i);
    }
    if (spec.withGlobals)
        for (uint32_t i = 0; i < F.n; ++i)
            if (g.nodes[i].isGlobal && g.nodes[i].isDef &&
                role.try_emplace(i, 1).second)
                held.push_back(i);
    // Declared only at the end, because the copies' own calls may still ask for a copy of one.
    std::vector<uint32_t> extraDecls;
    for (uint32_t i : spec.extraImports) {
        if (i >= F.n || role.count(i))
            continue;
        if (g.nodes[i].isFunc && g.nodes[i].isDef && F.cost[i] <= kArmImportMaxOps) {
            role.try_emplace(i, 2);
            held.push_back(i);
        } else {
            extraDecls.push_back(i);
        }
    }
    if (F.imports || F.leafMaxOps > 0) {
        std::vector<uint32_t> work(held.begin(), held.end());
        while (!work.empty()) {
            uint32_t s = work.back();
            work.pop_back();
            for (uint32_t e = g.outBegin[s]; e < g.outBegin[s + 1]; ++e) {
                uint32_t t = g.outTarget[e];
                if ((g.outKind[e] & symgraph::Call) && F.importCandidate(t) &&
                    role.try_emplace(t, 2).second) {
                    held.push_back(t);
                    work.push_back(t);
                }
            }
        }
    }
    for (uint32_t s : held)
        for (uint32_t e = g.outBegin[s]; e < g.outBegin[s + 1]; ++e)
            role.try_emplace(g.outTarget[e], 3);
    for (uint32_t i : extraDecls)
        role.try_emplace(i, 3);
    if (spec.withGlobals)
        for (uint32_t t : g.extraRoots)
            role.try_emplace(t, 3);

    // The order must not depend on the source's, or an equal unit would get another digest and
    // object.
    std::vector<std::pair<uint32_t, uint8_t>> members(role.begin(), role.end());
    std::sort(members.begin(), members.end(),
              [&](const std::pair<uint32_t, uint8_t> &a, const std::pair<uint32_t, uint8_t> &b) {
                  if (a.second != b.second)
                      return a.second < b.second;
                  return g.nodes[a.first].name.getValue() < g.nodes[b.first].name.getValue();
              });
    return members;
}

} // namespace

llvm::Expected<OwningOpRef<ModuleOp>>
cloneUnitModule(ModuleOp module, const SplitFacts &F, const UnitModuleSpec &spec,
                PartitionWorkerInfo &info) {
    if (module != F.src)
        return llvm::createStringError(std::errc::invalid_argument,
                                       "cloneUnitModule: the facts are of another module");
    const symgraph::Graph &g = F.g;
    auto roles = unitModuleRoles(F, spec);
    if (!roles)
        return roles.takeError();
    const std::vector<std::pair<uint32_t, uint8_t>> &members = *roles;
    BuiltModule built;
    buildModuleFromRoles(F, members, /*withNonSymbolOps=*/spec.withGlobals,
                         OwnedOps::Clone, spec.hiddenProgramDecls, built);
    if (!built.factFailure.empty())
        return llvm::createStringError(
            std::errc::invalid_argument,
            "EcoSplit: a unit's declaration or copy of '%s' does not carry "
            "its owner's eco-cap facts (01 S6)",
            built.factFailure.c_str());
    // All are exported at once, none late: any of them can be called later from another unit, so no
    // body may be deleted by the prepass.
    info.exports.clear();
    info.exportsLate.clear();
    for (uint32_t i : spec.owned)
        info.exports.push_back(g.nodes[i].name.getValue().str());
    return std::move(built.mod);
}

mlir::Operation *splitFactsOp(const SplitFacts &F, llvm::StringRef name) {
    int i = F.g.lookup(StringAttr::get(F.ctx, name));
    return i < 0 ? nullptr : F.g.nodes[(uint32_t)i].op;
}

std::vector<std::string> splitFactsCallees(const SplitFacts &F, llvm::StringRef name) {
    std::vector<std::string> out;
    int i = F.g.lookup(StringAttr::get(F.ctx, name));
    if (i < 0)
        return out;
    const symgraph::Graph &g = F.g;
    for (uint32_t e = g.outBegin[(uint32_t)i]; e < g.outBegin[(uint32_t)i + 1]; ++e)
        if ((g.outKind[e] & symgraph::Call) && g.nodes[g.outTarget[e]].isFunc)
            out.push_back(g.nodes[g.outTarget[e]].name.getValue().str());
    return out;
}

uint64_t splitFactsGlobalDefinitions(const SplitFacts &F) {
    uint64_t n = 0;
    for (const symgraph::Node &node : F.g.nodes)
        n += node.isGlobal && node.isDef;
    return n;
}

namespace {

/// Calls `fn` with the node of each symbol that `op`'s own attributes name, except those of the
/// attributes in `skip`. Operations nested in `op` are not examined, and names that are not nodes
/// of `g` are passed over. These are the symbols that a clone of `op` without its regions and those
/// attributes would name. A symbol may come up more than once.
void shallowSymbolUses(Operation *op, llvm::ArrayRef<StringRef> skip, const symgraph::Graph &g,
                       llvm::function_ref<void(uint32_t)> fn) {
    for (NamedAttribute na : op->getAttrDictionary()) {
        if (llvm::is_contained(skip, na.getName().getValue()))
            continue;
        na.getValue().walk([&](SymbolRefAttr r) {
            int t = g.lookup(r.getRootReference());
            if (t >= 0)
                fn((uint32_t)t);
        });
    }
}

} // namespace

bool splitFactsBound(const SplitFacts &F) { return (bool)F.src; }

void forEachSplitFactsGlobal(const SplitFacts &F, llvm::function_ref<void(llvm::StringRef)> f) {
    for (const symgraph::Node &n : F.g.nodes)
        if (n.isGlobal)
            f(n.name.getValue());
}

unsigned dataSliceCount(uint64_t definitions, unsigned perSlice) {
    perSlice = std::max(1u, perSlice);
    uint64_t slices = 1;
    while (slices * perSlice < definitions)
        slices *= 2;
    return (unsigned)slices;
}

unsigned dataSliceOf(llvm::StringRef name, unsigned slices) {
    if (slices <= 1)
        return 0;
    const unsigned bits = llvm::Log2_32(slices);
    return (unsigned)(llvm::xxh3_64bits(name) >> (64 - bits));
}

std::vector<std::string> dataSliceExportedNames(const SplitFacts &F, unsigned maxGlobals,
                                                unsigned part) {
    const unsigned slices = dataSliceCount(splitFactsGlobalDefinitions(F), maxGlobals);
    std::vector<std::string> out;
    for (const symgraph::Node &node : F.g.nodes)
        if (node.isGlobal && node.isDef && !node.localGlobal &&
            dataSliceOf(node.name.getValue(), slices) == part)
            out.push_back(node.name.getValue().str());
    std::sort(out.begin(), out.end());
    return out;
}

llvm::Expected<DataSlicePlan> planDataSlices(ModuleOp module, const SplitFacts &F,
                                             unsigned maxGlobals) {
    if (module != F.src)
        return llvm::createStringError(std::errc::invalid_argument,
                                       "planDataSlices: the facts are of another module");
    if (maxGlobals == 0)
        return llvm::createStringError(std::errc::invalid_argument,
                                       "planDataSlices: at least one global per slice");
    const symgraph::Graph &g = F.g;
    DataSlicePlan p;
    p.maxGlobals = maxGlobals;
    UnitModuleSpec spec;
    spec.withGlobals = true;
    spec.hiddenProgramDecls = true;
    auto roles = unitModuleRoles(F, spec);
    if (!roles)
        return roles.takeError();
    p.members = std::move(*roles);
    p.baseUsed.assign(F.n, 0);
    p.demotedCount.assign(F.n, 0);
    p.demotedBegin.push_back(0);
    auto use = [&](uint32_t t) { p.baseUsed[t] = 1; };
    for (auto [i, role] : p.members) {
        Operation *op = g.nodes[i].op;
        if (role == 1) {
            // What the definition still names once demoted, that is, without its value and its
            // comdat.
            p.defs.push_back(i);
            auto gv = cast<LLVM::GlobalOp>(op);
            const StringRef skip[] = {gv.getValueAttrName().getValue(),
                                      gv.getComdatAttrName().getValue()};
            const size_t from = p.demotedUses.size();
            shallowSymbolUses(op, skip, g, [&](uint32_t t) { p.demotedUses.push_back(t); });
            std::sort(p.demotedUses.begin() + from, p.demotedUses.end());
            p.demotedUses.erase(std::unique(p.demotedUses.begin() + from, p.demotedUses.end()),
                                p.demotedUses.end());
            for (size_t k = from; k < p.demotedUses.size(); ++k)
                p.demotedCount[p.demotedUses[k]] += 1;
            p.demotedBegin.push_back((uint32_t)p.demotedUses.size());
        } else if (role == 2) {
            for (uint32_t e = g.outBegin[i]; e < g.outBegin[i + 1]; ++e)
                use(g.outTarget[e]);
        } else if (role == 3) {
            llvm::SmallVector<StringRef, 1> skip;
            if (auto gv = dyn_cast<LLVM::GlobalOp>(op))
                skip.push_back(gv.getValueAttrName().getValue());
            shallowSymbolUses(op, skip, g, use);
        }
    }
    for (uint32_t t : g.extraRoots)
        use(t);
    p.count = dataSliceCount(p.defs.size(), maxGlobals);
    p.defSlice.resize(p.defs.size());
    p.sliceBegin.assign(p.count + 1, 0);
    for (size_t k = 0; k < p.defs.size(); ++k) {
        p.defSlice[k] = dataSliceOf(g.nodes[p.defs[k]].name.getValue(), p.count);
        p.sliceBegin[p.defSlice[k] + 1] += 1;
    }
    for (unsigned s = 0; s < p.count; ++s)
        p.sliceBegin[s + 1] += p.sliceBegin[s];
    p.sliceDefs.resize(p.defs.size());
    {
        std::vector<uint32_t> at(p.sliceBegin.begin(), p.sliceBegin.end() - 1);
        for (size_t k = 0; k < p.defs.size(); ++k)
            p.sliceDefs[at[p.defSlice[k]]++] = (uint32_t)k;
    }
    return std::move(p);
}

llvm::Expected<OwningOpRef<ModuleOp>> cloneDataSliceModule(ModuleOp module, const SplitFacts &F,
                                                           const DataSlicePlan &p, unsigned part) {
    if (module != F.src)
        return llvm::createStringError(std::errc::invalid_argument,
                                       "cloneDataSliceModule: the facts are of another module");
    const symgraph::Graph &g = F.g;
    if (part >= p.count)
        return llvm::createStringError(std::errc::invalid_argument,
                                       "cloneDataSliceModule: no slice %u of %u", part, p.count);
    // What the module names: what every slice names, what the definitions of other slices name when
    // demoted, and all that this slice's definitions name.
    std::vector<char> used(p.baseUsed);
    std::vector<uint32_t> demoted(p.demotedCount);
    for (uint32_t s = p.sliceBegin[part]; s < p.sliceBegin[part + 1]; ++s) {
        const uint64_t k = p.sliceDefs[s];
        const uint32_t i = p.defs[k];
        for (uint32_t e = p.demotedBegin[k]; e < p.demotedBegin[k + 1]; ++e)
            demoted[p.demotedUses[e]] -= 1;
        for (uint32_t e = g.outBegin[i]; e < g.outBegin[i + 1]; ++e)
            used[g.outTarget[e]] = 1;
    }
    for (uint32_t t = 0; t < F.n; ++t)
        if (demoted[t])
            used[t] = 1;
    std::vector<std::pair<uint32_t, uint8_t>> members;
    members.reserve(p.members.size());
    uint64_t def = 0;
    for (auto [i, role] : p.members) {
        if (role == 1) {
            const uint64_t k = def++;
            if (p.defSlice[k] == part)
                members.push_back({i, 1});
            else if (used[i])
                members.push_back({i, 4});
        } else if (role == 3 && (g.nodes[i].isFunc || g.nodes[i].isGlobal)) {
            if (used[i])
                members.push_back({i, 3});
        } else {
            members.push_back({i, role});
        }
    }
    BuiltModule built;
    buildModuleFromRoles(F, members, /*withNonSymbolOps=*/true, OwnedOps::Clone,
                         /*hiddenProgramDecls=*/true, built);
    if (!built.factFailure.empty())
        return llvm::createStringError(
            std::errc::invalid_argument,
            "EcoSplit: a unit's declaration or copy of '%s' does not carry "
            "its owner's eco-cap facts (01 S6)",
            built.factFailure.c_str());
    return std::move(built.mod);
}

unsigned mlirSplitPartitionCount(ModuleOp module, const EcoBackendJob &job) {
    if (envZero("ECO_MLIR_SPLIT"))
        return 1;
    if (job.kind != BackendKind::EmitObjectFile || job.rs4gcAfterOpt ||
        (job.optLevel != llvm::CodeGenOptLevel::None &&
         job.parallelOpt != ParallelOpt::Cgu &&
         job.parallelOpt != ParallelOpt::Dev) ||
        !module.getContext()->isMultithreadingEnabled())
        return 1;
    unsigned defined = 0;
    for (auto f : module.getOps<LLVM::LLVMFuncOp>())
        defined += !f.isExternal();
    return choosePartitionCountForCount(defined, job.splitCodegen,
                                        job.splitEligible);
}

llvm::Error lowerMlirSplit(ModuleOp module, const EcoBackendJob &base,
                           unsigned N, EcoBackendResult *result) {
    MLIRContext *ctx = module.getContext();
    // Before any worker translates, because the context is shared.
    registerBuiltinDialectTranslation(*ctx);
    registerLLVMDialectTranslation(*ctx);
    if (!envZero("ECO_SPLIT_COMPACT_CALLS")) {
        DialectRegistry reg;
        reg.addExtension(+[](MLIRContext *, eco::EcoDialect *d) {
            d->addInterfaces<CompactCallTranslation>();
        });
        ctx->appendDialectRegistry(reg);
        std::unique_ptr<LoweringStats::Scope> s;
        if (base.stats)
            s = std::make_unique<LoweringStats::Scope>(
                *base.stats, "  compact calls (parallel)");
        compactCalls(module);
    }

    const bool imports =
        base.optLevel != llvm::CodeGenOptLevel::None && capInlineMaxInsts() != 0;

    SplitPlan plan;
    {
        std::unique_ptr<LoweringStats::Scope> s;
        if (base.stats)
            s = std::make_unique<LoweringStats::Scope>(
                *base.stats, "  EcoSplit build (parallel clone)");
        const bool cguOpt = base.optLevel != llvm::CodeGenOptLevel::None &&
                            base.parallelOpt == ParallelOpt::Cgu;
        std::unique_ptr<SplitFacts> facts = computeSplitFacts(
            module, imports,
            cguOpt ? importLeafMaxOps() : 0,
            cguOpt ? soloInlineThreshold() : 0);
        auto planOr = buildPartitions(*facts, N);
        if (!planOr)
            return planOr.takeError();
        plan = std::move(*planOr);
    }

    // Erasing what is left of the source takes time, so it runs beside the lowering. The partitions
    // share nothing with it but the context.
    std::thread teardown([module]() mutable {
        for (Operation &op : llvm::make_early_inc_range(*module.getBody())) {
            op.dropAllReferences();
            op.erase();
        }
    });

    std::vector<std::string> paths{base.objectFilePath};
    std::vector<std::string> owned;
    for (unsigned i = 1; i < N; ++i) {
        llvm::SmallString<256> p;
        if (auto ec = llvm::sys::fs::createTemporaryFile("eco-part", "o", p)) {
            teardown.join();
            for (auto &f : owned)
                llvm::sys::fs::remove(f);
            return llvm::createStringError(
                ec, "Could not create temp object file for partition");
        }
        paths.emplace_back(p.str());
        owned.emplace_back(p.str());
    }

    std::vector<PartitionWorkerInfo> info(N);
    std::vector<std::string> errs(N);
    std::atomic<unsigned> failures{0};
    std::vector<std::thread> threads;
    threads.reserve(N);
    WorkerGate gate(maxConcurrentWorkers());
    for (unsigned i = 0; i < N; ++i) {
        info[i].index = i;
        info[i].exports = std::move(plan.exports[i]);
        info[i].exportsLate = std::move(plan.exportsLate[i]);
        threads.emplace_back([&, i] {
            gate.enter(i);
            // Leaves the gate however the worker returns.
            struct Leave {
                WorkerGate &g;
                ~Leave() { g.leave(); }
            } leave{gate};
            setPartitionIndex((int)i);
            llvm::LLVMContext lctx;
            std::unique_ptr<llvm::Module> lm;
            {
                std::unique_ptr<LoweringStats::Scope> s;
                if (base.stats)
                    s = std::make_unique<LoweringStats::Scope>(
                        *base.stats, "  partition translate (sum over workers)");
#ifdef ECO_LOWERING_VALIDATION
                constexpr bool kDisableLLVMVerify = false;
#else
                constexpr bool kDisableLLVMVerify = true;
#endif
                lm = translateModuleToLLVMIR(*plan.mods[i], lctx,
                                             "eco-part-" + std::to_string(i),
                                             kDisableLLVMVerify);
                plan.mods[i] = nullptr; // Frees the partition's MLIR before the lowering.
            }
            if (!lm) {
                errs[i] = "translation failed for partition " +
                          std::to_string(i);
                ++failures;
                return;
            }
            // The program's C entry point defines `main` itself.
            if (llvm::Function *mf = lm->getFunction("main"))
                mf->setName("eco_main");
            if (hasReachabilityStamp(*lm))
                if (auto err = finishReachability(*lm, {}, /*partition=*/true)) {
                    errs[i] = llvm::toString(std::move(err));
                    ++failures;
                    return;
                }
            auto tm = createEcoTargetMachine(*lm,
                                             static_cast<unsigned>(base.optLevel));
            if (!tm) {
                errs[i] = "createEcoTargetMachine failed for partition " +
                          std::to_string(i);
                ++failures;
                return;
            }
            EcoBackendJob job = base;
            job.tm = tm.get();
            job.objectFilePath = paths[i];
            job.splitEligible = true; // Without it the parallel tier would not apply.
            job.splitCodegen = 1; // A partition is not split again.
            job.partition = &info[i];
            EcoBackendResult r;
            if (auto err = runEcoBackend(*lm, job, &r)) {
                errs[i] = "partition " + std::to_string(i) + ": " +
                          llvm::toString(std::move(err));
                ++failures;
                return;
            }
        });
    }
    {
        std::unique_ptr<LoweringStats::Scope> s;
        if (base.stats)
            s = std::make_unique<LoweringStats::Scope>(
                *base.stats, "  parallel lower drain (post-split wait)");
        for (auto &t : threads)
            t.join();
    }
    teardown.join();

    if (failures.load()) {
        for (auto &f : owned)
            llvm::sys::fs::remove(f);
        for (auto &e : errs)
            if (!e.empty())
                return llvm::createStringError(std::errc::io_error, "%s",
                                               e.c_str());
    }
    // A marked import copy that is left, of a body that its owner deleted, could be an undefined
    // reference at link time, where the message would not name the cause.
    {
        llvm::StringSet<> deleted;
        for (auto &pi : info)
            for (auto &d : pi.deletedLate)
                deleted.insert(d);
        for (auto &pi : info)
            for (auto &sv : pi.markedSurvivors)
                if (deleted.contains(sv)) {
                    for (auto &f : owned)
                        llvm::sys::fs::remove(f);
                    return llvm::createStringError(
                        std::errc::invalid_argument,
                        "EcoSplit B4: partition %u kept a marked copy of '%s', "
                        "whose owner deleted the body",
                        pi.index, sv.c_str());
                }
    }
    std::vector<GcLeafPartitionReport> reports;
    reports.reserve(N);
    for (auto &pi : info)
        reports.push_back(std::move(pi.gcReport));
    if (auto err = joinPartitionGcLeafReports(reports)) {
        for (auto &f : owned)
            llvm::sys::fs::remove(f);
        return err;
    }
    if (result) {
        result->objectFiles = std::move(paths);
        result->ownedTempFiles = std::move(owned);
    }
    return llvm::Error::success();
}

} // namespace eco
