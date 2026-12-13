//===- JvmStackify.cpp - jvm-stackify: SSA form -> stack form ---------------===//
//
// See JvmStackify.h. One Stackifier per method:
//
//   1. classify values: parameters (entry-block arguments: their own locals),
//      rematerialised values, sunk ops (and every jvm.new, sunk into its
//      jvm.invokespecial_init), per-block emission lists;
//   2. per block, simulate the operand stack to decide which single-use values
//      stay on it;
//   3. give every other used value a local: number the emission positions,
//      compute CFG liveness, scan intervals in order of their start;
//   4. build the stack-form body block by block and replace the old one.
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

bool isConstantOp(Operation *op) {
    return isa<IConstOp, LConstOp, FConstOp, DConstOp, AConstNullOp, LdcStringOp, LdcClassOp, LdcMethodHandleOp,
               LdcMethodTypeOp>(op);
}

class Stackifier {
public:
    explicit Stackifier(MethodOp m) : m(m), ctx(m.getContext()), entry(&m.getBody().front()) {}

    LogicalResult run();

private:
    // ----- Classification -----
    bool isParam(Value v) const {
        auto a = dyn_cast<BlockArgument>(v);
        return a && a.getOwner() == entry;
    }
    bool isRemat(Value v);
    bool isSunk(Operation *op) const { return sunk.contains(op); }
    // The op of the emission list whose operand production evaluates `op` (op itself unless sunk).
    Operation *emitter(Operation *op) const {
        while (isSunk(op)) {
            op = *op->getResult(0).getUsers().begin();
        }
        return op;
    }
    bool emitted(Operation *op) const {
        if (isSunk(op)) {
            return false;
        }
        return op->getNumResults() != 1 || !remat_ops.contains(op);
    }

    void classify();
    void schedule(Block &b);
    // Drops the rematerialised values tried in place that did not stay on the stack.
    void finishSchedule();
    LogicalResult allocate();
    LogicalResult build();

    // ----- Building -----
    // Operand `i` of list op `x`: pushed early (hoisted) or now.
    Value operand(Value v, size_t i, Operation *x, OpBuilder &b) {
        auto it = hoisted.find({x, i});
        if (it != hoisted.end()) {
            return it->second;
        }
        return produce(v, b, x);
    }
    // Pushes `v` as an operand of `consumer` (null inside a rematerialised or sunk tree).
    Value produce(Value v, OpBuilder &b, Operation *consumer = nullptr);
    Operation *cloneWith(OpBuilder &b, Operation *op, ValueRange operands, BlockRange successors);
    Value load(OpBuilder &b, unsigned local, Type t) {
        return LoadOp::create(b, op_loc, t, b.getI32IntegerAttr(static_cast<int32_t>(local)));
    }

    MethodOp m;
    MLIRContext *ctx;
    Block *entry;
    Location op_loc = UnknownLoc::get(m.getContext());

    llvm::DenseMap<Value, bool> remat_memo;          // Rematerialised values.
    llvm::DenseSet<Operation *> remat_ops;           // Their defining ops.
    llvm::DenseSet<Operation *> sunk;                // Ops emitted at their single use.
    llvm::DenseSet<Operation *> tentative;           // Rematerialised ops tried in place first.
    llvm::DenseMap<Block *, std::vector<Operation *>> emit_list; // Per block: the ops emitted in place.
    llvm::DenseSet<Value> stacked;                   // Values passed on the operand stack.
    llvm::DenseMap<Value, unsigned> local_of;        // Value -> local index.
    std::vector<Type> local_types;                   // The locals table.
    llvm::DenseMap<Value, Value> stacked_new;        // Stacked value -> its stack-form value.
    llvm::DenseMap<Value, unsigned> uses_left;       // Stacked multi-use value -> uses not yet emitted.
    /**
     * Something emitted before a list op for a later consumer: the dup of a stacked multi-use value
     * (its copy is the consumer's first operand), or an operand pushed early (it sits below a
     * stacked operand computed after it).
     */
    struct Action {
        enum Kind { Dup, Hoist } kind;
        Value value;          // The value dup'ed or pushed.
        Operation *consumer;  // The op that pops it.
        size_t operand;       // Its operand position there (Hoist).
        bool cancelled;       // Void: a value it relied on left the stack.
    };
    std::vector<Action> actions;
    llvm::DenseMap<Operation *, std::vector<size_t>> before; // List op -> actions emitted before it.
    llvm::DenseMap<Operation *, Value> copy_for;              // Consumer -> the dup'ed copy.
    std::map<std::pair<Operation *, size_t>, Value> hoisted;  // (consumer, operand) -> pushed value.
    llvm::DenseMap<Block *, Block *> new_block;      // Old block -> new block.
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
    // A rematerialised value with one use, by an emitted op of its own block, and not marked
    // jvm.remat (so it stands where its value is needed, as the lowering placed it), is first tried in
    // place: on the operand stack it costs nothing and keeps the lowering's order (an array index
    // pushed before the element is computed). If it cannot stay on the stack it is re-emitted at
    // its use after all (finishSchedule).
    for (Block &b : m.getBody()) {
        for (Operation &op : b) {
            // An op marked jvm.remat is defined away from its uses (a constant where the source
            // defines it) and is always re-emitted at them.
            if (op.getNumResults() != 1 || !remat_ops.contains(&op) || op.hasAttr("jvm.remat")) {
                continue;
            }
            Value r = op.getResult(0);
            if (!r.hasOneUse()) {
                continue;
            }
            Operation *u = *r.getUsers().begin();
            // Not an argument of the superclass constructor call on `this`: that call loads `this`
            // where it stands, so its arguments are produced after it (re-emitted there).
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

// The operand-stack simulation (JvmStackify.h): no reordering, so a single-use value stays on the
// stack exactly when, at its use, the values on the stack above it are gone and it is in place.
void Stackifier::schedule(Block &b) {
    const std::vector<Operation *> &list = emit_list[&b];
    llvm::DenseSet<Operation *> in_list(list.begin(), list.end());
    // A single-use value of this block; or a value whose every use is in this block, by a distinct
    // op, as its first operand (kept on the stack and dup'ed for every use but the last: the
    // `anewarray; dup; ...; aastore; dup; ...` of an array initialiser).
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
        // Every use but the last (in emission order) takes it as its first operand.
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
    llvm::DenseMap<Value, unsigned> left; // Uses of a stacked multi-use value not yet reached.
    std::vector<Value> s;
    llvm::DenseSet<Value> t;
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
    // Multi-use value -> the values that sat on its copies at its earlier uses: if it leaves the
    // stack, they must too (they were pushed after it).
    llvm::DenseMap<Value, llvm::SmallVector<Value, 4>> riders;
    // Multi-use value -> the actions recorded at its earlier uses (its dup, hoisted operands):
    // void if it leaves the stack later.
    llvm::DenseMap<Value, llvm::SmallVector<size_t, 4>> deps;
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
    // Can operand `v` be pushed before list op `at` (earlier than its consumer)? Only if its value
    // exists there: a parameter, a block argument, a value of another block, a rematerialised
    // value, or a local stored by an op before `at`.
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
        // The values x pops, in push order. A constructor call's receiver (a sunk jvm.new) is pushed
        // by x itself, after any stacked operand below it would have to be.
        llvm::SmallVector<Value, 8> ops;
        if (auto g = dyn_cast<GotoOp>(x)) {
            // A goto pushes only what goes into an argument that is read.
            for (auto [i, o] : llvm::enumerate(g.getDestOperands())) {
                if (!g.getDest()->getArgument(static_cast<unsigned>(i)).use_empty()) {
                    ops.push_back(o);
                }
            }
        } else {
            ops.assign(x->getOperands().begin(), x->getOperands().end());
        }
        if (auto init = dyn_cast<InvokeSpecialInitOp>(x); init && isSunk(init.getReceiver().getDefiningOp())) {
            ops.clear(); // Nothing below the receiver can be stacked: the receiver comes first.
            for (Value a : init.getArgs()) {
                if (t.contains(a)) {
                    unstack(a);
                    s.erase(std::find(s.begin(), s.end(), a));
                }
            }
        }
        // The operands on the stack: those still tentatively there, in operand order, that are
        // the top of the stack in that order.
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
        // An operand between stacked ones is pushed just before the next stacked one is computed,
        // if it exists by then; otherwise the stacked operands from there on leave the stack.
        // A stacked operand's evaluation must have left nothing else on the stack (a dup'ed value
        // kept for a later use) for an operand to be pushed before it.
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
        // The first list op whose evaluation pushes x's stacked operands.
        Operation *start = x;
        for (size_t j = 0; j < p; ++j) {
            Operation *ts = tree_start.lookup(ops[st[j]]);
            if (ts && order.lookup(ts) < order.lookup(start)) {
                start = ts;
            }
        }
        // A multi-use value consumed here, not for the last time, is dup'ed before anything else of
        // x is pushed, and stays.
        // x's actions per list op. x consumes after every op already scheduled whose actions share
        // a list op with it (those are nested inside x's operands), so x's go first there.
        llvm::MapVector<Operation *, llvm::SmallVector<size_t, 4>> mine;
        bool keep = false;
        Value kept;
        if (p >= 1 && st[0] == 0 && !ops[0].hasOneUse() && left[ops[0]] > 1 && p > 1 &&
            effective(below.lookup(ops[st[1]])) != ops[0]) {
            // The copy cannot go below the next stacked operand: that operand leaves the stack.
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
            auto &v = before[at];
            v.insert(v.begin(), list_of.begin(), list_of.end());
        }
        s.resize(s.size() - p);
        Value floor = p > 0 ? below.lookup(ops[st[0]]) : (s.empty() ? Value() : s.back());
        if (keep) {
            s.push_back(kept);
        }
        // The superclass constructor call on `this` leaves nothing on the stack: its result (the
        // initialised `this`) is local 0 (allocate).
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
    // Parameters: the first locals, at the descriptor's types (an <init>'s receiver is !jvm.ref<C>
    // in the table even while it is !jvm.uninit<C> as a value).
    for (BlockArgument a : entry->getArguments()) {
        Type t = a.getType();
        if (auto u = dyn_cast<UninitType>(t)) {
            t = RefType::get(ctx, u.getClassName());
        }
        local_of[a] = static_cast<unsigned>(local_types.size());
        local_types.push_back(t);
    }
    // The initialised `this` of an <init> is local 0 again.
    m.walk([&](InvokeSpecialInitOp init) {
        if (isParam(init.getReceiver()) && init.getR()) {
            local_of[init.getR()] = 0;
        }
    });

    // Values that need a local, numbered.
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

    // Uses: where the op that evaluates them is emitted. A value used by a sunk op is read where
    // the sunk tree is evaluated.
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

    // Linear scan: intervals in order of their start; a local is reused by a value of the same type
    // whose interval starts after the previous one ended; the lowest free index first.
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

// Pushes `v` for its consumer: nothing when it is on the stack, else a load, or its defining ops
// again (rematerialised or sunk).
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
            // Not the last use: dup it; the copy is consumed, the original stays below.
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
            // Constructor call on a fresh object: new; dup; arguments; invokespecial (keep).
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
                    // The superclass constructor on `this`: no result on the stack; `this` is local 0.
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
                // The parallel copy into the target's argument locals: push every source, then store
                // in reverse. An argument without a local (never read) takes nothing.
                std::vector<std::pair<Value, unsigned>> pushed;
                size_t k = 0; // Position among the pushed operands (as the schedule counts them).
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
            // A conditional branch falls through to its not-taken successor, which must come next.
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
        // On one class (the driver's per-class tasks, which are themselves the parallelism) the
        // methods go in order: a nested parallel loop would let the waiting task run other classes.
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
