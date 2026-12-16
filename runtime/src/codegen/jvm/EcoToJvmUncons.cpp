//===- EcoToJvmUncons.cpp - uncons fusion (H9), tuple forwarding (P6-06) ----------===//
//
// JVM phase 5 H9 (plans/jvm-phase5-04-uncons-fusion.md): `String.uncons` read only through its tag
// and its Just's tuple loses its Maybe and tuple, as natively (Passes/EcoUnconsFusion.cpp, whose
// match conditions this repeats exactly; the native pass is not shared, since its rewrite builds
// native span ops). Run on the eco module before convert-eco-to-jvm.
//
// A site is an `eco.call @Elm_Kernel_String_uncons(%s)` every use of whose result is either an
// `eco.get_tag` used only by `arith.cmpi eq|ne` against an i32 constant 0 (Just) or 0xFFFD (the tag of
// Empty, which is Nothing under the JVM profile: no nullable Maybe; native matches 0 only), or an
// `eco.project.custom` of field 0 used only by `eco.project.tuple2` of field 0 (an i32, the Char) or
// field 1 (an !eco.value, the rest). It becomes
//
//     %c = eco.call @Elm_Kernel_String_unconsChar(%s) : i32      (-1 for the empty String)
//     tag == 0, tag != 0xFFFD  ->  %c >= 0        tag != 0, tag == 0xFFFD  ->  %c < 0
//     Char      ->  %c
//     rest      ->  eco.call @Elm_Kernel_String_unconsRest(%s)    (at each payload projection)
//
// When `%s` is the only use of a call of elm/core's `String.dropLeft` (recognised by its body: `if n <
// 1 then s else slice n (length s) s`, directly or through one wrapper function that only forwards
// its two arguments to such a function), the drop is fused too: `Elm_Kernel_String_charFrom(%n, %str)`
// and `Elm_Kernel_String_restFrom(%n, %str)`, and the dropLeft call goes away, so the lexer's
// `uncons (dropLeft i src)` makes no String for the dropped prefix.
//
// The kernels (eco.kernel.elm.String: unconsChar (Object)I, unconsRest (Object)Object, charFrom
// (J Object)I, restFrom (J Object)Object) are declared here (`is_kernel`) when the module does not
// declare them. `ECO_UNCONS_FUSION` set to exactly `0` disables the pass; any other non-empty value
// prints one census line to stderr, as natively.
//
// The file also holds the tuple scrutinee forwarding of P6-06 (forwardTupleProjections, JVM_CGEN_015), the
// other eco-level rewrite run before the conversion; see its comment below.
//
//===----------------------------------------------------------------------===//

#include "EcoToJvmFunction.h"

#include "../dialect/EcoDialect.h"
#include "../dialect/EcoOps.h"

#include "mlir/Dialect/Arith/IR/Arith.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"
#include "mlir/Dialect/SCF/IR/SCF.h"
#include "mlir/IR/Builders.h"
#include "mlir/IR/BuiltinOps.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdlib>
#include <cstring>

namespace eco::jvm {

namespace {

using namespace mlir;
using ::eco::CustomProjectOp;
using ::eco::GetTagOp;
using ::eco::Tuple2ProjectOp;

constexpr const char *kUncons = "Elm_Kernel_String_uncons";
constexpr const char *kChar = "Elm_Kernel_String_unconsChar";
constexpr const char *kRest = "Elm_Kernel_String_unconsRest";
constexpr const char *kCharFrom = "Elm_Kernel_String_charFrom";
constexpr const char *kRestFrom = "Elm_Kernel_String_restFrom";
constexpr const char *kSlice = "Elm_Kernel_String_slice";
constexpr const char *kLength = "Elm_Kernel_String_length";

// The tag an uncons result is tested against: 0 (Just), or Structural.CONSTANT_TAG 0xFFFD, which
// eco.get_tag gives for the Empty constant, Nothing under the JVM profile (no nullable Maybe); else -1.
constexpr int64_t kNothingTag = 0xFFFD;

int64_t testedTag(Value v) {
    auto c = v.getDefiningOp<arith::ConstantOp>();
    if (!c) {
        return -1;
    }
    auto ia = dyn_cast<IntegerAttr>(c.getValue());
    if (!ia || !ia.getType().isInteger(32)) {
        return -1;
    }
    int64_t t = ia.getValue().getSExtValue();
    return t == 0 || t == kNothingTag ? t : -1;
}

bool isConstI64(Value v, int64_t want) {
    auto c = v.getDefiningOp<arith::ConstantOp>();
    if (!c) {
        return false;
    }
    auto ia = dyn_cast<IntegerAttr>(c.getValue());
    return ia && ia.getType().isInteger(64) && ia.getValue().getSExtValue() == want;
}

llvm::StringRef calleeOf(Operation *op) {
    auto c = op->getAttrOfType<FlatSymbolRefAttr>("callee");
    return c ? c.getValue() : llvm::StringRef();
}

// The ops of one site (EcoUnconsFusion.cpp Site).
struct Site {
    Operation *call;
    llvm::SmallVector<GetTagOp> tags;
    llvm::SmallVector<arith::CmpIOp> tests;
    llvm::SmallVector<bool> testsJust; // per test: true when it holds for a Just
    llvm::SmallVector<CustomProjectOp> payloads;
};

// EcoUnconsFusion.cpp matchSite, the same conditions, plus a Nothing test against 0xFFFD.
bool matchSite(Operation *call, Site &out) {
    if (call->getNumOperands() != 1 || call->getNumResults() != 1) {
        return false;
    }
    out.call = call;
    for (Operation *user : call->getResult(0).getUsers()) {
        if (auto tag = dyn_cast<GetTagOp>(user)) {
            for (Operation *tu : tag.getResult().getUsers()) {
                auto cmp = dyn_cast<arith::CmpIOp>(tu);
                if (!cmp || (cmp.getPredicate() != arith::CmpIPredicate::eq && cmp.getPredicate() != arith::CmpIPredicate::ne)) {
                    return false;
                }
                Value other = cmp.getLhs() == tag.getResult() ? cmp.getRhs() : cmp.getLhs();
                int64_t t = testedTag(other);
                if (t < 0) {
                    return false;
                }
                out.tests.push_back(cmp);
                // tag == 0 and tag != Nothing hold for a Just; tag != 0 and tag == Nothing for Nothing.
                out.testsJust.push_back((cmp.getPredicate() == arith::CmpIPredicate::eq) == (t == 0));
            }
            out.tags.push_back(tag);
            continue;
        }
        if (auto proj = dyn_cast<CustomProjectOp>(user)) {
            if (proj.getFieldIndex() != 0) {
                return false;
            }
            for (Operation *pu : proj.getResult().getUsers()) {
                auto t = dyn_cast<Tuple2ProjectOp>(pu);
                if (!t || t.getTuple() != proj.getResult()) {
                    return false;
                }
                bool charField = t.getField() == 0 && t.getResult().getType().isInteger(32);
                bool restField = t.getField() == 1 && isa<::eco::ValueType>(t.getResult().getType());
                if (!charField && !restField) {
                    return false;
                }
            }
            out.payloads.push_back(proj);
            continue;
        }
        return false;
    }
    return true;
}

// The single block of a defined (i64, !eco.value) -> !eco.value function, or null.
Block *bodyOfDropLeftSignature(func::FuncOp f) {
    if (!f || f.isExternal() || !f.getBody().hasOneBlock()) {
        return nullptr;
    }
    FunctionType ft = f.getFunctionType();
    if (ft.getNumInputs() != 2 || ft.getNumResults() != 1 || !ft.getInput(0).isInteger(64) ||
        !isa<::eco::ValueType>(ft.getInput(1)) || !isa<::eco::ValueType>(ft.getResult(0))) {
        return nullptr;
    }
    return &f.getBody().front();
}

// The value a function returns: the operand of its block's eco.return / func.return.
Value returned(Block &b) {
    Operation *t = b.getTerminator();
    if (!t || t->getNumOperands() != 1) {
        return {};
    }
    llvm::StringRef n = t->getName().getStringRef();
    return n == "eco.return" || n == "func.return" ? t->getOperand(0) : Value();
}

// The one value a region yields, or null.
Value yielded(Region &r) {
    if (!r.hasOneBlock()) {
        return {};
    }
    Operation *t = r.front().getTerminator();
    return t && t->getName().getStringRef() == "eco.yield" && t->getNumOperands() == 1 ? t->getOperand(0) : Value();
}

// Whether `f` is elm/core's String.dropLeft by its body: `if n < 1 then s else slice n (length s) s`.
bool isDropLeftBody(func::FuncOp f) {
    Block *b = bodyOfDropLeftSignature(f);
    if (!b) {
        return false;
    }
    Value n = b->getArgument(0), s = b->getArgument(1);
    Value r = returned(*b);
    Operation *cs = r ? r.getDefiningOp() : nullptr;
    if (!cs || cs->getName().getStringRef() != "eco.case" || cs->getNumRegions() != 2 || cs->getNumOperands() != 1) {
        return false;
    }
    auto tags = cs->getAttrOfType<DenseI64ArrayAttr>("tags");
    auto kind = cs->getAttrOfType<StringAttr>("case_kind");
    if (!tags || tags.size() != 2 || !kind || kind.getValue() != "bool") {
        return false;
    }
    // The scrutinee: n < 1.
    Operation *lt = cs->getOperand(0).getDefiningOp();
    if (!lt || lt->getNumOperands() != 2 || lt->getOperand(0) != n || !isConstI64(lt->getOperand(1), 1)) {
        return false;
    }
    bool isLt = lt->getName().getStringRef() == "eco.int.lt" ||
                (isa<arith::CmpIOp>(lt) && cast<arith::CmpIOp>(lt).getPredicate() == arith::CmpIPredicate::slt);
    if (!isLt) {
        return false;
    }
    for (unsigned i = 0; i < 2; ++i) {
        Value y = yielded(cs->getRegion(i));
        if (!y) {
            return false;
        }
        if (tags[i] == 1) {
            if (y != s) { // n < 1: the String itself
                return false;
            }
            continue;
        }
        // n >= 1: slice n (length s) s.
        Operation *sl = y.getDefiningOp();
        if (!sl || sl->getName().getStringRef() != "eco.call" || calleeOf(sl) != kSlice || sl->getNumOperands() != 3 ||
            sl->getOperand(0) != n || sl->getOperand(2) != s) {
            return false;
        }
        Operation *len = sl->getOperand(1).getDefiningOp();
        if (!len || len->getNumOperands() != 1 || len->getOperand(0) != s) {
            return false;
        }
        bool isLen = (len->getName().getStringRef() == "eco.span.length") ||
                     (len->getName().getStringRef() == "eco.call" && calleeOf(len) == kLength);
        if (!isLen) {
            return false;
        }
    }
    return true;
}

// Whether the call `d` drops a prefix: a call of a dropLeft-shaped function, or of a function whose
// whole body forwards its two arguments to one.
bool isDropLeftCall(Operation *d, SymbolTable &symbols) {
    if (!d || d->getName().getStringRef() != "eco.call" || d->getNumOperands() != 2 || d->getNumResults() != 1) {
        return false;
    }
    auto f = symbols.lookup<func::FuncOp>(calleeOf(d));
    if (isDropLeftBody(f)) {
        return true;
    }
    Block *b = bodyOfDropLeftSignature(f);
    if (!b || b->getOperations().size() != 2) {
        return false;
    }
    Operation *inner = &b->front();
    Value r = returned(*b);
    if (!r || r.getDefiningOp() != inner || inner->getName().getStringRef() != "eco.call" ||
        inner->getNumOperands() != 2 || inner->getOperand(0) != b->getArgument(0) ||
        inner->getOperand(1) != b->getArgument(1)) {
        return false;
    }
    return isDropLeftBody(symbols.lookup<func::FuncOp>(calleeOf(inner)));
}

void ensureDecl(ModuleOp m, SymbolTable &symbols, llvm::StringRef name, FunctionType ft) {
    if (symbols.lookup(name)) {
        return;
    }
    OpBuilder b(m.getContext());
    b.setInsertionPointToEnd(m.getBody());
    auto f = func::FuncOp::create(b, m.getLoc(), name, ft);
    f.setPrivate();
    f->setAttr("is_kernel", b.getBoolAttr(true));
    symbols.insert(f);
}

Value kernelCall(OpBuilder &b, Location loc, llvm::StringRef callee, Type result, ValueRange args) {
    return ::eco::CallOp::create(b, loc, TypeRange{result}, args, FlatSymbolRefAttr::get(b.getContext(), callee),
                                 /*musttail=*/nullptr, /*remaining_arity=*/nullptr)
        .getResult(0);
}

} // namespace

bool unconsFusionEnabled() {
    static const bool on = [] {
        const char *e = std::getenv("ECO_UNCONS_FUSION");
        return !(e && std::strcmp(e, "0") == 0);
    }();
    return on;
}

unsigned fuseUncons(mlir::ModuleOp module) {
    if (!unconsFusionEnabled()) {
        return 0;
    }
    llvm::SmallVector<Operation *> calls;
    module.walk([&](Operation *op) {
        if (op->getName().getStringRef() == "eco.call" && calleeOf(op) == kUncons) {
            calls.push_back(op);
        }
    });
    SymbolTable symbols(module);
    MLIRContext *ctx = module.getContext();
    OpBuilder b(ctx);
    Type valueTy = ::eco::ValueType::get(ctx);
    Type i32Ty = b.getIntegerType(32), i64Ty = b.getIntegerType(64);
    unsigned rewritten = 0, fused = 0;
    for (Operation *call : calls) {
        Site s;
        if (!matchSite(call, s)) {
            continue;
        }
        Value str = call->getOperand(0);
        Operation *drop = str.getDefiningOp();
        bool withDrop = drop && str.hasOneUse() && isDropLeftCall(drop, symbols);
        Location loc = call->getLoc();
        b.setInsertionPoint(call);
        Value c;
        if (withDrop) {
            ensureDecl(module, symbols, kCharFrom, b.getFunctionType({i64Ty, valueTy}, {i32Ty}));
            ensureDecl(module, symbols, kRestFrom, b.getFunctionType({i64Ty, valueTy}, {valueTy}));
            c = kernelCall(b, loc, kCharFrom, i32Ty, ValueRange{drop->getOperand(0), drop->getOperand(1)});
        } else {
            ensureDecl(module, symbols, kChar, b.getFunctionType({valueTy}, {i32Ty}));
            ensureDecl(module, symbols, kRest, b.getFunctionType({valueTy}, {valueTy}));
            c = kernelCall(b, loc, kChar, i32Ty, ValueRange{str});
        }
        for (auto [cmp, just] : llvm::zip(s.tests, s.testsJust)) {
            b.setInsertionPoint(cmp);
            Value zero = arith::ConstantOp::create(b, cmp.getLoc(), b.getI32IntegerAttr(0));
            auto pred = just ? arith::CmpIPredicate::sge : arith::CmpIPredicate::slt;
            Value t = arith::CmpIOp::create(b, cmp.getLoc(), pred, c, zero);
            cmp.replaceAllUsesWith(t);
            cmp.erase();
        }
        for (GetTagOp tag : s.tags) {
            tag.erase();
        }
        for (CustomProjectOp proj : s.payloads) {
            b.setInsertionPoint(proj);
            Value rest;
            for (Operation *pu : llvm::make_early_inc_range(proj.getResult().getUsers())) {
                auto t = cast<Tuple2ProjectOp>(pu);
                if (t.getField() == 0) {
                    t.replaceAllUsesWith(c);
                } else {
                    if (!rest) {
                        rest = withDrop ? kernelCall(b, proj.getLoc(), kRestFrom, valueTy,
                                                     ValueRange{drop->getOperand(0), drop->getOperand(1)})
                                        : kernelCall(b, proj.getLoc(), kRest, valueTy, ValueRange{str});
                    }
                    t.replaceAllUsesWith(rest);
                }
                t.erase();
            }
            proj.erase();
        }
        call->erase();
        if (withDrop) {
            drop->erase();
            ++fused;
        }
        ++rewritten;
    }
    if (const char *e = std::getenv("ECO_UNCONS_FUSION"); e && *e) {
        llvm::errs() << "[uncons-fusion] rewritten=" << rewritten << " with-dropLeft=" << fused
                     << " skipped=" << (calls.size() - rewritten) << "\n";
    }
    return rewritten;
}

// ----- Tuple scrutinee forwarding (P6-06, JVM_CGEN_015) -----------------------------------------------------
//
// `case (xs, ys) of (x :: xs2, y :: ys2) -> ...` arrives as an eco.construct.tuple2 of the two lists whose only
// uses are eco.project.tuple2 of it. Every such projection is the construct's operand, so the tuple is never
// needed: each projection is replaced by its operand and the construct is erased (one allocation less per
// match). Then a walk over such a pair of lists is no longer hidden behind the tuple from the scf.while cursor
// analysis (JVM_CGEN_012), which accepts a loop list used only by get_tag, list_head and list_tail: a walk over
// chunk views then makes no view per element. Applied only to a tuple2/tuple3 construct inside an scf.while (a
// tail-recursive walk) whose operands are all !eco.value and whose every use is a projection of it with the
// projected operand's type; other tuples are left as written. ECO_JVM_TUPLE_FORWARD=0 turns it off.

bool tupleForwardEnabled() {
    static const bool on = [] {
        const char *e = std::getenv("ECO_JVM_TUPLE_FORWARD");
        return !(e && std::strcmp(e, "0") == 0);
    }();
    return on;
}

unsigned forwardTupleProjections(mlir::ModuleOp module) {
    if (!tupleForwardEnabled()) {
        return 0;
    }
    llvm::SmallVector<Operation *> tuples;
    module.walk([&](Operation *op) {
        llvm::StringRef n = op->getName().getStringRef();
        if (n == "eco.construct.tuple2" || n == "eco.construct.tuple3") {
            tuples.push_back(op);
        }
    });
    unsigned forwarded = 0;
    for (Operation *t : tuples) {
        if (t->getNumResults() != 1 || t->getResult(0).use_empty()) {
            continue;
        }
        bool three = t->getName().getStringRef() == "eco.construct.tuple3";
        llvm::StringRef proj = three ? "eco.project.tuple3" : "eco.project.tuple2";
        unsigned arity = three ? 3 : 2;
        if (t->getNumOperands() != arity || !t->getParentOfType<scf::WhileOp>()) {
            continue;
        }
        bool boxed = true;
        for (Value o : t->getOperands()) {
            boxed &= llvm::isa<::eco::ValueType>(o.getType());
        }
        if (!boxed) {
            continue;
        }
        bool ok = true;
        for (OpOperand &u : t->getResult(0).getUses()) {
            Operation *p = u.getOwner();
            auto field = p->getAttrOfType<IntegerAttr>("field");
            if (p->getName().getStringRef() != proj || u.getOperandNumber() != 0 || p->getNumResults() != 1 || !field ||
                field.getInt() < 0 || field.getInt() >= arity ||
                p->getResult(0).getType() != t->getOperand(static_cast<unsigned>(field.getInt())).getType()) {
                ok = false;
                break;
            }
        }
        if (!ok) {
            continue;
        }
        for (Operation *p : llvm::make_early_inc_range(t->getResult(0).getUsers())) {
            auto field = p->getAttrOfType<IntegerAttr>("field");
            p->getResult(0).replaceAllUsesWith(t->getOperand(static_cast<unsigned>(field.getInt())));
            p->erase();
        }
        t->erase();
        ++forwarded;
    }
    return forwarded;
}

} // namespace eco::jvm
