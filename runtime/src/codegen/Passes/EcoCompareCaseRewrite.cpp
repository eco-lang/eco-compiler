//===- EcoCompareCaseRewrite.cpp - compare -> branch peephole -------------===//
//
// `case compare a b of LT -> ...; EQ -> ...; GT -> ...` needs to know how `a` and `b` are ordered, but not the `Order`
// value that `compare` returns. This pass rewrites such code to branch on the comparison directly, so that the value is
// never built.
//
// The code reaches the pass as two ops. The first, the producer, is a three-way compare that gives an `Order`:
// `eco.int.cmp_order`, `eco.float.cmp_order`, `eco.char.cmp_order`, `eco.string.cmp_order`, or a call to
// `Elm_Kernel_Utils_compare`, which compares values of any comparable type. The compiler also compares many tuples and
// lists inline, and turns the sign it finds into an `Order` with an `eco.int.cmp_order` against 0. The second is an
// `eco.case` of kind "ctor", which branches on the constructor tag:
//
//     %o   = eco.int.cmp_order %a, %b
//     %r:N = eco.case %o : !eco.value [0, 1, 2] {case_kind = "ctor"}
//              { LT }, { EQ }, { GT }
//
// Lowered as it stands, the pair makes at least one runtime call to get the `Order`, and then reads the tag back from
// it. The pass replaces it with two tests and nested Bool cases:
//
//     %isLt = <lt test>
//     %isGt = <gt test>
//     %r:N  = eco.case %isLt : i1 [1, 0] {case_kind = "bool"}
//               { LT }
//               { %q:N = eco.case %isGt : i1 [1, 0] {case_kind = "bool"}
//                          { GT }
//                          { EQ }
//                 eco.yield %q }
//
// EQ is what remains when both tests fail, so the two tests alone must agree with the order the producer gives:
//
//   - Int and Char use their own less-than and greater-than ops.
//   - Float uses the total order of `compare`, in which NaN equals NaN and is above every number, and -0 equals +0. The
//     Float less-than and greater-than ops are false for NaN, so each test has a second part for it. The lowering of
//     `eco.float.cmp_order` in EcoToLLVMArith.cpp makes the same tests, and the two must change together.
//   - Strings, and values compared by the kernel call, use a three-way compare that returns an i64 instead of an
//     `Order`: `eco.string.cmp3`, or a call to `Elm_Kernel_Utils_cmp3`. Only the sign of that number means anything,
//     so it is tested against 0 and never against -1 or 1.
//
// A pair is rewritten only if the case is the one use of the `Order`, has exactly one alternative for each of the three
// tags, and has no aggregate result. Any other producer is left alone.
//
// `ECO_CMPCASE` set to a non-empty value other than `0` makes the pass print a line to stderr with the number of
// producers it rewrote and the number it left.
//
//===----------------------------------------------------------------------===//

#include "mlir/Pass/Pass.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/Builders.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"
#include "mlir/Dialect/Arith/IR/Arith.h"

#include "../dialect/EcoDialect.h"
#include "../dialect/EcoOps.h"
#include "../Passes.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdlib>

using namespace mlir;
using namespace ::eco;

namespace {

/// The constructor tags of `Basics.Order`, which follow the order in which the type declares its constructors. They
/// must equal the tags the compiler gives them and the `ORDER_` constants in elm-kernel's Utils.cpp. Nothing in this
/// file checks that.
enum : int64_t { kOrderLT = 0, kOrderEQ = 1, kOrderGT = 2 };

/// Returns whether the pass is to run: true unless `ECO_CMPCASE` is exactly `0`. The variable is read at the first
/// call, and the answer is kept for the rest of the process.
bool cmpCaseEnabled() {
    static const bool on = [] {
        const char *e = ::getenv("ECO_CMPCASE");
        return !(e && e[0] == '0' && e[1] == '\0');
    }();
    return on;
}

/// Returns whether `ECO_CMPCASE` is set to a non-empty value, `0` included, which asks for the line of counts. Unlike
/// `cmpCaseEnabled`, it reads the variable at each call.
bool cmpCaseNamed() {
    const char *e = ::getenv("ECO_CMPCASE");
    return e && *e;
}

/// The kind of comparison that produced an `Order`, which decides the tests that replace it. `BoxedKernel` is a call to
/// `Elm_Kernel_Utils_compare`.
enum class ProducerKind { Int, Float, Char, String, BoxedKernel };

/// An op that produces an `Order`, with the two values it compares. `matchProducer` fills it in; until then `op` and
/// `kind` are uninitialized.
///
/// `op` refers to an op of the module being rewritten, and must not be used once that op is erased.
struct Producer {
    Operation *op;
    Value lhs;
    Value rhs;
    ProducerKind kind;
};

/// Returns whether `op` is an `Order` producer that this pass knows, and if so describes it in `out`. Otherwise `out`
/// is unchanged. `op` must not be null.
///
/// The producers are the four `cmp_order` ops, and an `eco.call` that names `Elm_Kernel_Utils_compare` and has two
/// operands and one result. How the `Order` is used is not looked at.
bool matchProducer(Operation *op, Producer &out) {
    if (auto c = dyn_cast<IntCmpOrderOp>(op)) {
        out = {op, c.getLhs(), c.getRhs(), ProducerKind::Int};
        return true;
    }
    if (auto c = dyn_cast<FloatCmpOrderOp>(op)) {
        out = {op, c.getLhs(), c.getRhs(), ProducerKind::Float};
        return true;
    }
    if (auto c = dyn_cast<CharCmpOrderOp>(op)) {
        out = {op, c.getLhs(), c.getRhs(), ProducerKind::Char};
        return true;
    }
    if (auto c = dyn_cast<StringCmpOrderOp>(op)) {
        out = {op, c.getLhs(), c.getRhs(), ProducerKind::String};
        return true;
    }
    if (auto call = dyn_cast<eco::CallOp>(op)) {
        auto callee = call.getCallee();
        if (!callee || *callee != "Elm_Kernel_Utils_compare")
            return false;
        if (call.getOperands().size() != 2 || call.getResults().size() != 1)
            return false;
        out = {op, call.getOperands()[0], call.getOperands()[1],
               ProducerKind::BoxedKernel};
        return true;
    }
    return false;
}

/// Declares `Elm_Kernel_Utils_cmp3` at the end of `m`, unless the body of `m` already has a `func.func` of that name.
///
/// The declaration is private and marked `is_kernel`. It takes two `!eco.value` and returns an i64. That type must
/// match the C++ function, because the lowering of a kernel declaration takes its signature from it.
void ensureUtilsCmp3Decl(ModuleOp m) {
    // Scanned from the end, because this runs for each boxed site and the declaration it adds is the last op. Later
    // searches then stop almost at once.
    for (Operation &op : llvm::reverse(*m.getBody()))
        if (auto f = dyn_cast<func::FuncOp>(op))
            if (f.getSymName() == "Elm_Kernel_Utils_cmp3")
                return;
    OpBuilder b(m.getContext());
    b.setInsertionPointToEnd(m.getBody());
    auto valueTy = ValueType::get(m.getContext());
    auto i64Ty = b.getIntegerType(64);
    auto ft = b.getFunctionType({valueTy, valueTy}, {i64Ty});
    auto f = func::FuncOp::create(b, m.getLoc(), "Elm_Kernel_Utils_cmp3", ft);
    f.setPrivate();
    f->setAttr("is_kernel", b.getBoolAttr(true));
    f->setAttr("eco.logical_param_types", b.getStrArrayAttr({"value", "value"}));
    f->setAttr("eco.logical_result_types", b.getStrArrayAttr({"int"}));
}

/// Emits the tests "lhs < rhs" and "lhs > rhs" for the operands of `p` at `b`'s insertion point, and returns the two i1
/// values in that order. If both are false, the operands are equal in the order that `p.op` uses.
///
/// For a String or boxed producer this also emits the three-way compare whose sign is tested. A boxed producer needs
/// `Elm_Kernel_Utils_cmp3`, which is declared in `module` if it is not there yet.
std::pair<Value, Value> emitTests(OpBuilder &b, Location loc,
                                  const Producer &p, ModuleOp module) {
    Type i1Ty = b.getI1Type();
    switch (p.kind) {
    case ProducerKind::Int:
        return {IntLtOp::create(b, loc, i1Ty, p.lhs, p.rhs),
                IntGtOp::create(b, loc, i1Ty, p.lhs, p.rhs)};
    case ProducerKind::Float: {
        // The second part of each test applies when exactly one operand is NaN, which is then the greater.
        Value t = arith::ConstantOp::create(b, loc, b.getBoolAttr(true));
        Value aNaN = FloatIsNaNOp::create(b, loc, i1Ty, p.lhs);
        Value bNaN = FloatIsNaNOp::create(b, loc, i1Ty, p.rhs);
        Value aNum = arith::XOrIOp::create(b, loc, aNaN, t);
        Value bNum = arith::XOrIOp::create(b, loc, bNaN, t);
        Value lt = arith::OrIOp::create(b, loc, FloatLtOp::create(b, loc, i1Ty, p.lhs, p.rhs),
                                          arith::AndIOp::create(b, loc, bNaN, aNum));
        Value gt = arith::OrIOp::create(b, loc, FloatGtOp::create(b, loc, i1Ty, p.lhs, p.rhs),
                                          arith::AndIOp::create(b, loc, aNaN, bNum));
        return {lt, gt};
    }
    case ProducerKind::Char:
        return {CharLtOp::create(b, loc, i1Ty, p.lhs, p.rhs),
                CharGtOp::create(b, loc, i1Ty, p.lhs, p.rhs)};
    case ProducerKind::String:
    case ProducerKind::BoxedKernel: {
        auto i64Ty = b.getIntegerType(64);
        Value sign;
        if (p.kind == ProducerKind::String) {
            sign = StringCmp3Op::create(b, loc, i64Ty, p.lhs, p.rhs);
        } else {
            ensureUtilsCmp3Decl(module);
            auto call = eco::CallOp::create(b,
                loc, TypeRange{i64Ty}, ValueRange{p.lhs, p.rhs},
                FlatSymbolRefAttr::get(b.getContext(), "Elm_Kernel_Utils_cmp3"),
                /*musttail=*/nullptr, /*remaining_arity=*/nullptr);
            sign = call.getResult(0);
        }
        Value zero = arith::ConstantOp::create(b, loc, b.getI64IntegerAttr(0));
        return {IntLtOp::create(b, loc, i1Ty, sign, zero),
                IntGtOp::create(b, loc, i1Ty, sign, zero)};
    }
    }
    llvm_unreachable("unhandled ProducerKind");
}

/// Replaces `prodOp` and the case on its result with tests and nested Bool cases, as the file comment shows, and
/// returns whether it did. If not, the module is unchanged. `prodOp` must not be null.
///
/// After a rewrite, `prodOp` and the case are erased, and the alternatives of the case have been moved into the new
/// cases. The comparison is then made just before the case, not where `prodOp` was. `module` must be the module that
/// holds `prodOp`, and may gain a declaration of `Elm_Kernel_Utils_cmp3`.
bool tryRewrite(Operation *prodOp, ModuleOp module) {
    Producer p;
    if (!matchProducer(prodOp, p))
        return false;

    Value ord = prodOp->getResult(0);
    if (!ord.hasOneUse())
        return false;

    // A use inside one of the case's regions would be a second use, so the regions moved below cannot refer to the
    // producer that is erased.
    OpOperand &use = *ord.getUses().begin();
    auto caseOp = dyn_cast<CaseOp>(use.getOwner());
    if (!caseOp || use.getOperandNumber() != 0)
        return false;
    if (caseOp.getCaseKind() != "ctor")
        return false;

    auto tags = caseOp.getTags();
    if (tags.size() != 3 || caseOp.getAlternatives().size() != 3)
        return false;

    // Region i handles tags[i], and the regions need not be in tag order.
    int ltIdx = -1, eqIdx = -1, gtIdx = -1;
    for (unsigned i = 0; i < 3; ++i) {
        switch (tags[i]) {
        case kOrderLT: ltIdx = i; break;
        case kOrderEQ: eqIdx = i; break;
        case kOrderGT: gtIdx = i; break;
        default: return false;  // Not a tag of `Order`.
        }
    }
    if (ltIdx < 0 || eqIdx < 0 || gtIdx < 0)
        return false;

    // A case may also have aggregate results, held in SSA form instead of as a heap word. Those cases are left alone.
    for (Type t : caseOp.getResultTypes())
        if (!isa<ValueType>(t) && !t.isIntOrIndexOrFloat())
            return false;

    OpBuilder b(caseOp);
    Location loc = caseOp.getLoc();
    TypeRange resultTypes = caseOp.getResultTypes();

    // The case need not be in the producer's block. The producer's operands may still be used here, because they
    // dominate the producer, which dominates the case.
    auto [isLt, isGt] = emitTests(b, loc, p, module);

    auto outer = CaseOp::create(b, loc, resultTypes, isLt,
                                  b.getDenseI64ArrayAttr({1, 0}),
                                  b.getStringAttr("bool"),
                                  /*string_patterns=*/nullptr,
                                  /*alternativesCount=*/2);

    // Region 0 is True. The `eco.yield` of a moved region needs no change, because the new cases have the result types
    // of the old one.
    outer.getAlternatives()[0].takeBody(caseOp.getAlternatives()[ltIdx]);

    // Region 1 is False, and gets a new block that holds the inner case.
    Block *elseBlk = &outer.getAlternatives()[1].emplaceBlock();
    {
        OpBuilder eb(b.getContext());
        eb.setInsertionPointToEnd(elseBlk);
        auto inner = CaseOp::create(eb, loc, resultTypes, isGt,
                                       eb.getDenseI64ArrayAttr({1, 0}),
                                       eb.getStringAttr("bool"),
                                       /*string_patterns=*/nullptr,
                                       /*alternativesCount=*/2);
        inner.getAlternatives()[0].takeBody(caseOp.getAlternatives()[gtIdx]);
        inner.getAlternatives()[1].takeBody(caseOp.getAlternatives()[eqIdx]);
        YieldOp::create(eb, loc, inner.getResults());
    }

    caseOp.replaceAllUsesWith(outer.getResults());
    caseOp.erase();
    prodOp->erase();
    return true;
}

/// The pass that `createEcoCompareCaseRewritePass` creates. It tries `tryRewrite` on each `Order` producer in the
/// module.
struct EcoCompareCaseRewritePass
    : public PassWrapper<EcoCompareCaseRewritePass, OperationPass<ModuleOp>> {
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(EcoCompareCaseRewritePass)

    StringRef getArgument() const override { return "eco-compare-case-rewrite"; }

    StringRef getDescription() const override {
        return "Rewrite compare + case-on-Order into direct comparisons "
               "(deletes the Order round-trip)";
    }

    /// Rewrites the eligible sites, and prints the counts if they were asked for. Does nothing if `cmpCaseEnabled` is
    /// false.
    void runOnOperation() override {
        if (!cmpCaseEnabled())
            return;

        ModuleOp module = getOperation();

        // Collected before any rewrite, because a rewrite erases a case that the walk may not have reached yet. The
        // pointers stay valid: a rewrite erases no producer but its own, and moves the case's regions instead of
        // erasing them.
        SmallVector<Operation *> seeds;
        module.walk([&](Operation *op) {
            Producer p;
            if (matchProducer(op, p))
                seeds.push_back(op);
        });

        unsigned rewritten = 0;
        for (Operation *op : seeds)
            if (tryRewrite(op, module))
                ++rewritten;

        if (cmpCaseNamed())
            llvm::errs() << "[cmpcase] rewritten=" << rewritten
                         << " skipped=" << (seeds.size() - rewritten) << "\n";
    }
};

} // namespace

std::unique_ptr<Pass> eco::createEcoCompareCaseRewritePass() {
    return std::make_unique<EcoCompareCaseRewritePass>();
}
