//===- JvmStackify.cpp - jvm-stackify: SSA form -> stack form ---------------===//
//
// A `Stackifier` converts one method, in four steps. The first three only
// decide, and the last one writes.
//
//   1. `classify` finds the rematerialised and the sunk ops, and gives each block
//      an emission list of the ops to emit in place, called list ops below. The
//      list also has the *tentative* ops: rematerialised constants that are first
//      tried in place.
//   2. `schedule` simulates the operand stack over one block's list and decides
//      which values are stacked. Most of the subtlety of this file is there.
//      `finishSchedule` then takes the tentative ops whose value is not stacked
//      off the lists.
//   3. `allocate` gives the other used values locals. It numbers the positions
//      in the lists, computes which values are live across blocks, and scans the
//      resulting intervals in order of their start.
//   4. `build` writes a new body from the lists and replaces the old one.
//
// The simulation works from the first op of a block to the last and treats a
// candidate as stacked until a use shows that it cannot be. By then, earlier
// decisions may rest on that value, so the simulation records what depends on
// what, and withdraws those decisions with it.
//
// The simulation decides on two kinds of push, each recorded as an `Action`. A
// *dup* copies a value that has later uses. A *hoist* pushes an operand early so
// that it lies below a stacked operand of the same op.
//
//===----------------------------------------------------------------------===//

#include "JvmStackify.h"

#include "mlir/IR/Builders.h"
#include "mlir/IR/Threading.h"
#include "llvm/ADT/BitVector.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/SmallPtrSet.h"

#include <algorithm>
#include <functional>
#include <map>
#include <set>
#include <vector>

using namespace mlir;

namespace eco::jvm::ir {

namespace {

/// Returns whether `op` pushes a constant: a `const` or `ldc` op, or `jvm.aconst_null`.
bool isConstantOp(Operation *op) {
    return isa<IConstOp, LConstOp, FConstOp, DConstOp, AConstNullOp, LdcStringOp, LdcClassOp, LdcMethodHandleOp,
               LdcMethodTypeOp>(op);
}

/// The conversion of one method from SSA form to stack form.
///
/// A `Stackifier` refers to the method and does not own it. The method must have an SSA-form body and must outlive the
/// object. `run` may be called once.
class Stackifier {
public:
    /// Prepares to convert `m`, without changing it. `m` must have a body.
    explicit Stackifier(MethodOp m) : m(m), ctx(m.getContext()), entry(&m.getBody().front()) {}

    /// Converts the method. Success does not mean that the new body satisfies the verifier, as `stackifyMethod` says.
    /// On failure an error has been reported on the method, and its body is unchanged.
    LogicalResult run();

private:
    // ----- Classification -----
    /// Returns whether `v` is a parameter of the method, the receiver included.
    bool isParam(Value v) const {
        auto a = dyn_cast<BlockArgument>(v);
        return a && a.getOwner() == entry;
    }
    /// Returns whether `v` is rematerialised. The answer is remembered, and the op that defines a rematerialised value
    /// is added to `remat_ops`.
    bool isRemat(Value v);
    /// Returns whether `op` is sunk. `op` may be null, which is not. The answer is valid once `classify` has run.
    bool isSunk(Operation *op) const { return sunk.contains(op); }
    /// Returns the op at whose place `op` is evaluated: `op` itself, or for a sunk op the first op that is not sunk
    /// along the chain of single uses.
    Operation *emitter(Operation *op) const {
        while (isSunk(op)) {
            op = *op->getResult(0).getUsers().begin();
        }
        return op;
    }
    /// Returns whether `op` is emitted in place whatever the stack simulation decides, because it is neither sunk nor
    /// rematerialised.
    bool emitted(Operation *op) const {
        if (isSunk(op)) {
            return false;
        }
        return op->getNumResults() != 1 || !remat_ops.contains(op);
    }

    /// Finds the rematerialised, sunk and tentative ops, and fills the emission list of each block.
    void classify();
    /// Decides which values computed in `b` are stacked, and records the dups and hoists that this needs.
    void schedule(Block &b);
    /// Removes from the emission lists the tentative ops whose value is not stacked. They are emitted at their use
    /// instead. Must be called after `schedule` has run on every block.
    void finishSchedule();
    /// Assigns the locals: fills `local_of` and `local_types`. Fails, with an error on the method, if a value that
    /// needs a local has a type that no local can hold, or if a value is used by an op that is not emitted.
    LogicalResult allocate();
    /// Writes the stack-form body from the decisions made and replaces the method's body with it, as its last step.
    /// On failure an error has been reported on the method, and its body is unchanged.
    LogicalResult build();

    // ----- Building -----
    /// Returns the stack-form value for `v`, which is operand `i` of list op `x`. If the operand was not hoisted, it is
    /// pushed now, as `produce` does. For a `jvm.goto`, `i` counts only the operands whose block argument is read.
    Value operand(Value v, size_t i, Operation *x, OpBuilder &b) {
        auto it = hoisted.find({x, i});
        if (it != hoisted.end()) {
            return it->second;
        }
        return produce(v, b, x);
    }
    /// Emits at `b` what is needed for `v` to be the next operand on the stack, and returns the stack-form value for
    /// it. Nothing is needed if `v` is stacked and this is its last use, or if a dup has already made the copy. Returns
    /// a null value if `v`, or a value needed to compute `v` here, is not stacked, has no local, and is neither
    /// rematerialised nor sunk.
    ///
    /// `consumer` is the list op that takes `v` as an operand. It is null if `v` is hoisted, or is an operand of a
    /// rematerialised or sunk op.
    Value produce(Value v, OpBuilder &b, Operation *consumer = nullptr);
    /// Inserts at `b` a copy of `op` with the given operands and successors, without the `jvm.remat` and `jvm.sink`
    /// marks, and returns it. `op` must have no regions. The new op belongs to the block it is inserted in.
    Operation *cloneWith(OpBuilder &b, Operation *op, ValueRange operands, BlockRange successors);
    /// Emits a load of entry `local` of the locals table, as a value of type `t`, and returns the loaded value.
    Value load(OpBuilder &b, unsigned local, Type t) {
        return LoadOp::create(b, op_loc, t, b.getI32IntegerAttr(static_cast<int32_t>(local)));
    }

    // Every `Operation *`, `Block *` and `Value` below belongs to the method's old body, unless its comment says that
    // it is in stack form. Those of the old body are dangling once `build` has succeeded.

    MethodOp m;
    MLIRContext *ctx; ///< The method's context, which outlives it. Never null.
    Block *entry;     ///< The entry block of the old body, whose arguments are the parameters. Never null.
    /// The unknown location, given to the loads, stores, dups, pops and fallthroughs that are inserted.
    Location op_loc = UnknownLoc::get(m.getContext());

    // What `classify` finds
    llvm::DenseMap<Value, bool> remat_memo; ///< The answers `isRemat` has given, false ones included.
    llvm::DenseSet<Operation *> remat_ops;  ///< The ops that define the rematerialised values.
    llvm::DenseSet<Operation *> sunk;
    /// The rematerialised ops that `schedule` first tries to leave in place, with their value stacked.
    llvm::DenseSet<Operation *> tentative;
    /// The list ops of each block, in order. Tentative ops are included until `finishSchedule` removes some.
    llvm::DenseMap<Block *, std::vector<Operation *>> emit_list;

    // Where the other values live, as `schedule` and `allocate` decide
    llvm::DenseSet<Value> stacked;
    llvm::DenseMap<Value, unsigned> local_of; ///< Indexes into `local_types`.
    std::vector<Type> local_types;            ///< The method's `locals` table, parameters first.

    // The progress of `build`
    llvm::DenseMap<Value, Value> stacked_new;  ///< Stacked value -> the stack-form value that now stands for it.
    llvm::DenseMap<Value, unsigned> uses_left; ///< Stacked value -> uses to come. Counted down only if it has several.

    /// A push that is emitted just before a list op. The op that pops it, the consumer, is that op or a later one.
    struct Action {
        /// What is pushed. `Dup` is a copy of a stacked value that has later uses, and becomes the consumer's first
        /// operand. `Hoist` is an operand that must lie below a stacked operand of the consumer.
        enum Kind { Dup, Hoist } kind;
        Value value;         ///< The value copied or pushed.
        Operation *consumer; ///< The list op that pops it. Never null.
        size_t operand;      ///< For `Hoist`, the operand's position, counted as `operand()` does. Otherwise 0.
        bool cancelled;      ///< Set when a value the action relied on turned out not to be stacked.
    };
    std::vector<Action> actions;
    /// List op -> the actions emitted just before it, in order, as indexes into `actions`.
    llvm::DenseMap<Operation *, std::vector<size_t>> before;
    llvm::DenseMap<Operation *, Value> copy_for; ///< Consumer -> the stack-form copy a dup made for it, until used.
    std::map<std::pair<Operation *, size_t>, Value> hoisted; ///< Consumer and operand position -> stack-form value.
    llvm::DenseMap<Block *, Block *> new_block;              ///< Old block -> its stack-form block.
};

bool Stackifier::isRemat(Value v) {
    auto it = remat_memo.find(v);
    if (it != remat_memo.end()) {
        return it->second;
    }
    bool r = false;
    Operation *d = v.getDefiningOp();
    if (d && d->getNumResults() == 1 && d->getNumSuccessors() == 0 && (isConstantOp(d) || d->hasAttr("jvm.remat"))) {
        r = true;
        for (Value o : d->getOperands()) {
            if (!isParam(o) && !isRemat(o)) {
                r = false;
                break;
            }
        }
    }
    remat_memo[v] = r;
    if (r) {
        remat_ops.insert(d);
    }
    return r;
}

void Stackifier::classify() {
    for (Block &b : m.getBody()) {
        for (Operation &op : b) {
            if (op.getNumResults() == 1) {
                (void)isRemat(op.getResult(0));
            }
        }
    }
    for (Block &b : m.getBody()) {
        for (Operation &op : b) {
            if (op.getNumResults() != 1 || remat_ops.contains(&op)) {
                continue;
            }
            Value r = op.getResult(0);
            bool one_local_use = r.hasOneUse() && (*r.getUsers().begin())->getBlock() == &b;
            // A jvm.new is evaluated where its constructor call pushes its receiver.
            if (isa<NewOp>(op) && one_local_use) {
                sunk.insert(&op);
            } else if (op.hasAttr("jvm.sink") && r.hasOneUse() && !isa<NewOp>(*r.getUsers().begin())) {
                sunk.insert(&op);
            }
        }
    }
    // A constant with one use, by a list op of its own block, is first tried in place. If its value can be stacked
    // there, it costs nothing and may lie below operands computed after it, such as an array index pushed before the
    // element is computed.
    for (Block &b : m.getBody()) {
        for (Operation &op : b) {
            // The mark `jvm.remat` asks for the op to be emitted at its uses, so it is not tried in place.
            if (op.getNumResults() != 1 || !remat_ops.contains(&op) || op.hasAttr("jvm.remat")) {
                continue;
            }
            Value r = op.getResult(0);
            if (!r.hasOneUse()) {
                continue;
            }
            Operation *u = *r.getUsers().begin();
            // A constructor call on `this` loads `this` itself, below its arguments, so an argument pushed before the
            // call would be in the wrong place. Only constants are kept out here; a computed argument is not.
            auto super_init = dyn_cast<InvokeSpecialInitOp>(u);
            if (super_init && isParam(super_init.getReceiver())) {
                continue;
            }
            if (u->getBlock() == &b && !isSunk(u) && !(u->getNumResults() == 1 && remat_ops.contains(u))) {
                tentative.insert(&op);
            }
        }
    }
    for (Block &b : m.getBody()) {
        std::vector<Operation *> &list = emit_list[&b];
        for (Operation &op : b) {
            if (emitted(&op) || tentative.contains(&op)) {
                list.push_back(&op);
            }
        }
    }
}

void Stackifier::finishSchedule() {
    for (auto &[b, list] : emit_list) {
        llvm::erase_if(list, [&](Operation *op) {
            return tentative.contains(op) && !stacked.contains(op->getResult(0));
        });
    }
}

// Goes through the list ops in order, keeping the simulated stack `s`. Each op pops those of its operands that can stay
// stacked, and takes the others off the simulated stack for good. Its results are then pushed if they are candidates,
// except the result of a constructor call on `this`. The operands of a `jvm.goto` for block arguments that nothing
// reads are left out of this. A stacked one stays on the stack, which is not handled.
void Stackifier::schedule(Block &b) {
    const std::vector<Operation *> &list = emit_list[&b];
    llvm::DenseSet<Operation *> in_list(list.begin(), list.end());
    // Whether `r` may be stacked at all. Its uses must all be by different list ops of this block. If there are
    // several, each but the last must take `r` as first operand, because the copy is made before the op's other
    // operands are pushed, and must not be a constructor call. An array initialiser has this shape:
    // `anewarray; dup; ...; aastore; dup; ...; aastore`.
    auto candidate = [&](Value r) {
        if (r.use_empty()) {
            return false;
        }
        llvm::SmallPtrSet<Operation *, 8> users;
        for (OpOperand &u : r.getUses()) {
            Operation *o = u.getOwner();
            if (o->getBlock() != &b || !in_list.contains(o) || !users.insert(o).second) {
                return false;
            }
        }
        if (r.hasOneUse()) {
            return true;
        }
        Operation *last = nullptr;
        for (Operation *o : list) {
            if (users.contains(o)) {
                last = o;
            }
        }
        for (OpOperand &u : r.getUses()) {
            if (u.getOwner() != last && (u.getOperandNumber() != 0 || isa<InvokeSpecialInitOp>(u.getOwner()))) {
                return false;
            }
        }
        return true;
    };
    llvm::DenseMap<Value, unsigned> left; // Candidate -> uses to come. Counted down only if it has several.
    std::vector<Value> s;                 // The simulated stack, top last.
    llvm::DenseSet<Value> t; // The values taken to be stacked so far, those already popped included.
    llvm::DenseMap<Operation *, size_t> order;
    for (auto [i, x] : llvm::enumerate(list)) {
        order[x] = i;
    }
    llvm::DenseMap<Value, Operation *> tree_start; // Stacked value -> first op of its evaluation.
    // Stacked value -> the stacked value below where its evaluation started (null: the bottom).
    // Positions shift when values leave the stack; this link does not.
    llvm::DenseMap<Value, Value> below;
    auto effective = [&](Value v) {
        while (v && !t.contains(v)) {
            v = below.lookup(v);
        }
        return v;
    };
    // Multi-use value -> the stacked operands that lay above its copies at its earlier uses. If it turns out not to be
    // stacked, neither are they, because they were to be pushed after it.
    llvm::DenseMap<Value, llvm::SmallVector<Value, 4>> riders;
    // Multi-use value -> the actions recorded at its earlier uses, cancelled if it turns out not to be stacked.
    llvm::DenseMap<Value, llvm::SmallVector<size_t, 4>> deps;
    // Withdraws the decision to stack `v`, and what rests on it. The caller removes `v` from `s`.
    std::function<void(Value)> unstack = [&](Value v) {
        if (!t.erase(v)) {
            return;
        }
        auto it = riders.find(v);
        if (it != riders.end()) {
            llvm::SmallVector<Value, 4> rs = std::move(it->second);
            riders.erase(it);
            for (Value r : rs) {
                unstack(r);
            }
        }
        auto d = deps.find(v);
        if (d != deps.end()) {
            for (size_t a : d->second) {
                actions[a].cancelled = true;
            }
            deps.erase(d);
        }
    };
    // Whether operand `v` can be pushed before list op `at`, that is, whether its value exists there. It does if `v` is
    // a block argument, comes from another block, is rematerialised and not taken to be stacked, or was put in a local
    // by a list op before `at`.
    auto hoistable = [&](Value v, Operation *at) {
        if (isa<BlockArgument>(v)) {
            return true;
        }
        Operation *d = v.getDefiningOp();
        if (d->getBlock() != &b) {
            return true;
        }
        if (isSunk(d)) {
            return false;
        }
        if (remat_ops.contains(d) && !t.contains(v)) {
            return true;
        }
        auto it = order.find(d);
        return it != order.end() && !t.contains(v) && it->second < order.lookup(at);
    };
    for (Operation *x : list) {
        // The operands of x that are considered for the stack, in the order they are pushed.
        llvm::SmallVector<Value, 8> ops;
        if (auto g = dyn_cast<GotoOp>(x)) {
            // `build` pushes nothing for a block argument that is never read, and does not pop a value stacked for one.
            for (auto [i, o] : llvm::enumerate(g.getDestOperands())) {
                if (!g.getDest()->getArgument(static_cast<unsigned>(i)).use_empty()) {
                    ops.push_back(o);
                }
            }
        } else {
            ops.assign(x->getOperands().begin(), x->getOperands().end());
        }
        if (auto init = dyn_cast<InvokeSpecialInitOp>(x); init && isSunk(init.getReceiver().getDefiningOp())) {
            // `build` creates the object as part of x, below the arguments, so no argument can already be stacked.
            ops.clear();
            for (Value a : init.getArgs()) {
                if (t.contains(a)) {
                    unstack(a);
                    s.erase(std::find(s.begin(), s.end(), a));
                }
            }
        }
        // `st` holds the positions of the operands still taken to be stacked, and `p` how many of them, from the first,
        // are the top of the stack in operand order.
        llvm::SmallVector<size_t, 8> st;
        for (size_t i = 0; i < ops.size(); ++i) {
            if (t.contains(ops[i])) {
                st.push_back(i);
            }
        }
        size_t p = std::min(st.size(), s.size());
        for (; p > 0; --p) {
            bool eq = true;
            for (size_t j = 0; j < p && eq; ++j) {
                eq = s[s.size() - p + j] == ops[st[j]];
            }
            if (eq) {
                break;
            }
        }
        // An operand that comes before a stacked one must be pushed before the stacked one is computed. If it does not
        // exist by then, the stacked operands from there on are given up. They are also given up if computing the
        // stacked one leaves something else below it, such as a value kept for a later use, because the early push
        // would then lie below that too.
        size_t base = s.size() - p;
        for (size_t j = 0; j < p; ++j) {
            Operation *ts = tree_start.lookup(ops[st[j]]);
            size_t from = j == 0 ? 0 : st[j - 1] + 1;
            bool ok = true;
            Value under = j == 0 ? (base > 0 ? s[base - 1] : Value()) : ops[st[j - 1]];
            bool contiguous = effective(below.lookup(ops[st[j]])) == under;
            for (size_t i = from; i < st[j] && ok; ++i) {
                ok = contiguous && hoistable(ops[i], ts);
            }
            if (!ok) {
                p = j;
                break;
            }
        }
        for (size_t j = p; j < st.size(); ++j) {
            unstack(ops[st[j]]);
            auto at = std::find(s.begin(), s.end(), ops[st[j]]);
            if (at != s.end()) {
                s.erase(at);
            }
        }
        // The first list op that belongs to computing x, the ops that compute its stacked operands included.
        Operation *start = x;
        for (size_t j = 0; j < p; ++j) {
            Operation *ts = tree_start.lookup(ops[st[j]]);
            if (ts && order.lookup(ts) < order.lookup(start)) {
                start = ts;
            }
        }
        // The new actions of x, by the list op they are emitted before.
        llvm::MapVector<Operation *, llvm::SmallVector<size_t, 4>> mine;
        bool keep = false;
        Value kept;
        if (p >= 1 && st[0] == 0 && !ops[0].hasOneUse() && left[ops[0]] > 1 && p > 1 &&
            effective(below.lookup(ops[st[1]])) != ops[0]) {
            // Something else lies between the value and the next stacked operand, so a copy cannot be placed directly
            // below that operand. All stacked operands but the value itself are given up.
            for (size_t j = 1; j < st.size(); ++j) {
                if (t.contains(ops[st[j]])) {
                    unstack(ops[st[j]]);
                    auto at = std::find(s.begin(), s.end(), ops[st[j]]);
                    if (at != s.end()) {
                        s.erase(at);
                    }
                }
            }
            p = 1;
        }
        if (p >= 1 && st[0] == 0 && !ops[0].hasOneUse() && --left[ops[0]] > 0) {
            // This is not the last use, so x takes a copy, made before its other operands are pushed.
            keep = true;
            kept = ops[0];
            Operation *at = p > 1 ? tree_start.lookup(ops[st[1]]) : x;
            actions.push_back(Action{Action::Dup, kept, x, 0, false});
            mine[at].push_back(actions.size() - 1);
            deps[kept].push_back(actions.size() - 1);
            for (size_t j = 1; j < p; ++j) {
                riders[kept].push_back(ops[st[j]]);
            }
        }
        for (size_t j = 0; j < p; ++j) {
            Operation *ts = tree_start.lookup(ops[st[j]]);
            size_t from = j == 0 ? 0 : st[j - 1] + 1;
            for (size_t i = from; i < st[j]; ++i) {
                actions.push_back(Action{Action::Hoist, ops[i], x, i, false});
                mine[ts].push_back(actions.size() - 1);
                if (keep) {
                    deps[kept].push_back(actions.size() - 1);
                }
            }
        }
        for (auto &[at, list_of] : mine) {
            // The actions already there belong to ops that compute operands of x. What x needs lies below what they
            // push.
            auto &v = before[at];
            v.insert(v.begin(), list_of.begin(), list_of.end());
        }
        s.resize(s.size() - p);
        Value floor = p > 0 ? below.lookup(ops[st[0]]) : (s.empty() ? Value() : s.back());
        if (keep) {
            s.push_back(kept);
        }
        // A constructor call on `this` leaves nothing on the stack, because its result, the initialised `this`, is
        // local 0.
        auto init = dyn_cast<InvokeSpecialInitOp>(x);
        if (!x->hasTrait<OpTrait::IsTerminator>() && !(init && isParam(init.getReceiver()))) {
            for (Value r : x->getResults()) {
                if (candidate(r)) {
                    t.insert(r);
                    s.push_back(r);
                    tree_start[r] = start;
                    below[r] = floor;
                    left[r] = static_cast<unsigned>(std::distance(r.getUses().begin(), r.getUses().end()));
                }
            }
        }
    }
    for (Value v : t) {
        stacked.insert(v);
    }
}

LogicalResult Stackifier::allocate() {
    // The table gives a receiver that is an `!jvm.uninit<C>` parameter as `!jvm.ref<C>`.
    for (BlockArgument a : entry->getArguments()) {
        Type t = a.getType();
        if (auto u = dyn_cast<UninitType>(t)) {
            t = RefType::get(ctx, u.getClassName());
        }
        local_of[a] = static_cast<unsigned>(local_types.size());
        local_types.push_back(t);
    }
    // A constructor called on `this` initialises the object in place, so the initialised `this` is still local 0.
    m.walk([&](InvokeSpecialInitOp init) {
        if (isParam(init.getReceiver()) && init.getR()) {
            local_of[init.getR()] = 0;
        }
    });

    // The values that need a local. `id` and the arrays below number them by their place in `vals`.
    std::vector<Value> vals;
    llvm::DenseMap<Value, unsigned> id;
    auto need = [&](Value v) {
        if (local_of.count(v) || stacked.contains(v) || isRemat(v)) {
            return;
        }
        if (Operation *d = v.getDefiningOp(); d && isSunk(d)) {
            return;
        }
        if (v.use_empty()) {
            return;
        }
        id[v] = static_cast<unsigned>(vals.size());
        vals.push_back(v);
    };
    for (Block &b : m.getBody()) {
        if (&b != entry) {
            for (BlockArgument a : b.getArguments()) {
                need(a);
            }
        }
        for (Operation *x : emit_list[&b]) {
            for (Value r : x->getResults()) {
                need(r);
            }
        }
    }
    size_t n = vals.size();

    // Positions: block start, each emitted op, block end.
    llvm::DenseMap<Block *, std::pair<unsigned, unsigned>> span;
    llvm::DenseMap<Operation *, unsigned> pos;
    unsigned next = 0;
    std::vector<Block *> blocks;
    for (Block &b : m.getBody()) {
        blocks.push_back(&b);
        unsigned start = next++;
        for (Operation *x : emit_list[&b]) {
            pos[x] = next++;
        }
        span[&b] = {start, next++};
    }
    std::vector<unsigned> lo(n, ~0u), hi(n, 0);
    auto touch = [&](unsigned i, unsigned p) {
        lo[i] = std::min(lo[i], p);
        hi[i] = std::max(hi[i], p);
    };

    // A value used by a sunk op is read where the sunk op is evaluated, so that is where its use counts.
    size_t nb = blocks.size();
    llvm::DenseMap<Block *, size_t> bidx;
    for (size_t i = 0; i < nb; ++i) {
        bidx[blocks[i]] = i;
    }
    std::vector<llvm::BitVector> use(nb, llvm::BitVector(n)), def(nb, llvm::BitVector(n));
    for (size_t i = 0; i < n; ++i) {
        Value v = vals[i];
        Block *db = isa<BlockArgument>(v) ? cast<BlockArgument>(v).getOwner() : v.getDefiningOp()->getBlock();
        unsigned dp = isa<BlockArgument>(v) ? span[db].first : pos[v.getDefiningOp()];
        touch(static_cast<unsigned>(i), dp);
        def[bidx[db]].set(i);
        for (OpOperand &u : v.getUses()) {
            Operation *e = emitter(u.getOwner());
            auto it = pos.find(e);
            if (it == pos.end()) {
                return m.emitOpError() << "jvm-stackify: a value is used by an op that is not emitted";
            }
            touch(static_cast<unsigned>(i), it->second);
            Block *ub = e->getBlock();
            if (ub != db) {
                use[bidx[ub]].set(i);
            }
        }
    }
    // Liveness to a fixed point (blocks in reverse layout order).
    std::vector<llvm::BitVector> live_in(nb, llvm::BitVector(n)), live_out(nb, llvm::BitVector(n));
    for (bool changed = true; changed;) {
        changed = false;
        for (size_t bi = nb; bi-- > 0;) {
            Block *b = blocks[bi];
            llvm::BitVector out(n);
            for (Block *s : b->getSuccessors()) {
                out |= live_in[bidx[s]];
            }
            llvm::BitVector in = out;
            in.reset(def[bi]);
            in |= use[bi];
            if (out != live_out[bi] || in != live_in[bi]) {
                live_out[bi] = std::move(out);
                live_in[bi] = std::move(in);
                changed = true;
            }
        }
    }
    for (size_t bi = 0; bi < nb; ++bi) {
        for (unsigned i : live_in[bi].set_bits()) {
            touch(i, span[blocks[bi]].first);
        }
        for (unsigned i : live_out[bi].set_bits()) {
            touch(i, span[blocks[bi]].second);
        }
    }

    // A linear scan. Intervals include both ends, so a local is free again only for an interval that starts after the
    // previous one ended. Of the free locals that have the value's type, the one with the lowest index is taken.
    std::vector<unsigned> order(n);
    for (unsigned i = 0; i < n; ++i) {
        order[i] = i;
    }
    std::stable_sort(order.begin(), order.end(), [&](unsigned a, unsigned b) { return lo[a] < lo[b]; });
    struct Active {
        unsigned end;
        unsigned local;
    };
    std::vector<Active> active;
    std::map<std::string, std::set<unsigned>> free_locals;
    auto key = [&](Type t) {
        std::string s;
        llvm::raw_string_ostream os(s);
        os << t;
        return s;
    };
    for (unsigned i : order) {
        for (size_t a = 0; a < active.size();) {
            if (active[a].end < lo[i]) {
                free_locals[key(local_types[active[a].local])].insert(active[a].local);
                active[a] = active.back();
                active.pop_back();
            } else {
                ++a;
            }
        }
        Type t = vals[i].getType();
        if (!isValueType(t)) {
            return m.emitOpError() << "jvm-stackify: a value of type " << t << " needs a local";
        }
        auto &pool = free_locals[key(t)];
        unsigned l;
        if (!pool.empty()) {
            l = *pool.begin();
            pool.erase(pool.begin());
        } else {
            l = static_cast<unsigned>(local_types.size());
            local_types.push_back(t);
        }
        local_of[vals[i]] = l;
        active.push_back(Active{hi[i], l});
    }
    return success();
}

Operation *Stackifier::cloneWith(OpBuilder &b, Operation *op, ValueRange operands, BlockRange successors) {
    NamedAttrList attrs(op->getDiscardableAttrDictionary());
    attrs.erase("jvm.remat");
    attrs.erase("jvm.sink");
    Operation *c = Operation::create(op->getLoc(), op->getName(), op->getResultTypes(), operands, std::move(attrs),
                                     op->getPropertiesStorage(), successors, /*numRegions=*/0);
    b.insert(c);
    return c;
}

Value Stackifier::produce(Value v, OpBuilder &b, Operation *consumer) {
    if (stacked.contains(v)) {
        Value cur = stacked_new.lookup(v);
        if (!v.hasOneUse() && consumer) {
            if (Value c = copy_for.lookup(consumer)) {
                --uses_left[v];
                copy_for.erase(consumer);
                return c;
            }
        }
        if (!v.hasOneUse() && --uses_left[v] > 0) {
            // Not the last use: the copy on top is consumed, and the original stays below it.
            auto d = DupOp::create(b, op_loc, cur.getType(), cur.getType(), cur);
            stacked_new[v] = d.getA();
            return d.getB();
        }
        return cur;
    }
    auto lit = local_of.find(v);
    if (lit != local_of.end()) {
        return load(b, lit->second, v.getType());
    }
    Operation *d = v.getDefiningOp();
    if (!d || (!isRemat(v) && !isSunk(d))) {
        return Value();
    }
    llvm::SmallVector<Value, 4> ops;
    for (Value o : d->getOperands()) {
        Value p = produce(o, b);
        if (!p) {
            return Value();
        }
        ops.push_back(p);
    }
    return cloneWith(b, d, ops, {})->getResult(0);
}

LogicalResult Stackifier::build() {
    Region body;
    std::vector<Block *> order;
    for (Block &b : m.getBody()) {
        Block *nb = new Block();
        body.push_back(nb);
        new_block[&b] = nb;
        order.push_back(&b);
    }
    OpBuilder b(ctx);
    for (Block *old : order) {
        Block *nb = new_block[old];
        b.setInsertionPointToEnd(nb);
        for (Operation *x : emit_list[old]) {
            if (auto it = before.find(x); it != before.end()) {
                for (size_t ai : it->second) {
                    const Action &a = actions[ai];
                    if (a.cancelled) {
                        continue;
                    }
                    if (a.kind == Action::Dup) {
                        if (!stacked.contains(a.value)) {
                            continue;
                        }
                        Value cur = stacked_new.lookup(a.value);
                        auto d = DupOp::create(b, op_loc, cur.getType(), cur.getType(), cur);
                        stacked_new[a.value] = d.getA();
                        copy_for[a.consumer] = d.getB();
                    } else {
                        Value p = produce(a.value, b);
                        if (!p) {
                            return m.emitOpError() << "jvm-stackify: cannot push an operand early";
                        }
                        hoisted[{a.consumer, a.operand}] = p;
                    }
                }
            }
            // A constructor pops its receiver and returns nothing, so the new object is duplicated first. The copy that
            // is left on the stack becomes the initialised object.
            if (auto init = dyn_cast<InvokeSpecialInitOp>(x)) {
                Operation *n = init.getReceiver().getDefiningOp();
                if (n && isSunk(n)) {
                    Value u = cloneWith(b, n, {}, {})->getResult(0);
                    auto d = DupOp::create(b, op_loc, u.getType(), u.getType(), u);
                    llvm::SmallVector<Value, 8> args{d.getA(), d.getB()};
                    for (Value a : init.getArgs()) {
                        Value p = produce(a, b, x);
                        if (!p) {
                            return m.emitOpError() << "jvm-stackify: cannot push a constructor argument";
                        }
                        args.push_back(p);
                    }
                    auto c = InvokeSpecialInitOp::create(b, x->getLoc(), init.getR().getType(), d.getA(), d.getB(),
                                                         ValueRange(args).drop_front(2), init.getCtor(),
                                                         init.getDescriptor());
                    Value r = c.getR();
                    Value old_r = init.getR();
                    if (stacked.contains(old_r)) {
                        stacked_new[old_r] = r;
                        uses_left[old_r] =
                            static_cast<unsigned>(std::distance(old_r.getUses().begin(), old_r.getUses().end()));
                    } else if (auto it = local_of.find(old_r); it != local_of.end()) {
                        StoreOp::create(b, op_loc, r, b.getI32IntegerAttr(static_cast<int32_t>(it->second)));
                    } else {
                        PopOp::create(b, op_loc, r);
                    }
                    continue;
                }
                if (isParam(init.getReceiver())) {
                    // No copy of `this` is kept on the stack, because the initialised object is in local 0.
                    llvm::SmallVector<Value, 8> args;
                    args.push_back(load(b, 0, init.getReceiver().getType()));
                    for (Value a : init.getArgs()) {
                        Value p = produce(a, b, x);
                        if (!p) {
                            return m.emitOpError() << "jvm-stackify: cannot push a constructor argument";
                        }
                        args.push_back(p);
                    }
                    InvokeSpecialInitOp::create(b, x->getLoc(), Type(), Value(), args[0], ValueRange(args).drop_front(),
                                                init.getCtor(), init.getDescriptor());
                    continue;
                }
                return m.emitOpError() << "jvm-stackify: a constructor call whose receiver is neither a jvm.new of "
                                          "its block nor the method's receiver";
            }
            if (auto g = dyn_cast<GotoOp>(x)) {
                Block *target = g.getDest();
                // All sources are pushed before the first store, so no store can overwrite a source. An argument that
                // is never read has no local, and its operand is skipped. If that operand is stacked, nothing pops it.
                std::vector<std::pair<Value, unsigned>> pushed;
                size_t k = 0; // The position among the pushed operands, as `schedule` counts them.
                for (auto [i, o] : llvm::enumerate(g.getDestOperands())) {
                    auto dest = local_of.find(target->getArgument(static_cast<unsigned>(i)));
                    if (dest == local_of.end()) {
                        continue;
                    }
                    Value p = operand(o, k++, x, b);
                    if (!p) {
                        return m.emitOpError() << "jvm-stackify: cannot push a goto operand";
                    }
                    pushed.emplace_back(p, dest->second);
                }
                for (size_t i = pushed.size(); i-- > 0;) {
                    StoreOp::create(b, op_loc, pushed[i].first, b.getI32IntegerAttr(static_cast<int32_t>(pushed[i].second)));
                }
                Block *nt = new_block[target];
                if (nb->getNextNode() == nt) {
                    FallthroughOp::create(b, op_loc, nt);
                } else {
                    GotoOp::create(b, x->getLoc(), ValueRange{}, nt);
                }
                continue;
            }
            llvm::SmallVector<Value, 8> ops;
            for (auto [i, o] : llvm::enumerate(x->getOperands())) {
                Value p = operand(o, i, x, b);
                if (!p) {
                    return m.emitOpError() << "jvm-stackify: cannot push an operand of " << x->getName();
                }
                ops.push_back(p);
            }
            llvm::SmallVector<Block *, 4> succs;
            for (Block *s : x->getSuccessors()) {
                succs.push_back(new_block[s]);
            }
            // Stack form requires the not-taken successor of a conditional branch to be the next block.
            bool conditional = isa<IfOp, IfICmpOp, IfACmpOp, IfNullOp, IfNonNullOp>(x);
            if (conditional && nb->getNextNode() != succs[1]) {
                Block *hop = new Block();
                body.getBlocks().insertAfter(Region::iterator(nb), hop);
                OpBuilder hb(ctx);
                hb.setInsertionPointToEnd(hop);
                GotoOp::create(hb, x->getLoc(), ValueRange{}, succs[1]);
                succs[1] = hop;
            }
            Operation *c = cloneWith(b, x, ops, succs);
            for (auto [r, nr] : llvm::zip(x->getResults(), c->getResults())) {
                if (stacked.contains(r)) {
                    stacked_new[r] = nr;
                    uses_left[r] = static_cast<unsigned>(std::distance(r.getUses().begin(), r.getUses().end()));
                } else if (auto it = local_of.find(r); it != local_of.end()) {
                    StoreOp::create(b, op_loc, nr, b.getI32IntegerAttr(static_cast<int32_t>(it->second)));
                } else if (r.use_empty()) {
                    PopOp::create(b, op_loc, nr);
                } else {
                    return m.emitOpError() << "jvm-stackify: a result is neither stacked nor in a local";
                }
            }
        }
    }
    llvm::SmallVector<Attribute> table;
    for (Type t : local_types) {
        table.push_back(TypeAttr::get(t));
    }
    m.getBody().takeBody(body);
    m.setStack(true);
    m.setLocalsAttr(ArrayAttr::get(ctx, table));
    return success();
}

LogicalResult Stackifier::run() {
    classify();
    for (Block &b : m.getBody()) {
        schedule(b);
    }
    finishSchedule();
    if (failed(allocate())) {
        return failure();
    }
    return build();
}

/// The pass `jvm-stackify`, as `createJvmStackifyPass` describes it.
class JvmStackifyPass : public PassWrapper<JvmStackifyPass, OperationPass<>> {
public:
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(JvmStackifyPass)

    llvm::StringRef getArgument() const override { return "jvm-stackify"; }
    llvm::StringRef getDescription() const override { return "Take SSA-form jvm methods to stack form"; }

    void runOnOperation() override {
        std::vector<MethodOp> methods;
        getOperation()->walk([&](MethodOp mo) {
            if (!mo.getBody().empty() && !mo.isStackForm()) {
                methods.push_back(mo);
            }
        });
        // Anything smaller than a module may be one of several tasks on the context's thread pool. A parallel loop here
        // could make this task run other pending tasks of the pool while it waits, so the methods go in order.
        if (isa<ModuleOp>(getOperation())) {
            if (failed(failableParallelForEach(&getContext(), methods,
                                               [](MethodOp mo) { return stackifyMethod(mo); }))) {
                signalPassFailure();
            }
            return;
        }
        for (MethodOp mo : methods) {
            if (failed(stackifyMethod(mo))) {
                signalPassFailure();
            }
        }
    }
};

} // namespace

LogicalResult stackifyMethod(MethodOp method) {
    if (method.getBody().empty() || method.isStackForm()) {
        return success();
    }
    return Stackifier(method).run();
}

std::unique_ptr<Pass> createJvmStackifyPass() { return std::make_unique<JvmStackifyPass>(); }

} // namespace eco::jvm::ir
