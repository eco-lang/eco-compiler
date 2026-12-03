//===- EcoSpanTemplate.cpp - JsArray span templates to loops ---------------===//
//
// Expands each JsArray callback op (eco.array.map, indexed_map, initialize, foldl,
// foldr; plans/eco-span-03-jsarray.md) into a loop
// over the array's span that calls the callback once per element, in the
// order of the JsArray kernel it replaces, and fills the result through an
// array builder:
//
//   map          n = length a; (out, w) = alloc array n
//                for i in [0, n): store out, w, i, f(load a, i); finish out, w
//   indexed_map  as map, calling f(offset + i, load a, i)
//   initialize   (out, w) = alloc array size
//                for i in [0, size): store out, w, i, f(offset + i); finish out, w
//   foldl        acc = foldl over i in [0, n) of f(load a, i, acc)
//   foldr        acc = fold over i in [0, n) of f(load a, n - 1 - i, acc)
//
// The orders are those of the C++ kernels and of elm/core's JavaScript ones.
// Elements are read with eco.span.load and written with eco.span.store over
// the index cursors of the array family (D1), so a GC in the callback needs no
// cursor rebuild: the array values are relocated by RS4GC. Each array is
// resolved once before the loop (eco.span.resolve, P3.7), and the resolved
// bases are carried through the loop as iteration arguments for the accesses
// marked `resolved`; SpanGCSafety re-resolves them after the callback call,
// and the backend keeps the previous base when the callback turns out GC-free,
// so a GC-free loop does no forwarding check per element. The result array is a builder from its allocation to
// eco.span.finish (HEAP_BUILDER_001..003), and a boxed result keeps its length
// current as it is filled (D2).
//
// The call form is chosen by the op: a `callee` (AbiCloning's callbackStamp,
// D3) is called directly with the captures and then the arguments, which LLVM
// can inline; otherwise the closure is applied with a `segmentation_unknown`
// eco.papExtend, which goes through eco_apply_closure_eval like the kernel and
// takes any staging. Arguments and results are carried in the kinds of the
// callback's Elm type (REP_CLOSURE_003), so nothing is boxed or unboxed here.
//
// The pass runs after EcoListTemplate and before EcoMarkGCLeafCalls,
// EcoGCPrepare and SpanToLLVM (EcoPipeline.cpp). When ECO_SPAN_TEMPLATE_REPORT
// is set, it prints how many templates of each kind it expanded with a direct
// callee and with a generic one.
//
//===----------------------------------------------------------------------===//

#include "mlir/Dialect/Arith/IR/Arith.h"
#include "mlir/Dialect/SCF/IR/SCF.h"
#include "mlir/IR/Builders.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/Pass/Pass.h"

#include "../EcoDialect.h"
#include "../EcoOps.h"
#include "../Passes.h"

#include <cstdio>
#include <cstdlib>

using namespace mlir;
using namespace ::eco;

namespace {

// The JsArray callback ops, for the census.
enum TemplateKind : int64_t { kMap = 0, kIndexedMap = 1, kInitialize = 2, kFoldl = 3, kFoldr = 4 };

const char *const kKindNames[] = {"map", "indexed_map", "initialize", "foldl", "foldr"};

// Returns the span element of slot kind `kind` (0 boxed, 1 Int, 2 Float, 3 Char).
SpanElem elemOfKind(int64_t kind) {
    switch (kind) {
    case 1: return SpanElem::Int;
    case 2: return SpanElem::Float;
    case 3: return SpanElem::Char;
    default: return SpanElem::Boxed;
    }
}

// Returns the SSA type a value of slot kind `kind` is carried as.
Type typeOfKind(MLIRContext *ctx, int64_t kind) {
    switch (kind) {
    case 1: return IntegerType::get(ctx, 64);
    case 2: return Float64Type::get(ctx);
    case 3: return getEcoCharType(ctx);
    default: return ValueType::get(ctx);
    }
}

// Returns the slot kind of a value of SSA type `t`.
int8_t kindOfType(Type t) {
    if (t.isInteger(64)) return 1;
    if (t.isF64()) return 2;
    if (isEcoCharType(t)) return 3;
    return 0;
}

/**
 * Expands one JsArray callback op (eco.array.map, indexed_map, initialize, foldl, foldr) in place.
 */
class TemplateExpander {
public:
    // Reads what every callback op carries from `typedOp`.
    template <typename OpT>
    explicit TemplateExpander(OpT typedOp)
        : op(typedOp.getOperation()), b(typedOp), loc(typedOp.getLoc()), ctx(typedOp.getContext()),
          callback(typedOp.getCallback()), callee(typedOp.getCalleeAttr()),
          elemKind(typedOp.getElemKind()), resultKind(typedOp.getResultKind()) {
        for (Value v : typedOp.getCaptures())
            captures.push_back(v);
    }

    // Replaces the op with its loop, built by the kernel's expansion `result`.
    void replaceWith(Value result) {
        op->getResult(0).replaceAllUsesWith(result);
        op->erase();
    }

private:
    Operation *op;
    OpBuilder b;
    Location loc;
    MLIRContext *ctx;
    Value callback;                 // The closure value.
    FlatSymbolRefAttr callee;       // The proven callee, or null.
    int64_t elemKind, resultKind;   // Slot kinds of the element read and the callback's result.
    SmallVector<Value, 4> captures; // The callee's captures, after the kernel operands.

    Type i64() { return b.getI64Type(); }
    Type i32() { return b.getI32Type(); }
    Value i64Const(OpBuilder &bb, int64_t v) {
        return arith::ConstantOp::create(bb, loc, bb.getI64IntegerAttr(v));
    }
    SpanCursorType cursorOfKind(int64_t kind) { return SpanCursorType::get(ctx, SpanFamily::Array, elemOfKind(kind)); }

    // The array `v` resolved for `resolved` accesses (eco.span.resolve).
    Value resolve(Value v) { return SpanResolveOp::create(b, loc, v.getType(), SpanFamily::Array, v, Value()); }

    // eco.span.load and eco.span.store through a resolved base.
    Value load(OpBuilder &bb, Location l, Type t, Value base, Value cursor, Value i) {
        auto ld = SpanLoadOp::create(bb, l, t, base, cursor, i);
        ld.setResolved(true);
        return ld;
    }
    void store(OpBuilder &bb, Location l, Value base, Value cursor, Value i, Value v) {
        auto st = SpanStoreOp::create(bb, l, base, cursor, i, v);
        st.setResolved(true);
    }

    // Calls the callback on `args`, returning a `resultType`.
    Value call(OpBuilder &bb, ValueRange args, Type resultType) {
        if (callee) {
            SmallVector<Value, 6> all(captures.begin(), captures.end());
            all.append(args.begin(), args.end());
            auto c = CallOp::create(bb, loc, TypeRange{resultType}, all, callee, nullptr, nullptr);
            return c.getResults()[0];
        }
        SmallVector<int8_t, 4> kinds;
        for (Value a : args)
            kinds.push_back(kindOfType(a.getType()));
        SmallVector<NamedAttribute, 4> attrs{
            bb.getNamedAttr("slot_kinds", bb.getDenseI8ArrayAttr(kinds)),
            bb.getNamedAttr("_call_kind", bb.getStringAttr("segmentation_unknown")),
            bb.getNamedAttr("_result_kind",
                            bb.getIntegerAttr(bb.getIntegerType(8), kindOfType(resultType)))};
        SmallVector<Value, 4> operands{callback};
        operands.append(args.begin(), args.end());
        auto ext = PapExtendOp::create(bb, loc, TypeRange{resultType}, operands, attrs);
        return ext.getResult();
    }

    // A cursor over the whole of `array`, an immutable input.
    Value publishedCursor(Value array) {
        auto c = SpanCursorOp::create(b, loc, cursorOfKind(elemKind), array);
        c.setPublished(true);
        return c;
    }

    // The length of `array` as an i32 and as an i64.
    std::pair<Value, Value> lengthOf(Value array) {
        auto len = SpanLengthOp::create(b, loc, i32(), SpanFamily::Array, array);
        len.setPublished(true);
        Value n32 = len;
        Value n64 = arith::ExtUIOp::create(b, loc, i64(), n32);
        return {n32, n64};
    }

    // Allocates the result array for `n32` elements and returns it with its cursor.
    std::pair<Value, Value> allocResult(Value n32) {
        auto alloc = SpanAllocOp::create(b, loc, ValueType::get(ctx),
                                         cursorOfKind(resultKind), n32);
        return {alloc.getBuffer(), alloc.getCursor()};
    }

public:
    // map, or indexed_map when `offset` is set: the result's element i is f(a[i]),
    // or f(offset + i, a[i]).
    Value mapLike(Value array, Value offset) {
        auto [n32, n64] = lengthOf(array);
        Value in = publishedCursor(array);
        auto ow = allocResult(n32);
        Value out = ow.first, w = ow.second;
        Type elemTy = typeOfKind(ctx, elemKind);
        Type resTy = typeOfKind(ctx, resultKind);
        Value rin = resolve(array), rout = resolve(out);
        scf::ForOp::create(b, loc, i64Const(b, 0), n64, i64Const(b, 1), ValueRange{rin, rout},
            [&](OpBuilder &bb, Location l, Value i, ValueRange bases) {
                Value x = load(bb, l, elemTy, bases[0], in, i);
                Value y;
                if (offset) {
                    Value idx = arith::AddIOp::create(bb, l, offset, i);
                    y = call(bb, ValueRange{idx, x}, resTy);
                } else {
                    y = call(bb, ValueRange{x}, resTy);
                }
                store(bb, l, bases[1], w, i, y);
                scf::YieldOp::create(bb, l, bases);
            });
        SpanFinishOp::create(b, loc, out, w);
        return out;
    }

    // initialize: element i is f(offset + i), for i in [0, size); a negative
    // size gives an empty array.
    Value initialize(Value size, Value offset) {
        Value n64 = arith::MaxSIOp::create(b, loc, size, i64Const(b, 0));
        Value n32 = arith::TruncIOp::create(b, loc, i32(), n64);
        auto ow = allocResult(n32);
        Value out = ow.first, w = ow.second;
        Type resTy = typeOfKind(ctx, resultKind);
        Value rout = resolve(out);
        scf::ForOp::create(b, loc, i64Const(b, 0), n64, i64Const(b, 1), ValueRange{rout},
            [&](OpBuilder &bb, Location l, Value i, ValueRange bases) {
                Value idx = arith::AddIOp::create(bb, l, offset, i);
                Value y = call(bb, ValueRange{idx}, resTy);
                store(bb, l, bases[0], w, i, y);
                scf::YieldOp::create(bb, l, bases);
            });
        SpanFinishOp::create(b, loc, out, w);
        return out;
    }

    // foldl, or foldr when `reverse`: acc = f(a[j], acc) for j ascending, or
    // descending from n - 1.
    Value fold(Value acc0, Value array, bool reverse) {
        auto [n32, n64] = lengthOf(array);
        (void)n32;
        Value in = publishedCursor(array);
        Type elemTy = typeOfKind(ctx, elemKind);
        Type accTy = acc0.getType();
        Value last = arith::SubIOp::create(b, loc, n64, i64Const(b, 1));
        Value rin = resolve(array);
        auto loop = scf::ForOp::create(b, loc, i64Const(b, 0), n64, i64Const(b, 1), ValueRange{acc0, rin},
            [&](OpBuilder &bb, Location l, Value i, ValueRange iter) {
                Value j = reverse ? Value(arith::SubIOp::create(bb, l, last, i)) : i;
                Value x = load(bb, l, elemTy, iter[1], in, j);
                Value next = call(bb, ValueRange{x, iter[0]}, accTy);
                scf::YieldOp::create(bb, l, ValueRange{next, iter[1]});
            });
        return loop.getResult(0);
    }
};

struct EcoSpanTemplatePass
    : public PassWrapper<EcoSpanTemplatePass, OperationPass<ModuleOp>> {
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(EcoSpanTemplatePass)

    StringRef getArgument() const override { return "eco-span-template"; }
    StringRef getDescription() const override {
        return "Expand the JsArray callback ops (eco.array.map, ...) into span loops";
    }
    void getDependentDialects(DialectRegistry &registry) const override {
        registry.insert<arith::ArithDialect, scf::SCFDialect>();
    }

    void runOnOperation() override {
        SmallVector<Operation *> ops;
        getOperation().walk([&](Operation *op) {
            if (isa<ArrayMapOp, ArrayIndexedMapOp, ArrayInitializeOp, ArrayFoldlOp, ArrayFoldrOp>(op))
                ops.push_back(op);
        });
        if (ops.empty())
            return;
        int64_t direct[5] = {0, 0, 0, 0, 0}, generic[5] = {0, 0, 0, 0, 0};
        for (Operation *op : ops) {
            int k = isa<ArrayMapOp>(op) ? kMap : isa<ArrayIndexedMapOp>(op) ? kIndexedMap
                  : isa<ArrayInitializeOp>(op) ? kInitialize : isa<ArrayFoldlOp>(op) ? kFoldl : kFoldr;
            (op->getAttr("callee") ? direct : generic)[k]++;
            if (auto m = dyn_cast<ArrayMapOp>(op)) {
                TemplateExpander e(m);
                e.replaceWith(e.mapLike(m.getArray(), Value()));
            } else if (auto m = dyn_cast<ArrayIndexedMapOp>(op)) {
                TemplateExpander e(m);
                e.replaceWith(e.mapLike(m.getArray(), m.getOffset()));
            } else if (auto m = dyn_cast<ArrayInitializeOp>(op)) {
                TemplateExpander e(m);
                e.replaceWith(e.initialize(m.getSize(), m.getOffset()));
            } else if (auto m = dyn_cast<ArrayFoldlOp>(op)) {
                TemplateExpander e(m);
                e.replaceWith(e.fold(m.getAcc(), m.getArray(), /*reverse=*/false));
            } else {
                auto f = cast<ArrayFoldrOp>(op);
                TemplateExpander e(f);
                e.replaceWith(e.fold(f.getAcc(), f.getArray(), /*reverse=*/true));
            }
        }
        if (::getenv("ECO_SPAN_TEMPLATE_REPORT")) {
            for (int k = 0; k < 5; ++k)
                if (direct[k] || generic[k])
                    std::fprintf(stderr, "[span-template] %s direct=%lld generic=%lld\n", kKindNames[k],
                                 static_cast<long long>(direct[k]), static_cast<long long>(generic[k]));
        }
    }
};

} // namespace

namespace eco {

std::unique_ptr<Pass> createEcoSpanTemplatePass() {
    return std::make_unique<EcoSpanTemplatePass>();
}

} // namespace eco
