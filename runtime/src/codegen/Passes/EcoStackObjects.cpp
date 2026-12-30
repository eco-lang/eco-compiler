//===- EcoStackObjects.cpp - Objects on a second stack --------------------===//
//
// Places objects that do not outlive a stretch of the function that made them on the object stack
// (allocator/ObjectStack.hpp). The objects keep their heap layout, so their readers do not change. The design follows
// "Heapless Functional Programming" (Kesterton and Brady).
//
//   1  An object may be stored in, or captured by, an object that is on the stack itself.
//   2  An object may be returned if no caller lets it escape. The callee leaves it on the stack, and the caller frees it.
//      A function of which only some callers qualify is cloned, as `<name>$stack`.
//   3  A list that a loop makes, whose cells all stay in the list until the loop ends, may be on the stack.
//
// An allocation that qualifies is marked `eco.on_stack`. Its *segment* is the run of ops in one block from the one that
// holds the allocation to the last one that uses the object. The stack pointer is saved before a segment and restored
// after it. Segments that overlap are merged, so they nest.
//
// The analysis follows *items*. An item (v, path) says that the object may be found in the value `v` at `path`, a
// sequence of fields. The empty path says that `v` is the object. The path element kTail stands for one or more list
// tails. Every op that `follow` does not know is an escape.
//
// The facts are nodes of a graph, computed on demand, from the assumption that nothing escapes to the greatest solution:
//
//   Param(f, i, path)   what `f` does with an object that is at `path` in its argument `i`
//   Site(op)            whether the object that `op` allocates may be on the stack
//   Call(op, k, path)   whether the caller keeps an object that is at `path` in result `k` of the call `op`
//   Ret(f, k, path)     whether every caller of `f` does
//
// A second pass, `eco-stack-objects-lower`, turns the markers of the first into loads and stores of the stack pointer.
//
//===----------------------------------------------------------------------===//

#include "mlir/Dialect/Arith/IR/Arith.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"
#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/Dialect/SCF/IR/SCF.h"
#include "mlir/IR/Builders.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/Pass/Pass.h"

#include "../Passes.h"
#include "../dialect/EcoDialect.h"
#include "../dialect/EcoOps.h"
#include "EcoToLLVMInternal.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/Support/raw_ostream.h"

#include <deque>
#include <map>
#include <set>
#include <vector>

using namespace mlir;
using namespace ::eco;

namespace {

enum Why : uint8_t { None, Dead, Stored, Captured, Returned, Loop, UnknownArg, Kernel, Callee, Self, Deep, Banned, Other };
const char *const whyName[] = {"ok", "dead", "stored", "captured", "returned", "loop", "unknown-arg", "kernel", "callee",
                               "self", "deep", "banned", "other"};
inline bool fails(Why w) { return w != None && w != Dead; }

// Path elements. A field of a record, tuple or constructor is its index.
constexpr unsigned kCapture = 100000, kHead = 200000, kTail = 200001;
constexpr unsigned kAny = 300000;   // One or more elements of any kind; always the last. What is too deep to be told apart.

/// Interned paths. Path 0 is empty.
struct Paths {
    static constexpr unsigned kMax = 4, kAnyPath = 1;
    struct P { unsigned head, rest, len; };
    std::vector<P> all{{0, 0, 0}, {kAny, 0, 1}};
    std::map<std::pair<unsigned, unsigned>, unsigned> ids{{{kAny, 0}, 1}};
    /// `e` followed by `p`.
    unsigned push(unsigned e, unsigned p) {
        if (p == kAnyPath) return p;
        if (e == kTail && p && all[p].head == kTail) return p;
        if (all[p].len == kMax) return kAnyPath;
        auto [it, fresh] = ids.try_emplace({e, p}, all.size());
        if (fresh) all.push_back({e, p, all[p].len + 1});
        return it->second;
    }
    bool starts(unsigned p, unsigned e) const { return p && all[p].head == e; }
    unsigned rest(unsigned p) const { return all[p].rest; }
    unsigned head(unsigned p) const { return all[p].head; }
    bool inList(unsigned p) const { for (; p; p = all[p].rest) if (all[p].head == kHead || all[p].head == kTail) return true; return false; }
    bool inClosure(unsigned p) const { for (; p; p = all[p].rest) if ((all[p].head >= kCapture && all[p].head < kHead) || all[p].head == kAny) return true; return false; }
};

using Slot = std::pair<unsigned, unsigned>;     // A result number and a path.

/// What becomes of one object from one point on.
struct Flow {
    Why why = None;
    std::string what;
    std::set<Slot> returned;            ///< Where the function's results may hold the object.
    bool opened = false;                ///< A capture may be read out of the closure that the object is.
    bool applied = false;               ///< A closure that holds the object may be applied where its function is unknown.
    unsigned minArgs = ~0u;             ///< The fewest arguments of an application of such a closure, or of the object.
    llvm::SetVector<Operation *> uses;  ///< The ops of the function that use it.
    bool sameFacts(const Flow &o) const {
        return why == o.why && returned == o.returned && opened == o.opened && applied == o.applied && minArgs == o.minArgs;
    }
};

struct Fn {
    func::FuncOp op;
    unsigned index = 0;
    bool addressed = false;             ///< Its name is used other than as the callee of a direct call.
    SmallVector<Operation *> calls;     ///< The direct calls of it, also as the function of a known closure.
};

struct Site {
    Operation *op;
    SmallVector<Operation *> uses;
    Block *home = nullptr;
    Operation *first = nullptr, *last = nullptr;    ///< The segment, in `home`.
};

struct EcoStackObjectsPass : PassWrapper<EcoStackObjectsPass, OperationPass<ModuleOp>> {
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(EcoStackObjectsPass)
    StringRef getArgument() const final { return "eco-stack-objects"; }
    StringRef getDescription() const final { return "Objects on a second stack"; }

    ModuleOp mod;
    const bool report;
    explicit EcoStackObjectsPass(bool report) : report(report) {}
    EcoStackObjectsPass(const EcoStackObjectsPass &other) : PassWrapper(other), report(other.report) {}

    llvm::StringMap<Fn> fns;
    SmallVector<StringRef> order;
    Paths paths;
    DenseSet<Operation *> banned;       ///< Allocations, and calls, that may not leave anything on the stack.

    static bool opaque(func::FuncOp f) { return f.isDeclaration() || f->hasAttr("is_kernel"); }
    static bool isVal(Value v) { return isa<ValueType>(v.getType()); }
    static bool isHolder(Value v) {
        return isa<ValueType, eco::Tuple2Type, eco::Tuple3Type, eco::RecordType, eco::CustomType, eco::ConsType>(v.getType());
    }
    static bool isOnce(Operation *op) { return isa<eco::CaseOp, scf::IfOp, scf::IndexSwitchOp>(op); }
    static StringRef calleeName(Operation *op) {
        if (auto c = dyn_cast<eco::CallOp>(op)) return c.getCallee() ? *c.getCallee() : StringRef();
        if (auto c = dyn_cast<func::CallOp>(op)) return c.getCallee();
        return {};
    }
    /// Whether the runtime or kernel function `name` only reads its arguments, during the call.
    static bool kernelBorrows(StringRef name) {
        return name == "eco_token_share" || name == "Elm_Kernel_Utils_equal" || name == "Elm_Kernel_Utils_cmp3" || name == "Elm_Kernel_Utils_compare";
    }

    // ---- The graph of facts ----

    enum Kind : unsigned { Param, SiteN, Call, Ret };
    struct Node {
        Kind kind;
        Fn *fn = nullptr;               // Param, Ret.
        Operation *op = nullptr;        // SiteN, Call.
        unsigned index = 0, path = 0;
        Flow flow;
        bool ok = true;                 // SiteN, Call, Ret: the verdict, with what it depends on.
        bool queued = false, done = false;
        llvm::SetVector<Node *> users;
    };
    std::deque<Node> nodes;
    std::map<std::tuple<unsigned, void *, unsigned, unsigned>, Node *> nodeIds;
    std::vector<Node *> work;
    Node *current = nullptr;

    void enqueue(Node *n) { if (!n->queued) { n->queued = true; work.push_back(n); } }
    Node *node(Kind k, void *key, unsigned index, unsigned path) {
        Node *&n = nodeIds[{k, key, index, path}];
        if (!n) {
            nodes.emplace_back();
            n = &nodes.back();
            n->kind = k; n->index = index; n->path = path;
            if (k == Param || k == Ret) n->fn = static_cast<Fn *>(key); else n->op = static_cast<Operation *>(key);
            enqueue(n);
        }
        if (current) n->users.insert(current);
        return n;
    }

    // ---- Following an object ----

    struct Walk {
        Flow f;
        SmallVector<std::pair<Value, unsigned>> work;
        DenseSet<std::pair<Value, unsigned>> seen;
        SmallVector<std::tuple<eco::PapCreateOp, unsigned, unsigned>> captures; // Closure, capture, path.
        bool foreign = false;   // A closure that some other function made may hold the object.
        void esc(Why w, const Twine &what = "") { if (!fails(f.why)) { f.why = w; f.what = what.str(); } }
    };
    void push(Walk &w, Value v, unsigned path) {
        if (path ? !isHolder(v) : !isVal(v)) return;    // A number holds nothing.
        w.work.push_back({v, path});
    }
    /// The object is at `path` in what is passed as parameter `i` of `callee` by `op`.
    void pass(Walk &w, Fn *callee, unsigned i, unsigned path, Operation *op) {
        if (opaque(callee->op)) {
            if (kernelBorrows(callee->op.getSymName())) { w.f.opened = true; return; }
            w.esc(Kernel, callee->op.getSymName());
            return;
        }
        if (i >= callee->op.getNumArguments()) { w.esc(Other, "arity"); return; }
        Node *n = node(Param, callee, i, path);
        if (fails(n->flow.why)) { w.esc(Callee, callee->op.getSymName() + "#" + Twine(i) + ":" + whyName[n->flow.why] + ":" + n->flow.what); return; }
        w.f.opened |= n->flow.opened;
        w.f.applied |= n->flow.applied;
        w.f.minArgs = std::min(w.f.minArgs, n->flow.minArgs);
        for (auto [k, q] : n->flow.returned) {
            if (k >= op->getNumResults()) continue;
            if (paths.inClosure(q)) w.foreign = true;
            push(w, op->getResult(k), q);
        }
    }
    Fn *known(StringRef name) { auto it = fns.find(name); return it == fns.end() ? nullptr : &it->second; }

    /// Whether `v`, a next value of the loop variable `a`, is `a` or cells put before it. Then no cell is ever dropped,
    /// and the cells that the loop makes are at most as many as the list has in the end.
    static bool keepsAll(Value v, BlockArgument a, int fuel = 32) {
        if (v == a) return true;
        if (!fuel) return false;
        if (auto d = v.getDefiningOp<eco::ListConstructOp>()) return keepsAll(d.getTail(), a, fuel - 1);
        auto r = dyn_cast<OpResult>(v);
        if (!r) return false;
        const unsigned i = r.getResultNumber();
        if (auto f = dyn_cast<scf::ForOp>(r.getOwner())) return grows(f, i) && keepsAll(f.getInitArgs()[i], a, fuel - 1);
        if (auto w = dyn_cast<scf::WhileOp>(r.getOwner())) {
            auto b = dyn_cast<BlockArgument>(w.getConditionOp().getArgs()[i]);
            return b && b.getOwner() == w.getBeforeBody() && grows(w, b.getArgNumber()) &&
                   keepsAll(w.getInits()[b.getArgNumber()], a, fuel - 1);
        }
        if (!isOnce(r.getOwner())) return false;
        for (Region &g : r.getOwner()->getRegions())
            if (!g.empty())
                if (Operation *t = g.back().getTerminator(); isa<eco::YieldOp, scf::YieldOp>(t))
                    if (!keepsAll(t->getOperand(i), a, fuel - 1)) return false;
        return true;
    }
    /// Whether variable `i` of `loop` is a list that the loop only makes longer.
    static bool grows(Operation *loop, unsigned i) {
        if (auto f = dyn_cast<scf::ForOp>(loop)) return keepsAll(f.getBody()->getTerminator()->getOperand(i), f.getRegionIterArgs()[i]);
        auto w = cast<scf::WhileOp>(loop);
        auto args = w.getConditionOp().getArgs();
        for (unsigned j = 0; j < args.size(); ++j)
            if (args[j] == w.getBeforeArguments()[i] && keepsAll(w.getYieldOp().getOperand(i), w.getAfterArguments()[j])) return true;
        return false;
    }

    /// Follows the object that is at `path` in `v`. `site` is the op that made it or got it from a call, or null for a
    /// parameter.
    Flow follow(Value v0, unsigned path, Operation *site) {
        Walk w;
        push(w, v0, path);
        // What a list that only grows holds, and its cells, live as long as the list. So once the object is in one, it may
        // be in the loop's other variables too: no more objects are kept than the list has. Whether it is in one is known
        // only when all else has been followed, so the moves to other variables wait until then.
        llvm::SmallPtrSet<Operation *, 4> kept;
        SmallVector<std::pair<Operation *, std::pair<Value, unsigned>>> waiting;
        bool last = false;
        std::pair<Value, unsigned> item;
        // A move of the object to the next iteration of `loop`, or out of it. `site` is in the loop.
        auto carry = [&](Operation *loop, int k = -1) {
            if (k >= 0) {
                if (grows(loop, k)) kept.insert(loop);
                if (kept.count(loop)) { w.f.uses.insert(loop); return true; }
                if (!last) { waiting.push_back({loop, item}); return false; }
            }
            w.esc(Loop);
            return false;
        };
        auto crosses = [&](Operation *loop) { return site && loop->isProperAncestor(site); };
        auto holder = [&](Operation *op, Value out, unsigned element, unsigned p, bool heap) {
            if (heap) {
                Node *n = node(SiteN, op, 0, 0);
                if (!n->ok) { w.esc(Stored, op->getName().getStringRef() + " that is " + whyName[n->flow.why]); return; }
            }
            push(w, out, paths.push(element, p));
        };
        while (!fails(w.f.why)) {
            if (w.work.empty()) {
                // First those whose loop has turned out to keep the object; when there are none, all the others.
                if (waiting.empty()) break;
                auto now = waiting; waiting.clear();
                const bool any = llvm::any_of(now, [&](auto &x) { return kept.count(x.first); });
                last = !any;
                for (auto &x : now)
                    if (last || kept.count(x.first)) { w.seen.erase(x.second); w.work.push_back(x.second); }
                    else waiting.push_back(x);
                continue;
            }
            item = w.work.pop_back_val();
            const Value a = item.first; const unsigned p = item.second;
            if (!w.seen.insert({a, p}).second) continue;
            for (OpOperand &u : a.getUses()) {
                if (fails(w.f.why)) break;
                Operation *op = u.getOwner();
                const unsigned i = u.getOperandNumber();
                w.f.uses.insert(op);
                auto field = [&](unsigned e) {
                    if (p == Paths::kAnyPath) { push(w, op->getResult(0), 0); push(w, op->getResult(0), p); return; }
                    if (paths.starts(p, e)) push(w, op->getResult(0), paths.rest(p)); };
                auto tail = [&](Value t) {
                    if (p == Paths::kAnyPath) { push(w, t, 0); push(w, t, p); return; }
                    if (!paths.starts(p, kTail)) return;
                    push(w, t, paths.rest(p)); push(w, t, p);
                };
                if (isa<eco::GetTagOp, eco::IsConstantOp, eco::WordTagOp, eco::IsWordOp, eco::CaseOp, eco::ValueEqOp,
                        eco::HashOp, eco::HashWalkOp, eco::UnboxOp, eco::ListNodeKindOp>(op)) continue;
                // A template keeps a chunk's backing, or the node itself if it is a cell, in one variable. The elements of
                // a chunk are read only out of a backing, and nothing here is ever stored in one.
                if (auto l = dyn_cast<eco::SpanLoadOp>(op); l && i == 0 && l.getCursor().getType().getFamily() == eco::SpanFamily::Chunk) continue;
                if (auto l = dyn_cast<eco::SpanCursorOp>(op); l && l.getCursor().getType().getFamily() == eco::SpanFamily::Chunk) continue;
                if (auto l = dyn_cast<eco::SpanLengthOp>(op); l && l.getFamily() == eco::SpanFamily::Chunk) continue;
                if (auto l = dyn_cast<eco::SpanResolveOp>(op); l && l.getFamily() == eco::SpanFamily::Chunk) { push(w, l.getBase(), p); continue; }
                if (isa<eco::ListHeadOp, eco::ListConsHeadOp>(op)) { field(kHead); continue; }
                if (isa<eco::ListTailOp, eco::ListConsTailOp>(op)) { tail(op->getResult(0)); continue; }
                if (auto c = dyn_cast<eco::ListChunkOp>(op)) { tail(c.getNext()); continue; }
                if (auto q = dyn_cast<eco::Tuple2ProjectOp>(op)) { field(q.getField()); continue; }
                if (auto q = dyn_cast<eco::Tuple3ProjectOp>(op)) { field(q.getField()); continue; }
                if (auto q = dyn_cast<eco::RecordProjectOp>(op)) { field(q.getFieldIndex()); continue; }
                if (auto q = dyn_cast<eco::CustomProjectOp>(op)) { field(q.getFieldIndex()); continue; }
                if (auto q = dyn_cast<eco::ProjectClosureOp>(op)) {
                    if (!p && isVal(op->getResult(0))) w.f.opened = true;
                    if (p == Paths::kAnyPath) push(w, op->getResult(0), p);
                    if (p && paths.inClosure(p)) push(w, op->getResult(0), paths.rest(p));   // Whichever capture it is.
                    continue;
                }
                // An aggregate read out of an object holds what is in its fields, not the object.
                if (isa<eco::FromHeapOp>(op)) { if (p) push(w, op->getResult(0), p); continue; }
                if (isa<eco::TagWordOp, eco::UntagOp, arith::SelectOp, eco::HashedValueOp>(op)) { push(w, op->getResult(0), p); continue; }
                if (isa<eco::HashedViewOp>(op) && i == 0) { push(w, op->getResult(0), p); continue; }
                if (isa<eco::ReturnOp, func::ReturnOp>(op)) {
                    if (op->getParentOfType<func::FuncOp>()->hasAttr("eco.caf_memo")) { w.esc(Returned, "constant"); continue; }
                    w.f.returned.insert({i, p});
                } else if (isa<eco::YieldOp, scf::YieldOp>(op)) {
                    Operation *q = op->getParentOp();
                    if (isOnce(q)) {
                        push(w, q->getResult(i), p);
                        w.f.uses.insert(q);
                    } else {
                        if (crosses(q) && !carry(q, i)) continue;
                        if (auto l = dyn_cast<scf::WhileOp>(q)) push(w, l.getBeforeArguments()[i], p);
                        else if (auto l = dyn_cast<scf::ForOp>(q)) { push(w, l.getRegionIterArgs()[i], p); push(w, l.getResult(i), p); }
                        else w.esc(Other, "yield in " + q->getName().getStringRef());
                    }
                } else if (isa<scf::ConditionOp>(op)) {
                    auto l = cast<scf::WhileOp>(op->getParentOp());
                    // An object of the loop's other region came here by a move to the next iteration, decided at the yield.
                    if (i == 0 || (crosses(l) && l.getBefore().isAncestor(site->getParentRegion()) && !carry(l))) continue;
                    push(w, l.getAfterArguments()[i - 1], p); push(w, l.getResult(i - 1), p);
                } else if (auto l = dyn_cast<scf::WhileOp>(op)) push(w, l.getBeforeArguments()[i], p);
                else if (auto l = dyn_cast<scf::ForOp>(op)) {
                    if (i < l.getNumControlOperands()) { w.esc(Other, "for"); continue; }
                    const unsigned k = i - l.getNumControlOperands();
                    push(w, l.getRegionIterArgs()[k], p); push(w, l.getResult(k), p);
                } else if (auto x = dyn_cast<eco::PapExtendOp>(op)) {
                    auto abi = op->getAttrOfType<ArrayAttr>("_capture_abi");
                    auto fe = x.get_fastEvaluator();
                    auto ra = x.getRemainingArity();
                    Fn *target = fe ? known(*fe) : nullptr;
                    const bool direct = abi && ra && *ra == x.getNewargs().size() && target;
                    if (i == 0) {
                        // Applying copies the captures out; with no argument it gives the closure itself back.
                        if (x.getNewargs().empty()) { w.esc(Other, "papExtend()"); continue; }
                        w.f.minArgs = std::min<unsigned>(w.f.minArgs, x.getNewargs().size());
                        if (!p) continue;
                        if (!paths.inClosure(p)) continue;
                        if (ra && *ra != x.getNewargs().size()) { w.esc(Captured, "papExtend"); continue; }
                        if (p == Paths::kAnyPath) { w.esc(Deep, "applied"); continue; }
                        const unsigned c = paths.head(p) - kCapture;
                        if (direct && paths.head(p) >= kCapture && c < abi.size()) pass(w, target, c, paths.rest(p), op);
                        else w.f.applied = true;
                        continue;
                    }
                    if (direct) pass(w, target, abi.size() + i - 1, p, op);
                    else if (ra && *ra != x.getNewargs().size()) w.esc(Captured, "papExtend");
                    else w.esc(UnknownArg);
                } else if (!calleeName(op).empty()) {
                    if (Fn *c = known(calleeName(op))) pass(w, c, i, p, op); else w.esc(Kernel, calleeName(op));
                } else if (isa<eco::CallOp>(op)) {
                    if (i != 0) { w.esc(UnknownArg); continue; }
                    w.f.minArgs = std::min<unsigned>(w.f.minArgs, op->getNumOperands() - 1);
                    if (p && paths.inClosure(p)) w.f.applied = true;
                } else if (auto c = dyn_cast<eco::PapCreateOp>(op)) {
                    Node *n = node(SiteN, op, 0, 0);
                    if (!n->ok) { w.esc(Captured, whyName[n->flow.why]); continue; }
                    w.captures.push_back({c, i, p});
                    push(w, op->getResult(0), paths.push(kCapture + i, p));
                } else if (isa<eco::CustomConstructOp, eco::RecordConstructOp, eco::Tuple2ConstructOp, eco::Tuple3ConstructOp>(op))
                    holder(op, op->getResult(0), i, p, true);
                else if (isa<eco::ListConstructOp>(op)) holder(op, op->getResult(0), i ? kTail : kHead, p, true);
                else if (isa<eco::Tuple2MakeOp, eco::Tuple3MakeOp, eco::RecordMakeOp, eco::CustomMakeOp>(op)) {
                    holder(op, op->getResult(0), i, p, false);
                } else if (isa<eco::ConsMakeOp>(op)) {
                    holder(op, op->getResult(0), i ? kTail : kHead, p, false);
                } else if (isa<eco::ToHeapOp>(op)) {
                    Node *n = node(SiteN, op, 0, 0);
                    if (!n->ok) { w.esc(Stored, "to_heap that is " + Twine(whyName[n->flow.why])); continue; }
                    push(w, op->getResult(0), p);
                } else w.esc(Other, op->getName().getStringRef());
            }
        }
        if (w.f.applied && w.foreign) w.esc(Captured, "applied: made elsewhere");
        // A closure that holds the object is applied somewhere: its function gets the object, and must not let it go.
        for (size_t k = 0; k < w.captures.size() && w.f.applied && !fails(w.f.why); ++k) {
            auto [c, i, p] = w.captures[k];
            Fn *g = known(c.getFunction());
            if (!g || opaque(g->op)) { w.esc(Captured, "unknown function"); break; }
            // Its evaluator may be another function than its fast one; both get the captures first.
            for (StringRef name : {c.getFunction(), c.get_fastEvaluator() ? *c.get_fastEvaluator() : StringRef()}) {
                if (name.empty()) continue;
                Fn *e = known(name);
                if (!e || opaque(e->op) || i >= e->op.getNumArguments()) { w.esc(Captured, "unknown evaluator"); break; }
                Node *n = node(Param, e, i, p);
                if (fails(n->flow.why)) { w.esc(Captured, "applied: " + e->op.getSymName() + ":" + whyName[n->flow.why]); break; }
                if (!n->flow.returned.empty()) { w.esc(Captured, "applied: returned"); break; }
                w.f.minArgs = std::min(w.f.minArgs, n->flow.minArgs);
                w.f.opened |= n->flow.opened;
            }
            if (w.f.minArgs < unsigned(c.getArity() - c.getNumCaptured())) w.esc(Captured, "partly applied");
        }
        if (w.f.why == None && w.f.uses.empty()) w.f.why = Dead;
        if (fails(w.f.why)) { w.f.returned.clear(); w.f.opened = w.f.applied = false; w.f.minArgs = ~0u; }
        return std::move(w.f);
    }

    /// The guard at the end of the object stack is much larger, and so no object can jump over it.
    static constexpr uint64_t kMaxBytes = 4096;

    static uint64_t bytesOf(Operation *op) {
        namespace L = ::eco::detail::layout;
        if (isa<eco::ListConstructOp, eco::Tuple2ConstructOp>(op)) return 24;
        if (isa<eco::Tuple3ConstructOp>(op)) return 32;
        if (auto r = dyn_cast<eco::RecordConstructOp>(op)) return L::recordByteSize(r.getFieldCount());
        if (auto c = dyn_cast<eco::CustomConstructOp>(op)) return L::customByteSize(c.getSize()) + (c.getHashSlot() ? 8 : 0);
        if (auto b = dyn_cast<eco::BoxOp>(op)) return b.getValue().getType().isInteger(1) ? 0 : 16;
        if (auto p = dyn_cast<eco::PapCreateOp>(op)) {
            const uint64_t n = p.getArity();
            if (p.getNumCaptured() == 0 && !op->hasAttr("self_capture_indices") && n <= L::ClosureHdrSlots) return 0;
            return L::ClosureBaseSize + (n + L::extWordsFor(n, L::ClosureHdrSlots)) * 8;
        }
        if (auto h = dyn_cast<eco::ToHeapOp>(op)) {
            Type t = h.getValue().getType();
            if (isa<eco::Tuple2Type, eco::ConsType>(t)) return 24;
            if (isa<eco::Tuple3Type>(t)) return 32;
            if (auto r = dyn_cast<eco::RecordType>(t)) return L::recordByteSize(r.getFields().size());
            if (auto c = dyn_cast<eco::CustomType>(t)) return L::customByteSize(c.getFields().size());
        }
        return 0;
    }

    /// Whether the closure that `op` makes, which holds itself as a capture and does not escape otherwise, does not
    /// escape through that capture. A complete application hands the capture to the function's own parameter, and to
    /// nothing else. A partial one would copy it into a closure on the heap.
    bool selfStays(Operation *op, const Flow &f) {
        auto p = cast<eco::PapCreateOp>(op);
        const unsigned left = p.getArity() - p.getNumCaptured();
        if (f.opened || f.minArgs < left) return false;
        for (StringRef name : {p.getFunction(), p.get_fastEvaluator() ? *p.get_fastEvaluator() : StringRef()}) {
            if (name.empty()) continue;
            Fn *g = known(name);
            if (!g || opaque(g->op)) return false;
            for (int64_t i : op->getAttrOfType<DenseI64ArrayAttr>("self_capture_indices").asArrayRef()) {
                Node *n = node(Param, g, i, 0);
                if (n->flow.why != None && n->flow.why != Dead) return false;
                if (!n->flow.returned.empty() || n->flow.opened || n->flow.minArgs < left) return false;
            }
        }
        return true;
    }

    /// Whether the function that `op` is in may leave on the stack what it returns at the places `r`.
    bool returnable(Operation *op, const std::set<Slot> &r) {
        Fn *g = known(op->getParentOfType<func::FuncOp>().getSymName());
        bool ok = true;
        for (auto [k, q] : r) ok &= node(Ret, g, k, q)->ok;
        return ok;
    }

    void evaluate(Node *n) {
        current = n;
        Flow f; bool ok = true;
        switch (n->kind) {
        case Param: f = follow(n->fn->op.getArgument(n->index), n->path, nullptr); break;
        case SiteN: {
            const uint64_t bytes = bytesOf(n->op);
            if (banned.count(n->op)) f.why = Banned;
            else if (bytes > kMaxBytes) f.why = Other;
            else f = follow(n->op->getResult(0), 0, n->op);
            if (!fails(f.why) && n->op->hasAttr("self_capture_indices") && (!f.returned.empty() || !selfStays(n->op, f))) f.why = Self;
            ok = !fails(f.why) && returnable(n->op, f.returned);
            break;
        }
        case Call:
            if (banned.count(n->op)) f.why = Banned; else f = follow(n->op->getResult(n->index), n->path, n->op);
            // The closure that holds it was made by the callee, so it is not known here what its function does.
            if (!fails(f.why) && f.applied && paths.inClosure(n->path)) { f.why = Captured; f.what = "applied by the caller"; }
            ok = !fails(f.why) && returnable(n->op, f.returned);
            break;
        case Ret:
            ok = !n->fn->addressed && n->fn->op.isPrivate() && !n->fn->op->hasAttr("eco.caf_memo");
            if (ok) for (Operation *c : n->fn->calls) if (!node(Call, c, n->index, n->path)->ok) { ok = false; break; }
            break;
        }
        current = nullptr;
        // Facts only get worse, so that the order of evaluation does not matter and the iteration ends.
        if (n->done) {
            if (fails(n->flow.why) && !fails(f.why)) f = n->flow;
            ok &= n->ok;
        }
        const bool same = n->done && ok == n->ok && f.sameFacts(n->flow);
        n->flow = std::move(f); n->ok = ok;
        const bool initial = !n->done && ok && n->flow.sameFacts(Flow());
        n->done = true;
        if (!same && !initial) for (Node *u : n->users) enqueue(u);
    }
    void solve() { while (!work.empty()) { Node *n = work.back(); work.pop_back(); n->queued = false; evaluate(n); } }

    void index() {
        fns.clear(); order.clear();
        nodes.clear(); nodeIds.clear(); work.clear();
        for (auto f : mod.getOps<func::FuncOp>()) {
            Fn fn; fn.op = f; fn.index = order.size();
            order.push_back(f.getSymName());
            fns[f.getSymName()] = std::move(fn);
        }
        mod.walk([&](Operation *op) {
            if (isa<func::FuncOp>(op)) return;
            const StringRef callee = directCallee(op);
            if (!callee.empty()) if (Fn *g = known(callee)) g->calls.push_back(op);
            for (NamedAttribute a : op->getAttrs()) {
                if (!callee.empty() && a.getName() == (isa<eco::CallOp>(op) ? "callee" : "_fast_evaluator")) continue;
                a.getValue().walk([&](SymbolRefAttr s) { if (Fn *g = known(s.getRootReference().getValue())) g->addressed = true; });
            }
        });
    }

    SmallVector<Operation *> sitesOf(Fn &fn) {
        SmallVector<Operation *> ops;
        if (!opaque(fn.op)) fn.op.walk([&](Operation *op) { if (bytesOf(op)) ops.push_back(op); });
        return ops;
    }

    void analyse() {
        index();
        for (StringRef n : order) for (Operation *op : sitesOf(fns[n])) node(SiteN, op, 0, 0);
        solve();
    }

    // ---- Clones (part 2) ----

    unsigned nClones = 0, nCloneOps = 0, nRedirected = 0;
    static constexpr unsigned kMaxClones = 5000, kMaxCloneOps = 400, kMaxRounds = 6;

    /// The function that `op` calls directly: of an `eco.call`, or of a complete application of a closure whose function
    /// is known, for which the captures are read out of the closure and the function is called.
    static StringRef directCallee(Operation *op) {
        if (auto c = dyn_cast<eco::CallOp>(op)) return c.getCallee() ? *c.getCallee() : StringRef();
        auto p = dyn_cast<eco::PapExtendOp>(op);
        if (!p || !p.get_fastEvaluator() || !op->getAttrOfType<ArrayAttr>("_capture_abi")) return {};
        return p.getRemainingArity() && *p.getRemainingArity() == p.getNewargs().size() ? *p.get_fastEvaluator() : StringRef();
    }
    static void retarget(Operation *op, FlatSymbolRefAttr f) {
        if (auto c = dyn_cast<eco::CallOp>(op)) c.setCalleeAttr(f); else cast<eco::PapExtendOp>(op).set_fastEvaluatorAttr(f);
    }
    static unsigned sizeOf(func::FuncOp f) { unsigned n = 0; f.walk([&](Operation *) { ++n; }); return n; }

    /// Makes a clone of each function that could leave more of its results on the stack if only some of its callers
    /// called it, and lets those call the clone. Returns whether it made any.
    bool cloneSome() {
        DenseMap<Operation *, std::set<Slot>> wanted;
        for (Node &x : nodes) {
            Node *n = &x;
            if ((n->kind != SiteN && n->kind != Call) || n->ok || fails(n->flow.why)) continue;
            auto &w = wanted[n->op->getParentOfType<func::FuncOp>()];
            for (Slot s : n->flow.returned) w.insert(s);
        }
        const size_t before = nClones;
        auto origin = [](StringRef n) { return n.substr(0, n.find("$stack")); };
        for (StringRef name : SmallVector<StringRef>(order)) {
            Fn &g = fns[name];
            auto it = wanted.find(g.op);
            if (it == wanted.end() || nClones >= kMaxClones || g.op->hasAttr("eco.caf_memo") || !g.op.isPrivate()) continue;
            std::set<Slot> all;
            for (Slot s : it->second) if (!node(Ret, &g, s.first, s.second)->ok) all.insert(s);
            if (all.empty()) continue;
            SmallVector<std::pair<Operation *, std::set<Slot>>> able;
            for (Operation *c : g.calls) {
                // Decided in the clone. Nor is a recursion unrolled, one clone calling the next.
                if (origin(c->getParentOfType<func::FuncOp>().getSymName()) == origin(name)) continue;
                std::set<Slot> s;
                for (Slot x : all) if (node(Call, c, x.first, x.second)->ok) s.insert(x);
                if (!s.empty()) able.push_back({c, s});
            }
            solve();    // The questions just asked may have been new.
            SmallVector<std::pair<Operation *, std::set<Slot>>> sure;
            for (auto &[c, s] : able) {
                std::set<Slot> t;
                for (Slot x : s) if (node(Call, c, x.first, x.second)->ok) t.insert(x);
                if (!t.empty()) sure.push_back({c, t});
            }
            if (sure.empty()) continue;
            const unsigned ops = sizeOf(g.op);
            if (ops > kMaxCloneOps) continue;
            llvm::stable_sort(sure, [](auto &a, auto &b) { return a.second.size() > b.second.size(); });
            const std::set<Slot> goal = sure.front().second;
            OpBuilder b(g.op);
            b.setInsertionPointAfter(g.op);
            auto k = cast<func::FuncOp>(b.clone(*g.op));
            std::string kn = (name + "$stack").str();
            for (int i = 2; mod.lookupSymbol(kn); ++i) kn = (name + "$stack" + Twine(i)).str();
            k.setSymName(kn);
            auto sym = FlatSymbolRefAttr::get(b.getContext(), kn);
            for (auto &q : sure)
                if (llvm::all_of(goal, [&](Slot x) { return q.second.count(x); })) { retarget(q.first, sym); ++nRedirected; }
            // A call of itself whose result only comes back to it, at the places that all callers of the clone keep.
            SmallVector<Operation *> from, to;
            g.op.walk([&](Operation *c) { from.push_back(c); });
            k.walk([&](Operation *c) { to.push_back(c); });
            for (auto [c, d] : llvm::zip(from, to)) {
                if (directCallee(d) != name) continue;
                bool ok = true;
                for (Slot x : goal) {
                    Node *q = node(Call, c, x.first, x.second);
                    if (!q->done) solve();
                    ok &= !fails(q->flow.why) && llvm::all_of(q->flow.returned, [&](Slot y) { return goal.count(y); });
                }
                if (ok) retarget(d, sym);
            }
            ++nClones; nCloneOps += ops;
        }
        return nClones != before;
    }

    // ---- Rewriting ----

    llvm::StringSet<> declared;
    void declare(StringRef name, TypeRange args, TypeRange res) {
        if (declared.insert(name).second && !mod.lookupSymbol(name)) {
            OpBuilder d(mod.getContext());
            d.setInsertionPointToEnd(mod.getBody());
            auto f = func::FuncOp::create(d, mod.getLoc(), name, d.getFunctionType(args, res));
            f.setPrivate();
            auto names = [&](TypeRange ts) { SmallVector<StringRef> v; for (Type t : ts) v.push_back(isa<ValueType>(t) ? "value" : "i64"); return d.getStrArrayAttr(v); };
            f->setAttr("is_kernel", d.getBoolAttr(true));
            f->setAttr("eco.logical_param_types", names(args));
            f->setAttr("eco.logical_result_types", names(res));
            f->setAttr("eco.gc_leaf", d.getUnitAttr());
        }
    }
    Operation *call(OpBuilder &b, Location loc, StringRef name, TypeRange res, ValueRange args) {
        declare(name, args.getTypes(), res);
        return eco::CallOp::create(b, loc, res, args, FlatSymbolRefAttr::get(b.getContext(), name), nullptr, nullptr);
    }

    static Block *commonBlock(ArrayRef<Operation *> ops) {
        Block *b = ops.front()->getBlock();
        for (Operation *op : ops) while (!b->findAncestorOpInBlock(*op)) b = b->getParentOp()->getBlock();
        return b;
    }
    struct Seg { Operation *first, *last; SmallVector<Site *> sites; };
    using Segs = llvm::MapVector<Block *, SmallVector<Seg>>;
    static Segs segments(SmallVectorImpl<Site> &sites) {
        Segs m;
        for (Site &s : sites) m[s.home].push_back({s.first, s.last, {&s}});
        for (auto &[b, v] : m) {
            llvm::stable_sort(v, [](const Seg &x, const Seg &y) { return x.first != y.first && x.first->isBeforeInBlock(y.first); });
            SmallVector<Seg> out;
            for (Seg &s : v) {
                if (!out.empty() && !out.back().last->isBeforeInBlock(s.first)) {
                    Seg &o = out.back();
                    if (o.last->isBeforeInBlock(s.last)) o.last = s.last;
                    o.sites.append(s.sites);
                } else out.push_back(s);
            }
            v = std::move(out);
        }
        return m;
    }

    unsigned nSegs = 0, nRaised = 0, nDropped = 0;

    static Operation *loopBetween(Operation *op, Block *home) {
        for (Operation *p = op->getParentOp(); p && p->getBlock() && op->getBlock() != home; p = p->getParentOp()) {
            if (!isOnce(p) && !isa<func::FuncOp>(p)) return p;
            if (p->getBlock() == home) break;
        }
        return nullptr;
    }

    /// Finds the segments of one function. `keep` are the ops that leave an object for the function's caller. Returns
    /// false if something that a loop would pile up has to be banned first; `banned` has grown then.
    bool plan(SmallVectorImpl<Site> &sites, ArrayRef<Operation *> keep, Segs &m) {
        for (Site &s : sites) {
            SmallVector<Operation *> ops = s.uses;
            ops.push_back(s.op);
            s.home = commonBlock(ops);
            s.first = s.last = s.home->findAncestorOpInBlock(*s.op);
            for (Operation *op : ops) {
                Operation *t = s.home->findAncestorOpInBlock(*op);
                if (s.last->isBeforeInBlock(t)) s.last = t;
            }
        }
        bool fine = true;
        // A segment around an op of `keep` cannot be freed before the function returns. What is in it lives as long.
        // In a loop that would pile up, so there the objects of such a segment go to the heap.
        auto drop = [&](Operation *at0, Block *stop, bool inLoopOnly) {
            for (Block *b = at0->getBlock(); b && b != stop; ) {
                Operation *p = b->getParentOp();
                Operation *at = b->findAncestorOpInBlock(*at0);
                if (auto it = m.find(b); it != m.end())
                    for (Seg &g : it->second) {
                        if (!g.first || at->isBeforeInBlock(g.first) || g.last->isBeforeInBlock(at)) continue;
                        bool loop = false;
                        for (Operation *q = b->getParentOp(); q && !isa<func::FuncOp>(q); q = q->getParentOp()) loop |= !isOnce(q);
                        if (loop) { for (Site *t : g.sites) if (t->op != at0 && banned.insert(t->op).second) fine = false; }
                        if (!inLoopOnly) { g.first = nullptr; ++nDropped; }
                    }
                if (isa<func::FuncOp>(p)) break;
                b = p->getBlock();
            }
        };
        // A site whose segment is outside the loop that it is in must not be inside another segment of the loop.
        m = segments(sites);
        for (Site &s : sites) if (loopBetween(s.op, s.home)) drop(s.op, s.home, true);
        for (Operation *k : keep) drop(k, nullptr, true);
        if (!fine) return false;
        for (bool again = true; again;) {
            again = false;
            m = segments(sites);
            for (Site &s : sites) {
                for (Block *b = s.op->getBlock(); b != s.home && !again; b = b->getParentOp()->getBlock()) {
                    Operation *at = b->findAncestorOpInBlock(*s.op);
                    auto it = m.find(b);
                    if (it == m.end()) continue;
                    for (Seg &g : it->second) {
                        if (at->isBeforeInBlock(g.first) || g.last->isBeforeInBlock(at)) continue;
                        for (Site *t : g.sites) {
                            t->home = s.home;
                            t->first = t->last = s.home->findAncestorOpInBlock(*t->op);
                            ++nRaised;
                        }
                        again = true;
                        break;
                    }
                }
                if (again) break;
            }
        }
        for (Operation *k : keep) drop(k, nullptr, false);
        return fine;
    }

    void emit(Segs &m) {
        for (auto &[b, v] : m)
            for (Seg &g : v) {
                if (!g.first) continue;
                ++nSegs;
                OpBuilder p(g.first);
                Value top = call(p, g.first->getLoc(), "__eco_object_stack_save", p.getI64Type(), {})->getResult(0);
                if (g.last->hasTrait<OpTrait::IsTerminator>()) p.setInsertionPoint(g.last); else p.setInsertionPointAfter(g.last);
                call(p, g.last->getLoc(), "__eco_object_stack_restore", {}, top);
            }
    }

    void runOnOperation() override {
        mod = getOperation();
        // Only a whole program can set the stack up.
        if (!mod.lookupSymbol<func::FuncOp>("main")) return;
        unsigned rounds = 0;
        for (analyse(); rounds < kMaxRounds && cloneSome(); ++rounds) analyse();

        // What each function leaves on the stack for its callers: the smallest solution, from the sites up.
        struct Work { SmallVector<Site> sites; SmallVector<Operation *> keep; Segs segs; };
        std::map<StringRef, Work> plans;
        SmallVector<Operation *> placed;
        for (bool fine = false; !fine;) {
            fine = true;
            plans.clear(); placed.clear();
            std::map<StringRef, std::set<Slot>> leaves;
            for (StringRef n : order) for (Operation *op : sitesOf(fns[n])) {
                Node *s = node(SiteN, op, 0, 0);
                if (!s->ok) continue;
                placed.push_back(op);
                leaves[n].insert(s->flow.returned.begin(), s->flow.returned.end());
            }
            for (bool grew = true; grew;) {
                grew = false;
                for (StringRef n : order)
                    for (Operation *c : fns[n].calls) {
                        auto it = leaves.find(n);
                        if (it == leaves.end() || it->second.empty()) break;
                        auto &up = leaves[c->getParentOfType<func::FuncOp>().getSymName()];
                        for (auto [k, q] : std::set<Slot>(it->second)) {
                            Node *x = node(Call, c, k, q);
                            if (!x->done) solve();
                            if (!x->ok) { mod.emitError("eco-stack-objects: a caller of ") << n << " does not keep what it leaves"; return signalPassFailure(); }
                            for (Slot s : x->flow.returned) grew |= up.insert(s).second;
                        }
                    }
            }
            for (Operation *op : placed) {
                Node *s = node(SiteN, op, 0, 0);
                Work &w = plans[op->getParentOfType<func::FuncOp>().getSymName()];
                if (s->flow.returned.empty()) w.sites.push_back({op, llvm::to_vector(s->flow.uses)}); else w.keep.push_back(op);
            }
            for (auto &[n, l] : leaves) {
                if (l.empty()) continue;
                for (Operation *c : fns[n].calls) {
                    Site s{c, {}}; bool up = false;
                    llvm::SetVector<Operation *> uses;
                    for (auto [k, q] : l) {
                        Node *x = node(Call, c, k, q);
                        up |= !x->flow.returned.empty();
                        uses.insert(x->flow.uses.begin(), x->flow.uses.end());
                    }
                    s.uses = llvm::to_vector(uses);
                    Work &w = plans[c->getParentOfType<func::FuncOp>().getSymName()];
                    if (up) w.keep.push_back(c); else w.sites.push_back(std::move(s));
                }
            }
            for (auto &[n, w] : plans) fine &= plan(w.sites, w.keep, w.segs);
            if (!fine) analyse();
        }

        unsigned kept = 0;
        for (Operation *op : placed) op->setAttr("eco.on_stack", UnitAttr::get(op->getContext()));
        for (auto &[n, w] : plans) { kept += w.keep.size(); emit(w.segs); }
        if (!placed.empty()) {
            auto main = mod.lookupSymbol<func::FuncOp>("main");
            OpBuilder b = OpBuilder::atBlockBegin(&main.getBody().front());
            call(b, main.getLoc(), "eco_object_stack_init", {}, {});
            // EcoToLLVM and the lowering below go by this declaration. No segment has made it if all the objects are in
            // functions that nothing calls and that are still in the module.
            declare("__eco_object_stack_save", {}, b.getI64Type());
        }
        if (report)
            llvm::errs() << "[stack-objects] placed=" << placed.size() << " left-to-caller=" << kept << " segments=" << nSegs
                         << " raised=" << nRaised << " dropped=" << nDropped << " clones=" << nClones << " (ops " << nCloneOps
                         << ", calls " << nRedirected << ") rounds=" << rounds << " banned=" << banned.size()
                         << " facts=" << nodes.size() << "\n";
    }
};

/// Turns the markers of the pass above into loads and stores of the stack pointer, the first word of
/// `eco_object_stack`. There is no test for the end of the stack: inaccessible memory follows it.
struct EcoStackObjectsLowerPass : PassWrapper<EcoStackObjectsLowerPass, OperationPass<ModuleOp>> {
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(EcoStackObjectsLowerPass)
    StringRef getArgument() const final { return "eco-stack-objects-lower"; }
    StringRef getDescription() const final { return "Expand the markers of eco-stack-objects"; }
    void getDependentDialects(DialectRegistry &r) const override { r.insert<LLVM::LLVMDialect>(); }

    void runOnOperation() override {
        ModuleOp mod = getOperation();
        constexpr StringLiteral save = "__eco_object_stack_save", restore = "__eco_object_stack_restore",
                                alloc = "__eco_object_stack_alloc", state = "eco_object_stack";
        if (!mod.lookupSymbol(save)) return;
        MLIRContext *ctx = &getContext();
        auto i8 = IntegerType::get(ctx, 8), i64 = IntegerType::get(ctx, 64);
        auto p0 = LLVM::LLVMPointerType::get(ctx), p1 = LLVM::LLVMPointerType::get(ctx, 1);
        OpBuilder d = OpBuilder::atBlockBegin(mod.getBody());
        LLVM::GlobalOp::create(d, mod.getLoc(), LLVM::LLVMArrayType::get(i64, 3), false, LLVM::Linkage::External, state, Attribute());
        SmallVector<LLVM::CallOp> calls;
        mod.walk([&](LLVM::CallOp c) {
            if (c.getCallee() && llvm::is_contained({save, restore, alloc}, *c.getCallee())) calls.push_back(c);
        });
        for (LLVM::CallOp c : calls) {
            OpBuilder b(c);
            Location loc = c.getLoc();
            Value sp = LLVM::AddressOfOp::create(b, loc, p0, state);
            if (*c.getCallee() == save) c.getResult().replaceAllUsesWith(LLVM::LoadOp::create(b, loc, i64, sp, 8));
            else if (*c.getCallee() == restore) LLVM::StoreOp::create(b, loc, c.getArgOperands()[0], sp, 8);
            else {
                Value top = LLVM::LoadOp::create(b, loc, p1, sp, 8);
                Value next = LLVM::GEPOp::create(b, loc, p1, i8, top, ValueRange{c.getArgOperands()[0]});
                LLVM::StoreOp::create(b, loc, next, sp, 8);
                c.getResult().replaceAllUsesWith(top);
            }
            c.erase();
        }
        for (StringRef n : {save, restore, alloc}) if (Operation *f = mod.lookupSymbol(n)) f->erase();
    }
};

} // namespace

std::unique_ptr<Pass> eco::createEcoStackObjectsPass(bool report) { return std::make_unique<EcoStackObjectsPass>(report); }
std::unique_ptr<Pass> eco::createEcoStackObjectsLowerPass() { return std::make_unique<EcoStackObjectsLowerPass>(); }
