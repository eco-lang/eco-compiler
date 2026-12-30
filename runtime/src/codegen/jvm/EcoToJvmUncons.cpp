//===- EcoToJvmUncons.cpp - Removing short-lived objects before the JVM conversion ===//
//
// Some Elm code builds an object only to take it apart again. The two rewrites in this file remove two such cases from
// the eco module, so that the code converted from it does not allocate them. Most of the file serves the first one,
// `fuseUncons`. The second, `forwardTupleProjections`, is explained where it is defined.
//
// Elm's `String.uncons` returns `Just ( firstChar, rest )`, or `Nothing` for the empty String. A *site* is a call of it
// whose result is only tested and taken apart, in this form:
//
//     %m    = eco.call @Elm_Kernel_String_uncons(%s)
//     %tag  = eco.get_tag %m
//     %isJ  = arith.cmpi eq, %tag, 0          (or `ne`; or a comparison with 0xFFFD)
//     %t    = eco.project.custom %m[0]
//     %c    = eco.project.tuple2 %t[0] : i32
//     %rest = eco.project.tuple2 %t[1] : !eco.value
//
// 0 is the tag of `Just`. 0xFFFD is the tag that `eco.get_tag` gives for the Empty constant, which is what the JVM
// kernel's `uncons` returns as `Nothing`. The rewrite rests on one number that stands for both the tag and the
// character: the first code point, or -1 for the empty String.
//
//     %c = eco.call @Elm_Kernel_String_unconsChar(%s) : i32
//     tag == 0, tag != 0xFFFD    ->  %c >= 0
//     tag != 0, tag == 0xFFFD    ->  %c < 0
//     the character              ->  %c
//     the rest                   ->  eco.call @Elm_Kernel_String_unconsRest(%s)
//
// The rest is computed where the tuple was projected out of the `Just`, once for each such projection from whose
// tuple the rest is read.
//
// Elm code can read the character at an offset with `uncons (dropLeft i src)`. If `%s` is the result of a call of
// `String.dropLeft` that has no other use, that call goes too, and with it any String it would have made. The kernel
// functions called are then `Elm_Kernel_String_charFrom(i, src)` and `Elm_Kernel_String_restFrom(i, src)`, which take
// the offset themselves. `dropLeft` is an ordinary Elm function, so it is recognised by how its body computes the
// returned value, and not by its name. Another function that computes its value in the same way is taken for it, and
// anything else that function does, such as a `Debug.log`, is lost with the call.
//
// The native back end does the same for `uncons`, without the `dropLeft` part, in Passes/EcoUnconsFusion.cpp. The
// conditions on a site are the same there, except that it accepts comparisons with 0 only. The code is not shared,
// because the native rewrite builds span ops, which read the String's units inline. Both read `ECO_UNCONS_FUSION`.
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

/// The kernel function behind `String.uncons`, whose calls `fuseUncons` looks for.
constexpr const char *kUncons = "Elm_Kernel_String_uncons";
/// The kernel function that returns a String's first code point, or -1 for the empty String.
constexpr const char *kChar = "Elm_Kernel_String_unconsChar";
/// The kernel function that returns what follows a String's first code point: the empty String if nothing does.
constexpr const char *kRest = "Elm_Kernel_String_unconsRest";
/// The kernel function that, given `n` and `s`, returns what `kChar` returns for `String.dropLeft n s`.
constexpr const char *kCharFrom = "Elm_Kernel_String_charFrom";
/// The kernel function that, given `n` and `s`, returns what `kRest` returns for `String.dropLeft n s`.
constexpr const char *kRestFrom = "Elm_Kernel_String_restFrom";
/// The kernel function behind `String.slice`, which the body of `String.dropLeft` calls.
constexpr const char *kSlice = "Elm_Kernel_String_slice";
/// The kernel function behind `String.length`, one of the two forms in which that body may take the length.
constexpr const char *kLength = "Elm_Kernel_String_length";

/// The tag that `eco.get_tag` gives for the Empty constant, and so for the `Nothing` of an `uncons`. It must equal
/// `CONSTANT_TAG` in the Java runtime's `Structural`.
constexpr int64_t kNothingTag = 0xFFFD;

/// Returns the tag that `v` stands for if it is an i32 `arith.constant` of 0, the tag of `Just`, or of `kNothingTag`.
/// Returns -1 for anything else.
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

/// Returns whether `v` is the result of an `arith.constant` that is the i64 `want`.
bool isConstI64(Value v, int64_t want) {
    auto c = v.getDefiningOp<arith::ConstantOp>();
    if (!c) {
        return false;
    }
    auto ia = dyn_cast<IntegerAttr>(c.getValue());
    return ia && ia.getType().isInteger(64) && ia.getValue().getSExtValue() == want;
}

/// Returns the name in the `callee` attribute of `op`, or an empty string if `op` has no such attribute. An
/// `eco.call` of a closure has none. The text belongs to the MLIR context and is valid as long as that is.
llvm::StringRef calleeOf(Operation *op) {
    auto c = op->getAttrOfType<FlatSymbolRefAttr>("callee");
    return c ? c.getValue() : llvm::StringRef();
}

/// One call of `String.uncons` that can be rewritten, with the tag reads, the tests of those tags and the projections
/// of the tuple that `matchSite` found.
///
/// The members refer to operations of the module and do not own them. `fuseUncons` erases every one of them when it
/// rewrites the site, after which the `Site` must not be used.
struct Site {
    Operation *call; ///< Not set until `matchSite` sets it.
    llvm::SmallVector<GetTagOp> tags;
    llvm::SmallVector<arith::CmpIOp> tests; ///< The comparisons of `tags` with a constant.
    llvm::SmallVector<bool> testsJust; ///< For each of `tests`, whether it is true of a `Just`.
    llvm::SmallVector<CustomProjectOp> payloads; ///< The projections of the tuple out of the `Just`.
};

/// Returns whether `call`, a call of `kUncons`, can be rewritten, and if so fills `out`, which must be empty. If not,
/// `out` may be partly filled.
///
/// It can when the call has one operand and one result, and each use of the result is one of these:
///
///   - an `eco.get_tag` whose every use is an `arith.cmpi` `eq` or `ne` with a constant that `testedTag` accepts;
///   - an `eco.project.custom` of field 0 whose every use is an `eco.project.tuple2` of field 0 as an i32, or of field
///     1 as an `!eco.value`.
///
/// None of these uses is required, so a call whose result is unused qualifies too.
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
                // `tag == 0` and `tag != kNothingTag` are true of a `Just`, the other two of `Nothing`.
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

/// Returns the body of `f` if it is a single block and `f` has the type of `String.dropLeft`, which is
/// `(i64, !eco.value) -> !eco.value`. Returns null otherwise, also if `f` is null or only declared. The block belongs
/// to `f` and is valid as long as `f` keeps its body.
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

/// Returns the operand of the `eco.return` or `func.return` that ends `b`, or a null value if `b` ends in another way
/// or does not return exactly one value.
Value returned(Block &b) {
    Operation *t = b.getTerminator();
    if (!t || t->getNumOperands() != 1) {
        return {};
    }
    llvm::StringRef n = t->getName().getStringRef();
    return n == "eco.return" || n == "func.return" ? t->getOperand(0) : Value();
}

/// Returns the operand of the `eco.yield` that ends `r`, or a null value if `r` is not a single block, ends in another
/// way or does not yield exactly one value.
Value yielded(Region &r) {
    if (!r.hasOneBlock()) {
        return {};
    }
    Operation *t = r.front().getTerminator();
    return t && t->getName().getStringRef() == "eco.yield" && t->getNumOperands() == 1 ? t->getOperand(0) : Value();
}

/// Returns whether the value that `f` returns is computed as elm/core's `String.dropLeft n s` computes it, in the
/// form `if n < 1 then s else slice n (length s) s`. `f` may be null, which gives false.
///
/// The `if` must be an `eco.case` of kind `bool` with two regions. A region with tag 1 is taken as the one for true,
/// and a region with any other tag as the one for false. Whether exactly one of the tags is 1 is not checked.
///
/// The ops are followed back from the returned value. Any others in `f`, such as an `eco.dbg` (a `Debug.log`) or a call
/// that does not return, are not looked at and do not make the answer false. Removing a call of `f` because of this
/// answer removes their effects as well.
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
            if (y != s) {
                return false;
            }
            continue;
        }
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

/// Returns whether `d` is a call of a function that `isDropLeftBody` accepts, or of a wrapper, a function that does
/// nothing but pass its two arguments on, in order, to such a function. Only one wrapper is looked through. `d` may be
/// null, which gives false. `symbols` must be the symbol table of the module that holds `d`.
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

/// Adds a private declaration of the kernel function `name`, of type `ft`, at the end of `m` and to `symbols`, the
/// symbol table of `m`. It is marked `is_kernel`, which tells the conversion that the function's code is written in
/// Java. Does nothing if `m` already has a symbol of that name, whatever its type.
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

/// Creates an `eco.call` of the function `callee` with `args` where `b` stands, and returns its one result, of type
/// `result`. `callee` must be declared in the module, which is not checked here.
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

/// Returns whether `forwardTupleProjections` does anything: true unless the environment variable
/// `ECO_JVM_TUPLE_FORWARD` is exactly `0`. The variable is read at the first call, and later calls return the
/// same answer.
bool tupleForwardEnabled() {
    static const bool on = [] {
        const char *e = std::getenv("ECO_JVM_TUPLE_FORWARD");
        return !(e && std::strcmp(e, "0") == 0);
    }();
    return on;
}

// Elm's `case ( xs, ys ) of ( x :: xs2, y :: ys2 ) -> ...` can arrive as an `eco.construct.tuple2` of the two lists
// that is used only by `eco.project.tuple2`. Each projection is then the operand it selects, so it can be replaced by
// that operand and the tuple erased. Triples are treated in the same way. Only tuples built inside an `scf.while`,
// from operands that are all `!eco.value`, are rewritten.
//
// This saves more than the tuple. The conversion can lower an `scf.while` that walks a list so that a chunk view, a
// list node that stands for a run of elements in an array, is not allocated for each element
// (EcoToJvmListCursor.cpp). It does so only if it knows every use the loop makes of the list, such as reading the
// tag, the head or the tail, and putting the list in a tuple is not a use it knows.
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
