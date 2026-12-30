//===- JvmPeephole.cpp - jvm-peephole: local simplifications on SSA form ----===//
//
// Most of this file chooses and applies twins. In a chain, whether a call can
// return its result raw depends on the call that uses it, and whether that call
// can take the argument raw depends on the call that produces it. A chain is
// therefore decided as a whole, from its last call back. `chooseTwin` searches
// without changing anything. Where a twin would take the result of another
// kernel call raw, it calls itself for that call, unless the result has other
// uses or the search has gone `MaxChain` calls back. `rewriteTwin` then changes
// the calls. For each chained argument it searches again, because `chooseTwin`
// returns only the twin of the last call. That search may go further back than
// the first, and so may choose a different twin.
//
//===----------------------------------------------------------------------===//

#include "JvmPeephole.h"

#include "llvm/ADT/DenseSet.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/Builders.h"
#include "mlir/IR/Threading.h"
#include "mlir/Interfaces/SideEffectInterfaces.h"

#include <algorithm>
#include <atomic>
#include <vector>

using namespace mlir;

namespace eco::jvm::ir {

namespace {

/// The names of a boxing method of `eco/runtime/Rt` and of the unboxing method that inverts it.
struct BoxPair {
    const char *box;
    const char *unbox;
};
/// The boxing methods for the four kinds of raw value. The choice of twins looks only for the first three.
constexpr BoxPair kBoxPairs[] = {
    {"boxInt", "unboxInt"},
    {"boxFloat", "unboxFloat"},
    {"boxChar", "unboxChar"},
    {"boxBool", "unboxBool"},
};

/// Returns the name of the method if `op` is a static call to `eco/runtime/Rt`, and otherwise an empty string. The text
/// belongs to the MLIR context and is valid as long as the context.
llvm::StringRef rtCall(Operation *op) {
    auto call = dyn_cast<InvokeStaticOp>(op);
    if (!call || call.getCallee().getRootReference().getValue() != "eco/runtime/Rt") {
        return "";
    }
    return call.getCallee().getLeafReference().getValue();
}

/// Returns whether `op` unboxes the result of the boxing method of the same kind. Such an unboxing cannot throw.
bool isUnboxOfBox(Operation *op) {
    llvm::StringRef n = rtCall(op);
    for (const BoxPair &p : kBoxPairs) {
        if (n == p.unbox && op->getNumOperands() == 1) {
            Operation *def = op->getOperand(0).getDefiningOp();
            return def && rtCall(def) == p.box;
        }
    }
    return false;
}

/// Returns whether `op` calls one of the boxing methods of `eco/runtime/Rt`.
bool isBox(Operation *op) {
    llvm::StringRef n = rtCall(op);
    for (const BoxPair &p : kBoxPairs) {
        if (n == p.box) {
            return true;
        }
    }
    return false;
}

/// Reads the method descriptor `d` into the letters that `KernelTwinTable` defines, one for each parameter in `params`
/// and one for the result in `result`.
///
/// Returns false if a parenthesis is missing, a type is cut short, or the result is missing or followed by more text.
/// `params` may then hold some letters, and `result` may not be set. A character that begins no type gives `?` and is
/// not an error.
bool descriptorLetters(llvm::StringRef d, std::string &params, char &result) {
    params.clear();
    if (!d.consume_front("(")) {
        return false;
    }
    // Takes one type off the front of `s` and sets `l` to its letter. Returns false if it is missing or cut short.
    auto one = [](llvm::StringRef &s, char &l) {
        if (s.empty()) {
            return false;
        }
        char c = s.front();
        if (c == 'L') {
            size_t e = s.find(';');
            if (e == llvm::StringRef::npos) {
                return false;
            }
            l = s.take_front(e + 1) == "Ljava/lang/Object;" ? 'O' : '?';
            s = s.drop_front(e + 1);
            return true;
        }
        if (c == '[') {
            size_t i = 0;
            while (i < s.size() && s[i] == '[') {
                ++i;
            }
            llvm::StringRef rest = s.drop_front(i);
            if (!rest.empty() && rest.front() == 'L') {
                size_t e = rest.find(';');
                if (e == llvm::StringRef::npos) {
                    return false;
                }
                s = rest.drop_front(e + 1);
            } else if (!rest.empty()) {
                s = rest.drop_front(1);
            } else {
                return false;
            }
            l = '?';
            return true;
        }
        l = c == 'J' ? 'J' : c == 'D' ? 'D' : c == 'I' ? 'C' : '?';
        s = s.drop_front(1);
        return true;
    };
    while (!d.empty() && d.front() != ')') {
        char l;
        if (!one(d, l)) {
            return false;
        }
        params += l;
    }
    if (!d.consume_front(")")) {
        return false;
    }
    if (d == "V") {
        result = 'V';
        return true;
    }
    return one(d, result) && d.empty();
}

/// Returns the name of the method of `eco/runtime/Rt` that boxes a value of letter `l`, or an empty string if `l` is
/// not `J`, `D` or `C`. The text is a literal.
const char *boxOf(char l) { return l == 'J' ? "boxInt" : l == 'D' ? "boxFloat" : l == 'C' ? "boxChar" : ""; }

/// Returns whether `op` is a call that takes a boxed value and returns its content raw, with letter `l`. That is the
/// `unbox` method of `eco/runtime/Rt` for the kind, or the `result` method of `eco/runtime/Closure`.
bool isUnboxOf(Operation *op, char l) {
    auto call = dyn_cast<InvokeStaticOp>(op);
    if (!call || call.getArgs().size() != 1) {
        return false;
    }
    llvm::StringRef owner = call.getCallee().getRootReference().getValue();
    llvm::StringRef name = call.getCallee().getLeafReference().getValue();
    const char *rt = l == 'J' ? "unboxInt" : l == 'D' ? "unboxFloat" : l == 'C' ? "unboxChar" : "";
    const char *cl = l == 'J' ? "resultJ" : l == 'D' ? "resultD" : l == 'C' ? "resultC" : "";
    return (owner == "eco/runtime/Rt" && name == rt) || (owner == "eco/runtime/Closure" && name == cl);
}

/// Returns the twins of the method that `call` names, or null if it has none. The pointer is valid as long as one from
/// `KernelTwinTable::lookup`.
///
/// A class of the program is not a kernel, whatever the table says. A class found in the module is therefore refused,
/// and so is any name that starts with `eco/program/`: a class that has been detached from its module cannot look up
/// the others.
const std::vector<KernelTwinTable::Twin> *twinRows(InvokeStaticOp call, const KernelTwinTable &twins) {
    if (call.getCallee().getNestedReferences().size() != 1) {
        return nullptr;
    }
    llvm::StringRef owner = call.getCallee().getRootReference().getValue();
    const std::vector<KernelTwinTable::Twin> *rows =
        twins.lookup(owner, call.getCallee().getLeafReference().getValue(), call.getDescriptor());
    if (!rows || owner.starts_with("eco/program/") || lookupModuleClass(call, owner)) {
        return nullptr;
    }
    return rows;
}

/// How many calls back from its start a search for a twin goes, through arguments that other kernel calls produce. An
/// argument produced further back counts as one that cannot be raw. `rewriteTwin` searches again from each producer, so
/// it can go further back than the first search did.
constexpr int MaxChain = 4;

/// Returns the twin that `call` can be changed to, or null if none fits. A twin fits if it differs from the method
/// called in at least one position, and each position that differs can be raw. The twin with the most such positions is
/// chosen, and among equals the first by name. The pointer is valid as long as one from `KernelTwinTable::lookup`.
///
/// `forced` is 0, or the letter that the twin must return because the call that uses the result takes it raw. With 0, a
/// changed result must have an unboxing of its kind as its only use. `depth` is as for `argCancellable`, for `call`.
const KernelTwinTable::Twin *chooseTwin(InvokeStaticOp call, const KernelTwinTable &twins, char forced, int depth);

/// Returns whether the argument `a` of a kernel call can be passed raw with letter `k`: it is a box of that kind, or it
/// is the result of another kernel call that has no other use and has a fitting twin that returns `k`.
///
/// `depth` is how many calls back from the start of the search the call that takes `a` is, 0 being the start. At
/// `MaxChain` only a box is accepted.
bool argCancellable(Value a, char k, const KernelTwinTable &twins, int depth) {
    auto def = dyn_cast_or_null<InvokeStaticOp>(a.getDefiningOp());
    if (!def) {
        return false;
    }
    if (def.getCallee().getRootReference().getValue() == "eco/runtime/Rt") {
        // Other uses of the box do not matter: they keep it, and this call takes the raw value.
        return def.getCallee().getLeafReference().getValue() == boxOf(k) && def.getArgs().size() == 1;
    }
    return a.hasOneUse() && depth < MaxChain && chooseTwin(def, twins, k, depth + 1) != nullptr;
}

const KernelTwinTable::Twin *chooseTwin(InvokeStaticOp call, const KernelTwinTable &twins, char forced, int depth) {
    const std::vector<KernelTwinTable::Twin> *rows = twinRows(call, twins);
    if (!rows) {
        return nullptr;
    }
    std::string orig;
    char orig_r;
    if (!descriptorLetters(call.getDescriptor(), orig, orig_r) || orig.size() != call.getArgs().size()) {
        return nullptr;
    }
    Operation *result_use = nullptr;
    if (call.getR() && call.getR().hasOneUse()) {
        result_use = *call.getR().getUsers().begin();
    }
    const KernelTwinTable::Twin *best = nullptr;
    size_t best_changed = 0;
    for (const KernelTwinTable::Twin &t : *rows) {
        if (t.letters.size() != orig.size()) {
            continue;
        }
        if (forced && t.result != forced) {
            continue;
        }
        size_t changed = 0;
        bool ok = true;
        for (size_t i = 0; ok && i < orig.size(); ++i) {
            if (t.letters[i] == orig[i]) {
                continue;
            }
            ++changed;
            ok = orig[i] == 'O' && argCancellable(call.getArgs()[i], t.letters[i], twins, depth);
        }
        if (ok && t.result != orig_r) {
            ++changed;
            ok = orig_r == 'O' && (forced || (result_use && isUnboxOf(result_use, t.result)));
        }
        // Rows are sorted by twin name: the first of the most changed wins.
        if (ok && changed > best_changed) {
            best = &t;
            best_changed = changed;
        }
    }
    return best;
}

/// Creates a call to `twin` in front of `call` and returns it. `twin` must be what `chooseTwin` returned for `call`.
/// The calls that produce chained arguments are rewritten first, in the same way.
///
/// If the type of the result is unchanged, its uses are moved to the new call. Otherwise the caller must replace them.
/// Adds the number of calls created to `count`. The replaced calls are not erased, but appended to `dead`, each after
/// the calls that produce its arguments.
InvokeStaticOp rewriteTwin(InvokeStaticOp call, const KernelTwinTable::Twin &twin, const KernelTwinTable &twins,
                           unsigned &count, std::vector<Operation *> &dead) {
    std::string orig;
    char orig_r;
    (void)descriptorLetters(call.getDescriptor(), orig, orig_r);
    std::vector<Value> args;
    for (size_t i = 0; i < orig.size(); ++i) {
        Value a = call.getArgs()[i];
        if (twin.letters[i] == orig[i]) {
            args.push_back(a);
            continue;
        }
        auto def = cast<InvokeStaticOp>(a.getDefiningOp());
        if (def.getCallee().getRootReference().getValue() == "eco/runtime/Rt") {
            args.push_back(def.getArgs()[0]);
        } else {
            // Not null: the search that chose `twin` found one here with at most this much depth left.
            const KernelTwinTable::Twin *inner = chooseTwin(def, twins, twin.letters[i], 1);
            args.push_back(rewriteTwin(def, *inner, twins, count, dead).getR());
        }
    }
    OpBuilder b(call);
    Type rt;
    if (call.getR()) {
        rt = twin.result != orig_r ? valueTypeFromDescriptor(call.getContext(), twin.descriptor.substr(
                                                                                     twin.descriptor.find(')') + 1))
                                   : call.getR().getType();
    }
    llvm::StringRef owner = call.getCallee().getRootReference().getValue();
    SymbolRefAttr callee =
        SymbolRefAttr::get(b.getStringAttr(owner), {FlatSymbolRefAttr::get(b.getStringAttr(twin.name))});
    auto t = InvokeStaticOp::create(b, call.getLoc(), rt, callee, b.getStringAttr(twin.descriptor), args,
                                    call.getItfAttr());
    count++;
    if (twin.result == orig_r && call.getR()) {
        call.getR().replaceAllUsesWith(t.getR());
    }
    dead.push_back(call.getOperation());
    return t;
}

/// Changes `call` to a twin if one fits, together with the calls of its chain, and returns the number of calls changed.
/// The ops of the old calls are erased and added to `erased`, whose pointers may only be compared.
/// If the twin returns a raw value for a boxed one, the unboxing that used the result is erased too, but not added.
unsigned selectTwin(InvokeStaticOp call, const KernelTwinTable &twins, llvm::DenseSet<Operation *> &erased) {
    const KernelTwinTable::Twin *best = chooseTwin(call, twins, 0, 0);
    if (!best) {
        return 0;
    }
    std::string orig;
    char orig_r;
    (void)descriptorLetters(call.getDescriptor(), orig, orig_r);
    Operation *result_use = best->result != orig_r ? *call.getR().getUsers().begin() : nullptr;
    unsigned count = 0;
    std::vector<Operation *> dead;
    InvokeStaticOp t = rewriteTwin(call, *best, twins, count, dead);
    if (result_use) {
        result_use->getResult(0).replaceAllUsesWith(t.getR());
        result_use->erase();
    }
    // An op can be erased only when its result is unused, so the calls that use a result go first.
    for (Operation *op : llvm::reverse(dead)) {
        erased.insert(op);
        op->erase();
    }
    return count;
}

} // namespace

bool KernelTwinTable::parse(llvm::StringRef text, std::string &err) {
    size_t line_no = 0;
    while (!text.empty()) {
        auto [line, rest] = text.split('\n');
        text = rest;
        ++line_no;
        if (line.empty() || line.starts_with("#")) {
            continue;
        }
        llvm::SmallVector<llvm::StringRef, 5> f;
        line.split(f, '\t');
        if (f.size() != 5) {
            err = "kernel twins line " + std::to_string(line_no) + ": " + std::to_string(f.size()) +
                  " fields, not 5 (owner, name, descriptor, twin name, twin descriptor)";
            return false;
        }
        Twin t;
        t.name = f[3].str();
        t.descriptor = f[4].str();
        size_t dollar = f[3].rfind('$');
        std::string params, dparams, oparams;
        char dres, ores;
        llvm::StringRef suffix = dollar == llvm::StringRef::npos ? "" : f[3].drop_front(dollar + 1);
        auto [p, r] = suffix.split('_');
        bool ok = dollar != llvm::StringRef::npos && f[3].take_front(dollar) == f[1] && r.size() == 1 &&
                  descriptorLetters(f[4], dparams, dres) && descriptorLetters(f[2], oparams, ores) &&
                  dparams == p && dres == r[0] && oparams.size() == p.size();
        for (size_t i = 0; ok && i < p.size(); ++i) {
            ok = p[i] == oparams[i] || (oparams[i] == 'O' && (p[i] == 'J' || p[i] == 'D' || p[i] == 'C'));
        }
        ok = ok && (r[0] == ores || (ores == 'O' && (r[0] == 'J' || r[0] == 'D' || r[0] == 'C')));
        if (!ok) {
            err = "kernel twins line " + std::to_string(line_no) + ": twin " + f[3].str() + " " + f[4].str() +
                  " does not fit " + f[1].str() + " " + f[2].str() + " (closures-and-calls.md §14.2)";
            return false;
        }
        t.letters = p.str();
        t.result = r[0];
        std::vector<Twin> &v = rows[(f[0] + "\t" + f[1] + "\t" + f[2]).str()];
        v.push_back(std::move(t));
        ++count;
    }
    for (auto &[k, v] : rows) {
        std::sort(v.begin(), v.end(), [](const Twin &a, const Twin &b) { return a.name < b.name; });
    }
    return true;
}

const std::vector<KernelTwinTable::Twin> *KernelTwinTable::lookup(llvm::StringRef owner, llvm::StringRef name,
                                                                  llvm::StringRef descriptor) const {
    auto it = rows.find((owner + "\t" + name + "\t" + descriptor).str());
    return it == rows.end() ? nullptr : &it->second;
}

PeepholeCounts peepholeMethod(MethodOp method, const KernelTwinTable *twins) {
    PeepholeCounts c;
    if (method.getBody().empty() || method.isStackForm()) {
        return c;
    }
    std::vector<Operation *> ops;
    method.walk([&](Operation *op) {
        if (op != method.getOperation()) {
            ops.push_back(op);
        }
    });
    if (twins) {
        std::vector<InvokeStaticOp> calls;
        for (Operation *op : ops) {
            if (auto call = dyn_cast<InvokeStaticOp>(op); call && twins->lookup(call.getCallee().getRootReference().getValue(),
                                                                                call.getCallee().getLeafReference().getValue(),
                                                                                call.getDescriptor())) {
                calls.push_back(call);
            }
        }
        // From the last call to the first, because a chain is found from its last call, and within a block that
        // call comes after those that feed it. A call changed as part of a chain is already gone.
        llvm::DenseSet<Operation *> erased;
        for (InvokeStaticOp call : llvm::reverse(calls)) {
            if (!erased.contains(call.getOperation())) {
                c.twins += selectTwin(call, *twins, erased);
            }
        }
        if (c.twins) {
            ops.clear();
            method.walk([&](Operation *op) {
                if (op != method.getOperation()) {
                    ops.push_back(op);
                }
            });
        }
    }
    for (Operation *op : ops) {
        llvm::StringRef n = rtCall(op);
        for (const BoxPair &p : kBoxPairs) {
            if (n != p.unbox || op->getNumOperands() != 1) {
                continue;
            }
            Operation *def = op->getOperand(0).getDefiningOp();
            if (def && rtCall(def) == p.box && def->getNumOperands() == 1 &&
                def->getOperand(0).getType() == op->getResult(0).getType()) {
                op->getResult(0).replaceAllUsesWith(def->getOperand(0));
                c.box_unbox++;
            }
        }
        // The operand's type may be narrower than `Object`. It is accepted wherever `Object` is, as the operand of a
        // jump too.
        if (auto cc = dyn_cast<CheckCastOp>(op)) {
            Type from = cc.getX().getType();
            Type to = cc.getType();
            if (from == to || isRefTo(to, "java/lang/Object")) {
                cc.getResult().replaceAllUsesWith(cc.getX());
                c.checkcasts++;
            }
        }
    }
    // Repeated because erasing an op can leave the producers of its operands unused, in blocks already passed too.
    for (bool changed = true; changed;) {
        changed = false;
        for (Block &b : method.getBody()) {
            for (Operation &op : llvm::make_early_inc_range(llvm::reverse(b))) {
                if (op.hasTrait<OpTrait::IsTerminator>() || !op.use_empty()) {
                    continue;
                }
                // A checkcast to its operand's type or to Object cannot throw.
                auto cc = dyn_cast<CheckCastOp>(op);
                bool harmless_cast =
                    cc && (cc.getX().getType() == cc.getType() || isRefTo(cc.getType(), "java/lang/Object"));
                if (isOpTriviallyDead(&op) || isBox(&op) || isUnboxOfBox(&op) || harmless_cast) {
                    op.erase();
                    c.dead++;
                    changed = true;
                }
            }
        }
    }
    return c;
}

namespace {

/// The pass `jvm-peephole`, as `createJvmPeepholePass` describes it.
class JvmPeepholePass : public PassWrapper<JvmPeepholePass, OperationPass<>> {
public:
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(JvmPeepholePass)

    /// Creates the pass with the table `twins`, or with none if it is null.
    explicit JvmPeepholePass(std::shared_ptr<const KernelTwinTable> twins) : twins(std::move(twins)) {}

    llvm::StringRef getArgument() const override { return "jvm-peephole"; }
    llvm::StringRef getDescription() const override {
        return "Cancel box/unbox pairs, drop redundant checkcasts and dead pure ops (SSA form)";
    }

    void runOnOperation() override {
        std::vector<MethodOp> methods;
        getOperation()->walk([&](MethodOp m) {
            if (!m.getBody().empty() && !m.isStackForm()) {
                methods.push_back(m);
            }
        });
        // A single class may be processed by a task of a thread pool. If that is the context's pool, waiting for a
        // parallel loop in here could run other tasks of the pool in the middle of this one, so there is no loop.
        if (isa<ModuleOp>(getOperation())) {
            const KernelTwinTable *t = twins.get();
            parallelForEach(&getContext(), methods, [t](MethodOp m) { (void)peepholeMethod(m, t); });
        } else {
            for (MethodOp m : methods) {
                (void)peepholeMethod(m, twins.get());
            }
        }
    }

private:
    std::shared_ptr<const KernelTwinTable> twins;
};

} // namespace

std::unique_ptr<Pass> createJvmPeepholePass(std::shared_ptr<const KernelTwinTable> twins) {
    return std::make_unique<JvmPeepholePass>(std::move(twins));
}

} // namespace eco::jvm::ir
