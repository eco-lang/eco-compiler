//===- EcoUnconsFusion.cpp - String.uncons without its Maybe and tuple ----===//
//
// A pass that removes the `Maybe` and the tuple `String.uncons` builds at sites that only read them back
// (plans/string-search-split-uncons.md F3b).
//
// Elm's `case String.uncons s of Just ( c, rest ) -> A; Nothing -> B` reaches this pass as a kernel call
// whose result is tested by tag and, in the `Just` branch, projected:
//
//     %m    = eco.call @Elm_Kernel_String_uncons(%s)
//     %tag  = eco.get_tag %m
//     %isJ  = arith.cmpi eq, %tag, 0         (or ne, for the Nothing test)
//     ... in the Just branch:
//     %t    = eco.project.custom %m[0]
//     %c    = eco.project.tuple2 %t[0] : i32
//     %rest = eco.project.tuple2 %t[1] : !eco.value
//
// The kernel allocates the rest, the tuple and the `Just`. The pass replaces the call by the first code
// point `%c`, or -1 for the empty String, so the tag test becomes `%c >= 0` (or `%c < 0`); each
// `project.custom` gets the rest in its place, built alone; and the projections of the tuple read `%c` and
// that rest. A flat String (eco.string.shape 1 or 2) is read inline (plans/native-vs-js-gaps.md N5): `%c`
// through a span cursor, and the rest, when units are left, an `eco.string.rest_view` slice or UTF-8 view.
// The Empty constant and a rope call `eco_string_uncons_char(%s)`, which does not allocate, and
// `eco_string_uncons_rest(%s)`, as does a flat String whose rest is empty.
//
// A site is rewritten only when every use of the call's result is either an `eco.get_tag` all of whose
// uses are `arith.cmpi eq` or `ne` against an i32 constant 0, or an `eco.project.custom` of field 0
// all of whose uses are `eco.project.tuple2` of field 0 with an i32 result or of field 1 with a
// `!eco.value` result. Any other use (the `Maybe` passed on, stored, or matched by an `eco.case` on
// its constructor) leaves the site alone, and the kernel builds the `Maybe` as before. The tag test is
// matched against 0 only, so the encoding of `Nothing` does not matter.
//
// It runs in Stage 1, after EcoCompareCaseRewrite, and before UndefinedFunction, since it declares the
// two runtime functions itself (`is_kernel`, the first one `eco.gc_leaf`). `ECO_UNCONS_FUSION` set to
// exactly `0` disables it; any other non-empty value prints one census line to stderr.
//
//===----------------------------------------------------------------------===//

#include "mlir/Pass/Pass.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/Builders.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"
#include "mlir/Dialect/Arith/IR/Arith.h"
#include "mlir/Dialect/SCF/IR/SCF.h"

#include "../dialect/EcoDialect.h"
#include "../dialect/EcoOps.h"
#include "../Passes.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdlib>

using namespace mlir;
using namespace ::eco;

namespace {

constexpr const char *kUncons = "Elm_Kernel_String_uncons";
constexpr const char *kChar = "eco_string_uncons_char";
constexpr const char *kRest = "eco_string_uncons_rest";

// Returns whether the pass runs: true unless `ECO_UNCONS_FUSION` is exactly `0`. Read once per process.
bool fusionEnabled() {
    static const bool on = [] {
        const char *e = ::getenv("ECO_UNCONS_FUSION");
        return !(e && e[0] == '0' && e[1] == '\0');
    }();
    return on;
}

// Returns whether `ECO_UNCONS_FUSION` is set to a non-empty value, which asks for the census line.
bool fusionNamed() {
    const char *e = ::getenv("ECO_UNCONS_FUSION");
    return e && *e;
}

// Returns whether `v` is an i32 `arith.constant` 0.
bool isZeroI32(Value v) {
    auto c = v.getDefiningOp<arith::ConstantOp>();
    if (!c)
        return false;
    auto ia = dyn_cast<IntegerAttr>(c.getValue());
    return ia && ia.getType().isInteger(32) && ia.getValue().isZero();
}

/**
 * The ops of one site, as `matchSite` found them. The pointers are valid until the rewrite erases them.
 */
struct Site {
    eco::CallOp call;
    SmallVector<GetTagOp> tags;
    SmallVector<arith::CmpIOp> tests;  // the uses of the tags
    SmallVector<CustomProjectOp> payloads;
};

// Returns whether the uncons call `call` is a site the pass can rewrite (see the file comment), and if
// so fills `out`.
bool matchSite(eco::CallOp call, Site &out) {
    if (call.getOperands().size() != 1 || call.getResults().size() != 1)
        return false;
    out.call = call;
    for (Operation *user : call.getResult(0).getUsers()) {
        if (auto tag = dyn_cast<GetTagOp>(user)) {
            for (Operation *tu : tag.getResult().getUsers()) {
                auto cmp = dyn_cast<arith::CmpIOp>(tu);
                if (!cmp || (cmp.getPredicate() != arith::CmpIPredicate::eq &&
                             cmp.getPredicate() != arith::CmpIPredicate::ne))
                    return false;
                Value other = cmp.getLhs() == tag.getResult() ? cmp.getRhs() : cmp.getLhs();
                if (!isZeroI32(other))
                    return false;
                out.tests.push_back(cmp);
            }
            out.tags.push_back(tag);
            continue;
        }
        if (auto proj = dyn_cast<CustomProjectOp>(user)) {
            if (proj.getFieldIndex() != 0)
                return false;
            for (Operation *pu : proj.getResult().getUsers()) {
                auto t = dyn_cast<Tuple2ProjectOp>(pu);
                if (!t || t.getTuple() != proj.getResult())
                    return false;
                const bool charField = t.getField() == 0 && t.getResult().getType().isInteger(32);
                const bool restField = t.getField() == 1 && isa<ValueType>(t.getResult().getType());
                if (!charField && !restField)
                    return false;
            }
            out.payloads.push_back(proj);
            continue;
        }
        return false;
    }
    return true;
}

// Adds a private `is_kernel` declaration of `name` with type `ft` at the end of `m`, unless a
// `func.func` of that name is already in the module body; with `gcLeaf`, marked `eco.gc_leaf`.
void ensureDecl(ModuleOp m, StringRef name, FunctionType ft, ArrayRef<StringRef> params,
                ArrayRef<StringRef> results, bool gcLeaf) {
    for (Operation &op : llvm::reverse(*m.getBody()))
        if (auto f = dyn_cast<func::FuncOp>(op))
            if (f.getSymName() == name)
                return;
    OpBuilder b(m.getContext());
    b.setInsertionPointToEnd(m.getBody());
    auto f = func::FuncOp::create(b, m.getLoc(), name, ft);
    f.setPrivate();
    f->setAttr("is_kernel", b.getBoolAttr(true));
    f->setAttr("eco.logical_param_types", b.getStrArrayAttr(params));
    f->setAttr("eco.logical_result_types", b.getStrArrayAttr(results));
    if (gcLeaf)
        f->setAttr("eco.gc_leaf", b.getUnitAttr());
}

// Rewrites the matched site `s` as the file comment describes. The call, its tag ops and tests, and its
// projections are erased.
void rewrite(Site &s, ModuleOp module) {
    MLIRContext *ctx = module.getContext();
    OpBuilder b(ctx);
    auto valueTy = ValueType::get(ctx);
    auto i32Ty = b.getIntegerType(32);
    ensureDecl(module, kChar, b.getFunctionType({valueTy}, {i32Ty}), {"value"}, {"i32"}, true);
    ensureDecl(module, kRest, b.getFunctionType({valueTy}, {valueTy}), {"value"}, {"value"}, false);

    Value str = s.call.getOperand(0);
    Location loc = s.call.getLoc();
    b.setInsertionPoint(s.call);
    // A flat String (eco.string.shape 1, UTF-8, or 2, UTF-16) is read inline: its first code point through a
    // span cursor (plans/native-vs-js-gaps.md N5); the Empty constant (0) and a rope (3) keep the call. A flat
    // String is never empty (HEAP_010), so it has a first code point to read.
    auto i64Ty = b.getI64Type();
    auto ci32 = [&](OpBuilder &ob, int64_t v) { return arith::ConstantOp::create(ob, loc, ob.getI32IntegerAttr(v)); };
    auto ci64 = [&](OpBuilder &ob, int64_t v) { return arith::ConstantOp::create(ob, loc, ob.getI64IntegerAttr(v)); };
    Value shape = StringShapeOp::create(b, loc, i32Ty, str);
    Value flat = arith::CmpIOp::create(b, loc, arith::CmpIPredicate::ult,
                                       arith::SubIOp::create(b, loc, shape, ci32(b, 1)), ci32(b, 2));
    auto charIf = scf::IfOp::create(b, loc, flat,
        [&](OpBuilder &tb, Location l) {
            Value isU16 = StringWidthOp::create(tb, l, tb.getI1Type(), str);
            auto widthIf = scf::IfOp::create(tb, l, isU16,
                [&](OpBuilder &wb, Location wl) {
                    auto ct = SpanCursorType::get(ctx, SpanFamily::String, SpanElem::U16);
                    auto cur = SpanCursorOp::create(wb, wl, ct, str);
                    cur.setPublished(true);
                    auto rc = SpanReadCharOp::create(wb, wl, wb.getI32Type(), ct, str, cur);
                    scf::YieldOp::create(wb, wl, ValueRange{rc.getCodePoint()});
                },
                [&](OpBuilder &wb, Location wl) {
                    auto ct = SpanCursorType::get(ctx, SpanFamily::String, SpanElem::U8);
                    auto cur = SpanCursorOp::create(wb, wl, ct, str);
                    cur.setPublished(true);
                    auto rc = SpanReadCharOp::create(wb, wl, wb.getI32Type(), ct, str, cur);
                    scf::YieldOp::create(wb, wl, ValueRange{rc.getCodePoint()});
                });
            scf::YieldOp::create(tb, l, ValueRange{widthIf.getResult(0)});
        },
        [&](OpBuilder &eb, Location l) {
            Value r = eco::CallOp::create(eb, l, TypeRange{i32Ty}, ValueRange{str}, FlatSymbolRefAttr::get(ctx, kChar),
                                          /*musttail=*/nullptr, /*remaining_arity=*/nullptr)
                          .getResult(0);
            scf::YieldOp::create(eb, l, ValueRange{r});
        });
    Value c = charIf.getResult(0);

    // `tag == 0` (a Just) is `c >= 0`, and `tag != 0` is `c < 0`.
    for (arith::CmpIOp cmp : s.tests) {
        b.setInsertionPoint(cmp);
        Value zero = arith::ConstantOp::create(b, cmp.getLoc(), b.getI32IntegerAttr(0));
        const auto pred = cmp.getPredicate() == arith::CmpIPredicate::eq ? arith::CmpIPredicate::sge
                                                                           : arith::CmpIPredicate::slt;
        Value t = arith::CmpIOp::create(b, cmp.getLoc(), pred, c, zero);
        cmp.replaceAllUsesWith(t);
        cmp.erase();
    }
    for (GetTagOp tag : s.tags)
        tag.erase();

    for (CustomProjectOp proj : s.payloads) {
        b.setInsertionPoint(proj);
        Value rest;
        for (Operation *pu : llvm::make_early_inc_range(proj.getResult().getUsers())) {
            auto t = cast<Tuple2ProjectOp>(pu);
            if (t.getField() == 0) {
                t.replaceAllUsesWith(c);
            } else {
                if (!rest) {
                    // A flat String's rest is a slice or view built inline when units are left; the Empty
                    // result and a rope's rest come from the call (N5). `c` above 0xFFFF took two units.
                    Location pl = proj.getLoc();
                    auto len = SpanLengthOp::create(b, pl, i64Ty, SpanFamily::String, str);
                    len.setPublished(true);
                    Value big = arith::CmpIOp::create(b, pl, arith::CmpIPredicate::ugt, c, ci32(b, 0xFFFF));
                    Value used = arith::SelectOp::create(b, pl, big, ci64(b, 2), ci64(b, 1));
                    Value rl = arith::SubIOp::create(b, pl, len, used);
                    Value some = arith::CmpIOp::create(b, pl, arith::CmpIPredicate::sgt, rl, ci64(b, 0));
                    Value inl = arith::AndIOp::create(b, pl, flat, some);
                    auto restIf = scf::IfOp::create(b, pl, inl,
                        [&](OpBuilder &tb, Location l) {
                            Value v = StringRestViewOp::create(tb, l, valueTy, str, used, rl);
                            scf::YieldOp::create(tb, l, ValueRange{v});
                        },
                        [&](OpBuilder &eb, Location l) {
                            Value v = eco::CallOp::create(eb, l, TypeRange{valueTy}, ValueRange{str},
                                                          FlatSymbolRefAttr::get(ctx, kRest),
                                                          /*musttail=*/nullptr, /*remaining_arity=*/nullptr)
                                          .getResult(0);
                            scf::YieldOp::create(eb, l, ValueRange{v});
                        });
                    rest = restIf.getResult(0);
                }
                t.replaceAllUsesWith(rest);
            }
            t.erase();
        }
        proj.erase();
    }
    s.call.erase();
}

/**
 * The module pass that applies `rewrite` to every matching `String.uncons` call.
 */
struct EcoUnconsFusionPass : public PassWrapper<EcoUnconsFusionPass, OperationPass<ModuleOp>> {
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(EcoUnconsFusionPass)

    // Returns the pass's command-line name.
    StringRef getArgument() const override { return "eco-uncons-fusion"; }

    // The rewrite creates scf.if and arith ops beside the eco ones.
    void getDependentDialects(DialectRegistry &registry) const override {
        registry.insert<arith::ArithDialect, scf::SCFDialect>();
    }

    // Returns the pass's one-line help text.
    StringRef getDescription() const override {
        return "Read String.uncons's code point and rest without building its Maybe and tuple";
    }

    // Rewrites every eligible site in the module, unless `ECO_UNCONS_FUSION` is `0`, and prints the
    // census when it is set.
    void runOnOperation() override {
        if (!fusionEnabled())
            return;
        ModuleOp module = getOperation();

        // Calls are collected before any rewrite, which erases ops the walk must not see.
        SmallVector<eco::CallOp> calls;
        module.walk([&](eco::CallOp call) {
            auto callee = call.getCallee();
            if (callee && *callee == kUncons)
                calls.push_back(call);
        });

        unsigned rewritten = 0;
        for (eco::CallOp call : calls) {
            Site s;
            if (!matchSite(call, s))
                continue;
            rewrite(s, module);
            ++rewritten;
        }

        if (fusionNamed())
            llvm::errs() << "[uncons-fusion] rewritten=" << rewritten
                         << " skipped=" << (calls.size() - rewritten) << "\n";
    }
};

} // namespace

std::unique_ptr<Pass> eco::createEcoUnconsFusionPass() {
    return std::make_unique<EcoUnconsFusionPass>();
}
