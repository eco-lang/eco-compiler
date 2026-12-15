//===- JvmPeephole.cpp - jvm-peephole: local simplifications on SSA form ----===//
//
// See JvmPeephole.h.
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

// The eco runtime's boxing helpers and the unboxing helper that inverts each.
struct BoxPair {
    const char *box;
    const char *unbox;
};
constexpr BoxPair kBoxPairs[] = {
    {"boxInt", "unboxInt"},
    {"boxFloat", "unboxFloat"},
    {"boxChar", "unboxChar"},
    {"boxBool", "unboxBool"},
};

// The helper name when `op` calls eco/runtime/Rt.<name>, else "".
llvm::StringRef rtCall(Operation *op) {
    auto call = dyn_cast<InvokeStaticOp>(op);
    if (!call || call.getCallee().getRootReference().getValue() != "eco/runtime/Rt") {
        return "";
    }
    return call.getCallee().getLeafReference().getValue();
}

// True when `op` is Rt.unbox*(Rt.box*(x)) of a matching pair: it cannot throw.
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

bool isBox(Operation *op) {
    llvm::StringRef n = rtCall(op);
    for (const BoxPair &p : kBoxPairs) {
        if (n == p.box) {
            return true;
        }
    }
    return false;
}

// The parameter letters (O J D C, `?` for any other type) and the result letter of a descriptor, or
// false for a malformed one.
bool descriptorLetters(llvm::StringRef d, std::string &params, char &result) {
    params.clear();
    if (!d.consume_front("(")) {
        return false;
    }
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

// The Rt.box* helper of a letter, and the unboxes that take a box of that kind.
const char *boxOf(char l) { return l == 'J' ? "boxInt" : l == 'D' ? "boxFloat" : l == 'C' ? "boxChar" : ""; }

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

// The twins of a kernel call (owner, name, descriptor), or nullptr. Kernels are external: never a
// class of the module (nor of the generated program's package, whose classes are taken out of the
// module one by one while a jar streams).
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

constexpr int MaxChain = 4;

const KernelTwinTable::Twin *chooseTwin(InvokeStaticOp call, const KernelTwinTable &twins, char forced, int depth);

// Argument `a` can be passed raw as kind `k`: an Rt.box of that kind used only here, or (a chain of
// kernel calls: Array.foldl's inner fold feeding the outer fold's accumulator) the result, used only
// here, of a kernel call that has a twin returning `k` (closures-and-calls.md §14.5, extended to chains).
bool argCancellable(Value a, char k, const KernelTwinTable &twins, int depth) {
    auto def = dyn_cast_or_null<InvokeStaticOp>(a.getDefiningOp());
    if (!def) {
        return false;
    }
    if (def.getCallee().getRootReference().getValue() == "eco/runtime/Rt") {
        // A box of that kind, whatever its other uses: they keep it (a box has no observable identity: no
        // Elm operation and no runtime code compares boxed primitives by reference), this call takes
        // the raw value.
        return def.getCallee().getLeafReference().getValue() == boxOf(k) && def.getArgs().size() == 1;
    }
    return a.hasOneUse() && depth < MaxChain && chooseTwin(def, twins, k, depth + 1) != nullptr;
}

// The twin `call` takes, or nullptr (closures-and-calls.md §14.5): every changed position cancellable, the most
// changed positions, ties by twin name. `forced` (a letter) when the result feeds a twin's argument of
// that kind: the twin must return it.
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

// Rewrites `call` to `twin` and returns the twin call (its result raw when the twin's result is
// primitive). A chained argument is rewritten first. The caller replaces the uses of a changed result.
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
    dead.push_back(call.getOperation()); // Erased by selectTwin, consumers first.
    return t;
}

// Retargets `call` to a twin when one fits (closures-and-calls.md §14.5). Returns the number of calls rewritten.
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
        // Outermost calls first (a call whose result feeds another kernel call is rewritten with it):
        // walk from the last; a call already rewritten as part of a chain is gone.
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
        // unbox(box(x)) -> x.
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
        // checkcast to the operand's own type or to Object.
        if (auto cc = dyn_cast<CheckCastOp>(op)) {
            Type from = cc.getX().getType();
            Type to = cc.getType();
            if (from == to || isRefTo(to, "java/lang/Object")) {
                cc.getResult().replaceAllUsesWith(cc.getX());
                c.checkcasts++;
            }
        }
    }
    // Dead ops, until none is left (erasing one can make its operands' producers dead).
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

class JvmPeepholePass : public PassWrapper<JvmPeepholePass, OperationPass<>> {
public:
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(JvmPeepholePass)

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
        // On one class (the driver's per-class tasks, which are themselves the parallelism) the
        // methods go in order: a nested parallel loop would let the waiting task run other classes.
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
