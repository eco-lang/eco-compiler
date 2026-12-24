//===- EcoUnconsFusion.cpp - String.uncons without its Maybe and tuple ----===//
//
// Elm's `String.uncons` returns `Just ( firstChar, rest )`, or `Nothing` for the empty String. Code that only takes
// the result apart has the `Just` and the tuple allocated for nothing. This pass rewrites such calls, where it
// recognises the form, so that neither is built.
//
// Elm's `case String.uncons s of Just ( c, rest ) -> A; Nothing -> B` can reach the pass in this form:
//
//     %m    = eco.call @Elm_Kernel_String_uncons(%s)
//     %tag  = eco.get_tag %m
//     %isJ  = arith.cmpi eq, %tag, 0         (or ne, for the Nothing test)
//     ... in the Just branch:
//     %t    = eco.project.custom %m[0]
//     %c    = eco.project.tuple2 %t[0] : i32
//     %rest = eco.project.tuple2 %t[1] : !eco.value
//
// The rewrite rests on one number, which stands for both the tag and the character: the first code point, or -1 for the
// empty String. A code point is never negative, so the test for `Just` becomes `>= 0` and the test for `Nothing`
// becomes `< 0`. The rest is a value of its own, built where the tuple was projected, and only if it is used there.
//
// How the two parts are computed depends on how the String is stored, which `eco.string.shape` tells at run time. A
// String is the Empty constant, a rope (a tree of pieces), or flat: its units, UTF-16 or one byte each, lie in one run.
//
//   - The code point of a flat String is read inline. The Empty constant and a rope call `eco_string_uncons_char`.
//   - The rest of a flat String that has units left is built inline by `eco.string.rest_view`, as an object that shares
//     the String's units. In every other case, a flat String with nothing left included, the rest comes from
//     `eco_string_uncons_rest`.
//
// `matchSite` decides which calls qualify. For the others the kernel function still builds the `Maybe`.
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

/// The kernel function whose calls the pass looks for.
constexpr const char *kUncons = "Elm_Kernel_String_uncons";
/// The runtime function that returns a String's first code point, or -1 for the empty String. It never collects.
constexpr const char *kChar = "eco_string_uncons_char";
/// The runtime function that returns what follows a non-empty String's first code point. It may collect.
constexpr const char *kRest = "eco_string_uncons_rest";

/// Returns whether the pass is switched on: true unless the environment variable `ECO_UNCONS_FUSION` is exactly `0`.
/// The variable is read at the first call, and later calls return the same answer.
bool fusionEnabled() {
    static const bool on = [] {
        const char *e = ::getenv("ECO_UNCONS_FUSION");
        return !(e && e[0] == '0' && e[1] == '\0');
    }();
    return on;
}

/// Returns whether `ECO_UNCONS_FUSION` is set to a non-empty value. When the pass is switched on, that asks for a line
/// of counts on stderr.
bool fusionNamed() {
    const char *e = ::getenv("ECO_UNCONS_FUSION");
    return e && *e;
}

/// Returns whether `v` is the result of an `arith.constant` that is the i32 0.
bool isZeroI32(Value v) {
    auto c = v.getDefiningOp<arith::ConstantOp>();
    if (!c)
        return false;
    auto ia = dyn_cast<IntegerAttr>(c.getValue());
    return ia && ia.getType().isInteger(32) && ia.getValue().isZero();
}

/// One `String.uncons` call that can be rewritten, with the operations that read its result.
///
/// The members refer to operations of the module and do not own them. `rewrite` erases every one of them, after which
/// the `Site` must not be used.
struct Site {
    eco::CallOp call;
    SmallVector<GetTagOp> tags;
    SmallVector<arith::CmpIOp> tests;  ///< The comparisons of `tags` with 0.
    SmallVector<CustomProjectOp> payloads;  ///< The projections of the tuple out of the `Just`.
};

/// Returns whether `call`, a call of `kUncons`, can be rewritten, and if so fills `out`, which must be empty. If
/// not, `out` may be partly filled.
///
/// It can when the call has one operand and one result, and each use of the result is one of these:
///
///   - an `eco.get_tag` whose every use is an `arith.cmpi` `eq` or `ne` with a constant i32 0;
///   - an `eco.project.custom` of field 0 whose every use is an `eco.project.tuple2` of field 0 as an i32, or of field
///     1 as an `!eco.value`.
///
/// None of these uses is required, so a call whose result is unused qualifies too. A `Maybe` that is stored, passed on
/// or matched by an `eco.case` does not. Only comparisons with 0, the tag of `Just`, are accepted, so the pass does not
/// depend on which other tag `Nothing` has.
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

/// Adds a private declaration of the runtime function `name`, of type `ft` and marked `is_kernel` (a function defined
/// outside the module, in the runtime or a kernel), at the end of `m`, unless `m` already has a `func.func` of that
/// name at its top level. An existing one is left as it is, whatever its type.
///
/// `params` and `results` name the logical type of each parameter and result, such as "value" or "i32". `gcLeaf` marks
/// the function `eco.gc_leaf`, which says that it never collects, and must be false for one that may.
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

/// Rewrites the site `s`, which `matchSite` must have accepted, as the file comment describes. Declares `kChar` and
/// `kRest` in `module` if they are missing, and erases the call, its tag reads and tests, and its projections.
///
/// The rest is built once for each `eco.project.custom` that has a use of it, not once for the call.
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
    // The unsigned comparison is true for shapes 1 (UTF-8) and 2 (flat UTF-16), and false for 0 (the Empty constant)
    // and 3 (a rope). A flat String has a first unit to read, because the empty String is always the Empty constant.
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
                    // The units and length of a finished String never change, so the op has no memory effect. The same
                    // holds below.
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

    // The tag is 0 for a `Just`, which is `c >= 0`.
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
                    // `used` is the number of units the first code point takes: two for a UTF-16 surrogate pair, which
                    // is the only way to store one above 0xFFFF, and otherwise one.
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

/// The module pass that rewrites every `String.uncons` call `matchSite` accepts, unless `fusionEnabled` says that it is
/// switched off. After rewriting, it writes the numbers of calls rewritten and skipped to stderr if `fusionNamed` asks
/// for them.
struct EcoUnconsFusionPass : public PassWrapper<EcoUnconsFusionPass, OperationPass<ModuleOp>> {
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(EcoUnconsFusionPass)

    StringRef getArgument() const override { return "eco-uncons-fusion"; }

    /// The rewrite creates `arith` and `scf` ops, whose dialects may not be loaded yet.
    void getDependentDialects(DialectRegistry &registry) const override {
        registry.insert<arith::ArithDialect, scf::SCFDialect>();
    }

    StringRef getDescription() const override {
        return "Read String.uncons's code point and rest without building its Maybe and tuple";
    }

    void runOnOperation() override {
        if (!fusionEnabled())
            return;
        ModuleOp module = getOperation();

        // Calls are collected first, because the rewrite erases ops, which the walk must not meet.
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
