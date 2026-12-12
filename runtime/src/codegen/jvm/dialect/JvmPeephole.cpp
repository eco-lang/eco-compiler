//===- JvmPeephole.cpp - jvm-peephole: local simplifications on SSA form ----===//
//
// See JvmPeephole.h.
//
//===----------------------------------------------------------------------===//

#include "JvmPeephole.h"

#include "mlir/IR/Threading.h"
#include "mlir/Interfaces/SideEffectInterfaces.h"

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

} // namespace

PeepholeCounts peepholeMethod(MethodOp method) {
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
            parallelForEach(&getContext(), methods, [](MethodOp m) { (void)peepholeMethod(m); });
        } else {
            for (MethodOp m : methods) {
                (void)peepholeMethod(m);
            }
        }
    }
};

} // namespace

std::unique_ptr<Pass> createJvmPeepholePass() { return std::make_unique<JvmPeepholePass>(); }

} // namespace eco::jvm::ir
