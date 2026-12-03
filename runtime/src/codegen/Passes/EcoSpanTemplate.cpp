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
// The order of the callback calls is kept only where the result depends on it
// (foldl first to last, foldr last to first); map, indexed_map and initialize go
// first to last because it is the cheaper walk. A template does not keep a
// kernel's call order for the sake of Debug.log alone (SPAN_014).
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
#include "mlir/Dialect/Func/IR/FuncOps.h"
#include "mlir/Dialect/SCF/IR/SCF.h"
#include "mlir/IR/Builders.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/Pass/Pass.h"

#include "../EcoDialect.h"
#include "../EcoOps.h"
#include "../Passes.h"

#include <cstdio>
#include <functional>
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

//===----------------------------------------------------------------------===//
// String templates (plans/eco-span-04-string.md P4)
//===----------------------------------------------------------------------===//

// Adds a private kernel declaration of `name` with type `ft` to `m` unless it
// has one (the String unit scratch helpers, RuntimeExports.h).
void ensureKernelDecl(ModuleOp m, StringRef name, FunctionType ft) {
    if (m.lookupSymbol<func::FuncOp>(name))
        return;
    OpBuilder b(m.getContext());
    b.setInsertionPointToEnd(m.getBody());
    auto f = func::FuncOp::create(b, m.getLoc(), name, ft);
    f.setPrivate();
    f->setAttr("is_kernel", b.getBoolAttr(true));
}

// The String callback ops, for the census.
enum StringKind : int { kSFoldl = 0, kSFoldr, kSAny, kSAll, kSMap, kSFilter, kSIsSubChar, kSReverse };
const char *const kStringKindNames[] = {"string.foldl", "string.foldr", "string.any",   "string.all",
                                        "string.map",   "string.filter", "parser.is_sub_char", "string.reverse"};

/**
 * Expands one String callback op (eco.string.foldl, ..., eco.parser.is_sub_char) in place: the String is
 * flattened (a rope copied; eco.string.flat), then an scf.if on its width runs a u16 or a u8 body over a
 * String cursor. Each body reads code points with eco.span.read_char (foldr: eco.span.read_char_back)
 * and calls the callback, which may collect: SpanGCSafety rebuilds the cursor after each call from the
 * flat String. The Empty constant needs no case of its own: its cursor is empty, so no body iterates.
 */
class StringTemplateExpander {
public:
    template <typename OpT>
    explicit StringTemplateExpander(OpT typedOp)
        : op(typedOp.getOperation()), b(typedOp), loc(typedOp.getLoc()), ctx(typedOp.getContext()),
          callback(typedOp.getCallback()), callee(typedOp.getCalleeAttr()) {
        for (Value v : typedOp.getCaptures())
            captures.push_back(v);
    }

    // eco.string.reverse, which has no callback.
    explicit StringTemplateExpander(StringReverseOp r)
        : op(r.getOperation()), b(r), loc(r.getLoc()), ctx(r.getContext()) {}

    void replaceWith(Value result) {
        op->getResult(0).replaceAllUsesWith(result);
        op->erase();
    }

    // foldl, foldr, any, all, map, filter, reverse over a String without flattening it: `walk` (below)
    // visits each code point, first to last or (foldr, reverse) last to first, and `step` folds it into
    // the carried values. Only the folds need their order (SPAN_014); the others go forward because it is
    // the cheaper walk, except reverse, which builds its result back to front.
    Value templ(StringKind kind, Value str, Value acc) {
        ModuleOp m = op->getParentOfType<ModuleOp>();
        declareWalkHelpers(m);
        bool scratchBuilt = kind == kSMap || kind == kSFilter;
        if (scratchBuilt) {
            ensureKernelDecl(m, "eco_string_scratch_mark", FunctionType::get(ctx, {}, {i64()}));
            ensureKernelDecl(m, "eco_string_scratch_push_cp", FunctionType::get(ctx, {i64()}, {}));
            ensureKernelDecl(m, "eco_string_scratch_finish",
                             FunctionType::get(ctx, {i64()}, {ValueType::get(ctx)}));
        }
        Value mark = scratchBuilt ? scratch(b, loc, "eco_string_scratch_mark", {}, {i64()})[0] : Value();
        SmallVector<Value> inits;
        SmallVector<Type> types;
        if (kind == kSFoldl || kind == kSFoldr) {
            inits.push_back(acc);
            types.push_back(acc.getType());
        } else if (kind == kSAny || kind == kSAll) {
            inits.push_back(arith::ConstantOp::create(b, loc, b.getBoolAttr(kind == kSAll)));
            types.push_back(b.getI1Type());
        }
        Type accTy = acc ? acc.getType() : Type();
        // A named lambda: StepFn is a function_ref, which does not own what it refers to.
        auto stepImpl = [&](OpBuilder &bb, Location l, Value cp, ValueRange carried) -> SmallVector<Value> {
            switch (kind) {
            case kSFoldl:
            case kSFoldr:
                return {call(bb, l, ValueRange{cp, carried[0]}, accTy)};
            case kSAny:
            case kSAll: {
                Value r = call(bb, l, ValueRange{cp}, ValueType::get(ctx));
                return {UnboxOp::create(bb, l, bb.getI1Type(), r)};
            }
            case kSMap: {
                Value r = call(bb, l, ValueRange{cp}, getEcoCharType(ctx));
                scratch(bb, l, "eco_string_scratch_push_cp", {arith::ExtUIOp::create(bb, l, i64(), r)}, {});
                return {};
            }
            default: { // filter: the Char read is pushed back as the units it was
                Value r = call(bb, l, ValueRange{cp}, ValueType::get(ctx));
                Value keep = UnboxOp::create(bb, l, bb.getI1Type(), r);
                scf::IfOp::create(bb, l, keep, [&](OpBuilder &b4, Location l4) {
                    scratch(b4, l4, "eco_string_scratch_push_cp", {arith::ExtUIOp::create(b4, l4, i64(), cp)}, {});
                    scf::YieldOp::create(b4, l4);
                });
                return {};
            }
            }
        };
        StepFn step = stepImpl;
        KeepFn keep = nullptr;
        if (kind == kSAny) // stop once a Char is accepted
            keep = [&](OpBuilder &bb, Location l, ValueRange carried) -> Value {
                return arith::XOrIOp::create(bb, l, carried[0], arith::ConstantOp::create(bb, l, bb.getBoolAttr(true)));
            };
        else if (kind == kSAll) // stop once a Char is rejected
            keep = [&](OpBuilder &, Location, ValueRange carried) -> Value { return carried[0]; };
        SmallVector<Value> out = walk(str, /*backward=*/kind == kSFoldr, inits, types, step, keep);
        switch (kind) {
        case kSFoldl:
        case kSFoldr:
            return out[0];
        case kSAny:
        case kSAll:
            return BoxOp::create(b, loc, ValueType::get(ctx), out[0]);
        default:
            return scratch(b, loc, "eco_string_scratch_finish", {mark}, {ValueType::get(ctx)})[0];
        }
    }

    // String.reverse: a flat String into one String of its length and width (eco.span.alloc, read from the
    // end with read_char_back, written forward with write_char, no GC point between); a rope backward over
    // its leaves into the unit scratch, whose finish picks the width.
    Value reverse(Value str) {
        ModuleOp m = op->getParentOfType<ModuleOp>();
        declareWalkHelpers(m);
        ensureKernelDecl(m, "eco_string_scratch_mark", FunctionType::get(ctx, {}, {i64()}));
        ensureKernelDecl(m, "eco_string_scratch_push_cp", FunctionType::get(ctx, {i64()}, {}));
        ensureKernelDecl(m, "eco_string_scratch_finish", FunctionType::get(ctx, {i64()}, {ValueType::get(ctx)}));
        Value isRope = ropeTest(b, loc, str);
        auto ifOp = scf::IfOp::create(b, loc, isRope,
            [&](OpBuilder &bb, Location l) {
                OpBuilder saved = b;
                b = bb;
                Value mark = scratch(b, l, "eco_string_scratch_mark", {}, {i64()})[0];
                walk(str, /*backward=*/true, {}, {},
                     [&](OpBuilder &b2, Location l2, Value cp, ValueRange) -> SmallVector<Value> {
                         scratch(b2, l2, "eco_string_scratch_push_cp", {arith::ExtUIOp::create(b2, l2, i64(), cp)}, {});
                         return {};
                     },
                     nullptr);
                Value r = scratch(b, l, "eco_string_scratch_finish", {mark}, {ValueType::get(ctx)})[0];
                b = saved;
                scf::YieldOp::create(bb, l, ValueRange{r});
            },
            [&](OpBuilder &bb, Location l) {
                OpBuilder saved = b;
                b = bb;
                Value r = byWidth(str, [&](OpBuilder &b2, Location l2, SpanCursorType ct) -> Value {
                    auto len = SpanLengthOp::create(b2, l2, i64(), SpanFamily::String, str);
                    len.setPublished(true);
                    Value n32 = arith::TruncIOp::create(b2, l2, b2.getI32Type(), len);
                    auto alloc = SpanAllocOp::create(b2, l2, ValueType::get(ctx), ct, n32);
                    auto src = SpanCursorOp::create(b2, l2, ct, str);
                    src.setPublished(true);
                    auto loop = scf::WhileOp::create(b2, l2, TypeRange{i64(), ct}, ValueRange{len, alloc.getCursor()},
                        [&](OpBuilder &b3, Location l3, ValueRange args) {
                            Value more = arith::CmpIOp::create(b3, l3, arith::CmpIPredicate::sgt, args[0],
                                                              i64Const(b3, l3, 0));
                            scf::ConditionOp::create(b3, l3, more, args);
                        },
                        [&](OpBuilder &b3, Location l3, ValueRange args) {
                            auto rb = SpanReadCharBackOp::create(b3, l3, b3.getI32Type(), i64(), str, src, args[0]);
                            Value w = SpanWriteCharOp::create(b3, l3, ct, alloc.getBuffer(), args[1], rb.getCodePoint());
                            scf::YieldOp::create(b3, l3, ValueRange{rb.getStart(), w});
                        });
                    SpanFinishOp::create(b2, l2, alloc.getBuffer(), loop.getResult(1));
                    return alloc.getBuffer();
                });
                b = saved;
                scf::YieldOp::create(bb, l, ValueRange{r});
            });
        return ifOp.getResult(0);
    }

    // parser.is_sub_char, with the kernel's contract (ParserExports.cpp): -1 when `offset` is outside
    // the String or the predicate rejects the Char there, -2 when it accepts a newline, and otherwise
    // the offset after the Char: 2 units on after any surrogate unit, 1 after any other.
    Value isSubChar(Value offset, Value str) {
        Value f = StringFlatOp::create(b, loc, ValueType::get(ctx), str);
        auto len = SpanLengthOp::create(b, loc, i64(), SpanFamily::String, f);
        len.setPublished(true);
        Value nonNeg = arith::CmpIOp::create(b, loc, arith::CmpIPredicate::sge, offset, i64Const(b, loc, 0));
        Value below = arith::CmpIOp::create(b, loc, arith::CmpIPredicate::slt, offset, len);
        Value inRange = arith::AndIOp::create(b, loc, nonNeg, below);
        auto outer = scf::IfOp::create(b, loc, inRange,
            [&](OpBuilder &bb, Location l) {
                OpBuilder saved = b;
                b = bb;
                Value r = byWidth(f, [&](OpBuilder &b2, Location l2, SpanCursorType ct) -> Value {
                    auto c0 = SpanCursorOp::create(b2, l2, ct, f);
                    c0.setPublished(true);
                    Value c1 = SpanAdvanceOp::create(b2, l2, ct, c0, offset);
                    auto ru = SpanReadOp::create(b2, l2, i64(), ct, f, c1);
                    auto rc = SpanReadCharOp::create(b2, l2, b2.getI32Type(), ct, f, c1);
                    Value res = call(b2, l2, ValueRange{rc.getCodePoint()}, ValueType::get(ctx));
                    Value keep = UnboxOp::create(b2, l2, b2.getI1Type(), res);
                    Value unit = ru.getValue();
                    Value surr = arith::CmpIOp::create(b2, l2, arith::CmpIPredicate::eq,
                        arith::AndIOp::create(b2, l2, unit, i64Const(b2, l2, 0xF800)), i64Const(b2, l2, 0xD800));
                    Value adv = arith::SelectOp::create(b2, l2, surr, i64Const(b2, l2, 2), i64Const(b2, l2, 1));
                    Value next = arith::AddIOp::create(b2, l2, offset, adv);
                    Value cp64 = arith::ExtUIOp::create(b2, l2, i64(), rc.getCodePoint());
                    Value nl = arith::CmpIOp::create(b2, l2, arith::CmpIPredicate::eq, cp64, i64Const(b2, l2, 10));
                    Value accepted = arith::SelectOp::create(b2, l2, nl, i64Const(b2, l2, -2), next);
                    return arith::SelectOp::create(b2, l2, keep, accepted, i64Const(b2, l2, -1));
                });
                b = saved;
                scf::YieldOp::create(bb, l, ValueRange{r});
            },
            [&](OpBuilder &bb, Location l) { scf::YieldOp::create(bb, l, ValueRange{i64Const(bb, l, -1)}); });
        return outer.getResult(0);
    }

private:
    Operation *op;
    OpBuilder b;
    Location loc;
    MLIRContext *ctx;
    Value callback;
    FlatSymbolRefAttr callee;
    SmallVector<Value, 4> captures;

    Type i64() { return b.getI64Type(); }
    Value i64Const(OpBuilder &bb, Location l, int64_t v) {
        return arith::ConstantOp::create(bb, l, bb.getI64IntegerAttr(v));
    }

    // Calls a String unit scratch helper.
    SmallVector<Value, 1> scratch(OpBuilder &bb, Location l, StringRef name, ValueRange args, TypeRange results) {
        auto c = CallOp::create(bb, l, results, args, FlatSymbolRefAttr::get(ctx, name), nullptr, nullptr);
        return SmallVector<Value, 1>(c.getResults().begin(), c.getResults().end());
    }

    // The callbacks of `walk`: `StepFn` folds one code point (i32) into the carried values and returns
    // the next ones; `KeepFn`, when given, says from the carried values whether to go on.
    using StepFn = llvm::function_ref<SmallVector<Value>(OpBuilder &, Location, Value, ValueRange)>;
    using KeepFn = std::function<Value(OpBuilder &, Location, ValueRange)>;

    void declareWalkHelpers(ModuleOp m) {
        ensureKernelDecl(m, "eco_string_leaves_mark", FunctionType::get(ctx, {}, {i64()}));
        ensureKernelDecl(m, "eco_string_leaves_push", FunctionType::get(ctx, {ValueType::get(ctx)}, {i64()}));
        ensureKernelDecl(m, "eco_string_leaf_at", FunctionType::get(ctx, {i64(), i64()}, {ValueType::get(ctx)}));
        ensureKernelDecl(m, "eco_string_leaves_pop", FunctionType::get(ctx, {i64()}, {}));
    }

    Value ropeTest(OpBuilder &bb, Location l, Value str) {
        Value r = StringShapeOp::create(bb, l, bb.getI32Type(), str);
        return arith::CmpIOp::create(bb, l, arith::CmpIPredicate::eq, r,
                                     arith::ConstantOp::create(bb, l, bb.getI32IntegerAttr(3)));
    }

    Value isHighSurrogate(OpBuilder &bb, Location l, Value u) {
        Value m = arith::AndIOp::create(bb, l, u, i64Const(bb, l, 0xFC00));
        return arith::CmpIOp::create(bb, l, arith::CmpIPredicate::eq, m, i64Const(bb, l, 0xD800));
    }
    Value isLowSurrogate(OpBuilder &bb, Location l, Value u) {
        Value m = arith::AndIOp::create(bb, l, u, i64Const(bb, l, 0xFC00));
        return arith::CmpIOp::create(bb, l, arith::CmpIPredicate::eq, m, i64Const(bb, l, 0xDC00));
    }
    // The code point of the pair `hi`, `lo` (i64 units), as i32.
    Value combine(OpBuilder &bb, Location l, Value hi, Value lo) {
        Value h = arith::ShLIOp::create(bb, l, arith::SubIOp::create(bb, l, hi, i64Const(bb, l, 0xD800)), i64Const(bb, l, 10));
        Value v = arith::AddIOp::create(bb, l, arith::AddIOp::create(bb, l, h,
                      arith::SubIOp::create(bb, l, lo, i64Const(bb, l, 0xDC00))), i64Const(bb, l, 0x10000));
        return arith::TruncIOp::create(bb, l, bb.getI32Type(), v);
    }
    Value toChar(OpBuilder &bb, Location l, Value u) { return arith::TruncIOp::create(bb, l, bb.getI32Type(), u); }
    // The unit (i64) at position `pos` of `leaf`, through the cursor `c` at its start.
    Value unitAt(OpBuilder &bb, Location l, Value leaf, Value c, SpanCursorType ct, Value pos) {
        Value c1 = SpanAdvanceOp::create(bb, l, ct, c, pos);
        return SpanReadOp::create(bb, l, i64(), ct, leaf, c1).getValue();
    }

    // `keep(carried)`, or true without one.
    Value going(OpBuilder &bb, Location l, const KeepFn &keep, ValueRange carried) {
        return keep ? keep(bb, l, carried) : Value(arith::ConstantOp::create(bb, l, bb.getBoolAttr(true)));
    }

    // Calls `step` on `cp` when `cond`, else passes `carried` through; returns the carried values after.
    SmallVector<Value> stepIf(OpBuilder &bb, Location l, Value cond, Value cp, ValueRange carried,
                              TypeRange types, StepFn step) {
        auto ifOp = scf::IfOp::create(bb, l, cond,
            [&](OpBuilder &b2, Location l2) { scf::YieldOp::create(b2, l2, step(b2, l2, cp, carried)); },
            [&](OpBuilder &b2, Location l2) { scf::YieldOp::create(b2, l2, carried); });
        (void)types;
        return SmallVector<Value>(ifOp.getResults().begin(), ifOp.getResults().end());
    }

    // Walks the code points of `str` (first to last, or last to first when `backward`) without flattening
    // it, threading `inits` (of `types`) through `step`, while `keep` (when given) holds. A rope's leaves are
    // pushed onto the rooted leaf stack and visited by an outer loop; a flat String is the one leaf. Per
    // leaf, its width picks a u8 or u16 inner loop over a span cursor. A surrogate pair split across two
    // leaves is handed over as `pending`: forward, a leaf's last unit that is a high surrogate (in a leaf
    // that is not the last) is not called but passed on, and the next leaf combines it with a first unit
    // that is a low surrogate, or calls it alone; backward, the mirror with a low surrogate. Every Char
    // reaches `step` once, as Elm sees the String. Returns the carried values after the walk.
    SmallVector<Value> walk(Value str, bool backward, ValueRange inits, TypeRange types, StepFn step,
                            KeepFn keep) {
        // One shape read (eco.string.shape, inline) says whether `str` is a rope and, when flat, its width; a
        // flat String then needs no runtime call: it is the one leaf, and the leaf stack is used only
        // for a rope.
        Value shape = StringShapeOp::create(b, loc, b.getI32Type(), str);
        Value isRope = arith::CmpIOp::create(b, loc, arith::CmpIPredicate::eq, shape,
                                             arith::ConstantOp::create(b, loc, b.getI32IntegerAttr(3)));
        Value flatU16 = arith::CmpIOp::create(b, loc, arith::CmpIPredicate::eq, shape,
                                              arith::ConstantOp::create(b, loc, b.getI32IntegerAttr(2)));
        auto nIf = scf::IfOp::create(b, loc, isRope,
            [&](OpBuilder &bb, Location l) {
                Value mk = scratch(bb, l, "eco_string_leaves_mark", {}, {i64()})[0];
                Value k = scratch(bb, l, "eco_string_leaves_push", {str}, {i64()})[0];
                scf::YieldOp::create(bb, l, ValueRange{mk, k});
            },
            [&](OpBuilder &bb, Location l) {
                scf::YieldOp::create(bb, l, ValueRange{i64Const(bb, l, 0), i64Const(bb, l, 1)});
            });
        Value mark = nIf.getResult(0);
        Value n = nIf.getResult(1);
        SmallVector<Value> oInits{i64Const(b, loc, 0), i64Const(b, loc, 0)}; // leaves done, pending unit
        oInits.append(inits.begin(), inits.end());
        SmallVector<Type> oTypes{i64(), i64()};
        oTypes.append(types.begin(), types.end());
        auto outer = scf::WhileOp::create(b, loc, oTypes, oInits,
            [&](OpBuilder &b2, Location l2, ValueRange args) {
                Value more = arith::CmpIOp::create(b2, l2, arith::CmpIPredicate::slt, args[0], n);
                more = arith::AndIOp::create(b2, l2, more, going(b2, l2, keep, args.drop_front(2)));
                scf::ConditionOp::create(b2, l2, more, args);
            },
            [&](OpBuilder &b3, Location l3, ValueRange args) {
                Value done = args[0];
                Value idx = backward ? Value(arith::SubIOp::create(b3, l3,
                                                 arith::SubIOp::create(b3, l3, n, done), i64Const(b3, l3, 1)))
                                     : done;
                auto leafIf = scf::IfOp::create(b3, l3, isRope,
                    [&](OpBuilder &b4, Location l4) {
                        scf::YieldOp::create(b4, l4, scratch(b4, l4, "eco_string_leaf_at", {mark, idx},
                                                             {ValueType::get(ctx)}));
                    },
                    [&](OpBuilder &b4, Location l4) { scf::YieldOp::create(b4, l4, ValueRange{str}); });
                Value leaf = leafIf.getResult(0);
                Value isLast = arith::CmpIOp::create(b3, l3, arith::CmpIPredicate::eq,
                    arith::AddIOp::create(b3, l3, done, i64Const(b3, l3, 1)), n);
                auto wq = scf::IfOp::create(b3, l3, isRope,
                    [&](OpBuilder &b4, Location l4) {
                        scf::YieldOp::create(b4, l4, ValueRange{StringWidthOp::create(b4, l4, b4.getI1Type(), leaf)});
                    },
                    [&](OpBuilder &b4, Location l4) { scf::YieldOp::create(b4, l4, ValueRange{flatU16}); });
                Value isU16 = wq.getResult(0);
                auto wIf = scf::IfOp::create(b3, l3, isU16,
                    [&](OpBuilder &b4, Location l4) {
                        auto ct = SpanCursorType::get(ctx, SpanFamily::String, SpanElem::U16);
                        scf::YieldOp::create(b4, l4, backward
                            ? leafBack16(b4, l4, leaf, ct, isLast, args[1], args.drop_front(2), types, step, keep)
                            : leafFwd16(b4, l4, leaf, ct, isLast, args[1], args.drop_front(2), types, step, keep));
                    },
                    [&](OpBuilder &b4, Location l4) {
                        auto ct = SpanCursorType::get(ctx, SpanFamily::String, SpanElem::U8);
                        scf::YieldOp::create(b4, l4,
                            leaf8(b4, l4, leaf, ct, backward, args[1], args.drop_front(2), types, step, keep));
                    });
                SmallVector<Value> next{arith::AddIOp::create(b3, l3, done, i64Const(b3, l3, 1))};
                next.append(wIf.getResults().begin(), wIf.getResults().end());
                scf::YieldOp::create(b3, l3, next);
            });
        scf::IfOp::create(b, loc, isRope, [&](OpBuilder &bb, Location l) {
            scratch(bb, l, "eco_string_leaves_pop", {mark}, {});
            scf::YieldOp::create(bb, l);
        });
        return SmallVector<Value>(outer.getResults().begin() + 2, outer.getResults().end());
    }

    // A u8 leaf: a pending surrogate from the previous leaf is called alone first (a u8 leaf has no low
    // surrogate to pair it with), then every byte, forward or backward. Never leaves a unit pending.
    // Returns {pending (0), carried...}.
    SmallVector<Value> leaf8(OpBuilder &bb, Location l, Value leaf, SpanCursorType ct, bool backward,
                             Value pending, ValueRange carried, TypeRange types, StepFn step, const KeepFn &keep) {
        Value hasPending = arith::CmpIOp::create(bb, l, arith::CmpIPredicate::ne, pending, i64Const(bb, l, 0));
        SmallVector<Value> c0 = stepIf(bb, l, hasPending, toChar(bb, l, pending), carried, types, step);
        auto cur = SpanCursorOp::create(bb, l, ct, leaf);
        cur.setPublished(true);
        SmallVector<Value> res;
        if (!backward) {
            SmallVector<Value> inits{cur};
            inits.append(c0.begin(), c0.end());
            SmallVector<Type> ts{ct};
            ts.append(types.begin(), types.end());
            auto loop = scf::WhileOp::create(bb, l, ts, inits,
                [&](OpBuilder &b2, Location l2, ValueRange a) {
                    Value ok = SpanRequireOp::create(b2, l2, b2.getI1Type(), a[0], i64Const(b2, l2, 1));
                    ok = arith::AndIOp::create(b2, l2, ok, going(b2, l2, keep, a.drop_front(1)));
                    scf::ConditionOp::create(b2, l2, ok, a);
                },
                [&](OpBuilder &b3, Location l3, ValueRange a) {
                    auto rc = SpanReadCharOp::create(b3, l3, b3.getI32Type(), ct, leaf, a[0]);
                    SmallVector<Value> y{rc.getResult()};
                    SmallVector<Value> nx = step(b3, l3, rc.getCodePoint(), a.drop_front(1));
                    y.append(nx.begin(), nx.end());
                    scf::YieldOp::create(b3, l3, y);
                });
            res.assign(loop.getResults().begin() + 1, loop.getResults().end());
        } else {
            auto len = SpanLengthOp::create(bb, l, i64(), SpanFamily::String, leaf);
            len.setPublished(true);
            SmallVector<Value> inits{len, cur};
            inits.append(c0.begin(), c0.end());
            SmallVector<Type> ts{i64(), ct};
            ts.append(types.begin(), types.end());
            auto loop = scf::WhileOp::create(bb, l, ts, inits,
                [&](OpBuilder &b2, Location l2, ValueRange a) {
                    Value ok = arith::CmpIOp::create(b2, l2, arith::CmpIPredicate::sgt, a[0], i64Const(b2, l2, 0));
                    ok = arith::AndIOp::create(b2, l2, ok, going(b2, l2, keep, a.drop_front(2)));
                    scf::ConditionOp::create(b2, l2, ok, a);
                },
                [&](OpBuilder &b3, Location l3, ValueRange a) {
                    auto rb = SpanReadCharBackOp::create(b3, l3, b3.getI32Type(), i64(), leaf, a[1], a[0]);
                    SmallVector<Value> y{rb.getStart(), a[1]};
                    SmallVector<Value> nx = step(b3, l3, rb.getCodePoint(), a.drop_front(2));
                    y.append(nx.begin(), nx.end());
                    scf::YieldOp::create(b3, l3, y);
                });
            res.assign(loop.getResults().begin() + 2, loop.getResults().end());
        }
        SmallVector<Value> out{i64Const(bb, l, 0)};
        out.append(res.begin(), res.end());
        return out;
    }

    // A u16 leaf, forward. Entry: a pending high surrogate combines with a first unit that is a low
    // surrogate (one call, start one unit in), else is called alone. Main loop while at least two units
    // remain, so read_char sees whole pairs. Tail: a last unit that is a high surrogate in a leaf that is
    // not the String's last is returned pending; any other last unit is called. Returns {pending, carried...}.
    SmallVector<Value> leafFwd16(OpBuilder &bb, Location l, Value leaf, SpanCursorType ct, Value isLast,
                                 Value pending, ValueRange carried, TypeRange types, StepFn step,
                                 const KeepFn &keep) {
        auto cur = SpanCursorOp::create(bb, l, ct, leaf);
        cur.setPublished(true);
        Value hasPending = arith::CmpIOp::create(bb, l, arith::CmpIPredicate::ne, pending, i64Const(bb, l, 0));
        // entry
        SmallVector<Type> entryTypes{ct};
        entryTypes.append(types.begin(), types.end());
        auto entry = scf::IfOp::create(bb, l, hasPending,
            [&](OpBuilder &b2, Location l2) {
                Value u = unitAt(b2, l2, leaf, cur, ct, i64Const(b2, l2, 0));
                Value pairs = isLowSurrogate(b2, l2, u);
                Value cp = arith::SelectOp::create(b2, l2, pairs, combine(b2, l2, pending, u), toChar(b2, l2, pending));
                SmallVector<Value> nx = step(b2, l2, cp, carried);
                Value skip = arith::SelectOp::create(b2, l2, pairs, i64Const(b2, l2, 1), i64Const(b2, l2, 0));
                SmallVector<Value> y{SpanAdvanceOp::create(b2, l2, ct, cur, skip)};
                y.append(nx.begin(), nx.end());
                scf::YieldOp::create(b2, l2, y);
            },
            [&](OpBuilder &b2, Location l2) {
                SmallVector<Value> y{cur};
                y.append(carried.begin(), carried.end());
                scf::YieldOp::create(b2, l2, y);
            });
        // main
        auto loop = scf::WhileOp::create(bb, l, entryTypes, entry.getResults(),
            [&](OpBuilder &b2, Location l2, ValueRange a) {
                Value ok = SpanRequireOp::create(b2, l2, b2.getI1Type(), a[0], i64Const(b2, l2, 2));
                ok = arith::AndIOp::create(b2, l2, ok, going(b2, l2, keep, a.drop_front(1)));
                scf::ConditionOp::create(b2, l2, ok, a);
            },
            [&](OpBuilder &b3, Location l3, ValueRange a) {
                auto rc = SpanReadCharOp::create(b3, l3, b3.getI32Type(), ct, leaf, a[0]);
                SmallVector<Value> y{rc.getResult()};
                SmallVector<Value> nx = step(b3, l3, rc.getCodePoint(), a.drop_front(1));
                y.append(nx.begin(), nx.end());
                scf::YieldOp::create(b3, l3, y);
            });
        // tail: at most one unit left
        Value c = loop.getResult(0);
        SmallVector<Value> after(loop.getResults().begin() + 1, loop.getResults().end());
        Value one = SpanRequireOp::create(bb, l, bb.getI1Type(), c, i64Const(bb, l, 1));
        one = arith::AndIOp::create(bb, l, one, going(bb, l, keep, after));
        SmallVector<Type> outTypes{i64()};
        outTypes.append(types.begin(), types.end());
        auto tail = scf::IfOp::create(bb, l, one,
            [&](OpBuilder &b2, Location l2) {
                Value u = SpanReadOp::create(b2, l2, i64(), ct, leaf, c).getValue();
                Value notLast = arith::XOrIOp::create(b2, l2, isLast, arith::ConstantOp::create(b2, l2, b2.getBoolAttr(true)));
                Value hold = arith::AndIOp::create(b2, l2, isHighSurrogate(b2, l2, u), notLast);
                Value callIt = arith::XOrIOp::create(b2, l2, hold, arith::ConstantOp::create(b2, l2, b2.getBoolAttr(true)));
                SmallVector<Value> nx = stepIf(b2, l2, callIt, toChar(b2, l2, u), after, types, step);
                SmallVector<Value> y{arith::SelectOp::create(b2, l2, hold, u, i64Const(b2, l2, 0))};
                y.append(nx.begin(), nx.end());
                scf::YieldOp::create(b2, l2, y);
            },
            [&](OpBuilder &b2, Location l2) {
                SmallVector<Value> y{i64Const(b2, l2, 0)};
                y.append(after.begin(), after.end());
                scf::YieldOp::create(b2, l2, y);
            });
        (void)outTypes;
        return SmallVector<Value>(tail.getResults().begin(), tail.getResults().end());
    }

    // A u16 leaf, backward: the mirror of leafFwd16, with a pending low surrogate. Entry: it combines with a
    // last unit that is a high surrogate, else is called alone. Main loop while at least two units remain
    // before the position. Tail: a first unit that is a low surrogate in a leaf that is not the String's
    // first is returned pending; any other first unit is called.
    SmallVector<Value> leafBack16(OpBuilder &bb, Location l, Value leaf, SpanCursorType ct, Value isFirst,
                                  Value pending, ValueRange carried, TypeRange types, StepFn step,
                                  const KeepFn &keep) {
        auto cur = SpanCursorOp::create(bb, l, ct, leaf);
        cur.setPublished(true);
        auto lenOp = SpanLengthOp::create(bb, l, i64(), SpanFamily::String, leaf);
        lenOp.setPublished(true);
        Value len = lenOp;
        Value hasPending = arith::CmpIOp::create(bb, l, arith::CmpIPredicate::ne, pending, i64Const(bb, l, 0));
        auto entry = scf::IfOp::create(bb, l, hasPending,
            [&](OpBuilder &b2, Location l2) {
                Value last = arith::SubIOp::create(b2, l2, len, i64Const(b2, l2, 1));
                Value u = unitAt(b2, l2, leaf, cur, ct, last);
                Value pairs = isHighSurrogate(b2, l2, u);
                Value cp = arith::SelectOp::create(b2, l2, pairs, combine(b2, l2, u, pending), toChar(b2, l2, pending));
                SmallVector<Value> nx = step(b2, l2, cp, carried);
                SmallVector<Value> y{arith::SelectOp::create(b2, l2, pairs, last, len)};
                y.append(nx.begin(), nx.end());
                scf::YieldOp::create(b2, l2, y);
            },
            [&](OpBuilder &b2, Location l2) {
                SmallVector<Value> y{len};
                y.append(carried.begin(), carried.end());
                scf::YieldOp::create(b2, l2, y);
            });
        SmallVector<Value> inits{entry.getResult(0), cur};
        inits.append(entry.getResults().begin() + 1, entry.getResults().end());
        SmallVector<Type> ts{i64(), ct};
        ts.append(types.begin(), types.end());
        auto loop = scf::WhileOp::create(bb, l, ts, inits,
            [&](OpBuilder &b2, Location l2, ValueRange a) {
                Value ok = arith::CmpIOp::create(b2, l2, arith::CmpIPredicate::sge, a[0], i64Const(b2, l2, 2));
                ok = arith::AndIOp::create(b2, l2, ok, going(b2, l2, keep, a.drop_front(2)));
                scf::ConditionOp::create(b2, l2, ok, a);
            },
            [&](OpBuilder &b3, Location l3, ValueRange a) {
                auto rb = SpanReadCharBackOp::create(b3, l3, b3.getI32Type(), i64(), leaf, a[1], a[0]);
                SmallVector<Value> y{rb.getStart(), a[1]};
                SmallVector<Value> nx = step(b3, l3, rb.getCodePoint(), a.drop_front(2));
                y.append(nx.begin(), nx.end());
                scf::YieldOp::create(b3, l3, y);
            });
        Value pos = loop.getResult(0);
        Value c = loop.getResult(1);
        SmallVector<Value> after(loop.getResults().begin() + 2, loop.getResults().end());
        Value one = arith::CmpIOp::create(bb, l, arith::CmpIPredicate::eq, pos, i64Const(bb, l, 1));
        one = arith::AndIOp::create(bb, l, one, going(bb, l, keep, after));
        auto tail = scf::IfOp::create(bb, l, one,
            [&](OpBuilder &b2, Location l2) {
                Value u = SpanReadOp::create(b2, l2, i64(), ct, leaf, c).getValue();
                Value notFirst = arith::XOrIOp::create(b2, l2, isFirst, arith::ConstantOp::create(b2, l2, b2.getBoolAttr(true)));
                Value hold = arith::AndIOp::create(b2, l2, isLowSurrogate(b2, l2, u), notFirst);
                Value callIt = arith::XOrIOp::create(b2, l2, hold, arith::ConstantOp::create(b2, l2, b2.getBoolAttr(true)));
                SmallVector<Value> nx = stepIf(b2, l2, callIt, toChar(b2, l2, u), after, types, step);
                SmallVector<Value> y{arith::SelectOp::create(b2, l2, hold, u, i64Const(b2, l2, 0))};
                y.append(nx.begin(), nx.end());
                scf::YieldOp::create(b2, l2, y);
            },
            [&](OpBuilder &b2, Location l2) {
                SmallVector<Value> y{i64Const(b2, l2, 0)};
                y.append(after.begin(), after.end());
                scf::YieldOp::create(b2, l2, y);
            });
        return SmallVector<Value>(tail.getResults().begin(), tail.getResults().end());
    }

    // Emits `scf.if (eco.string.width f)` whose branches run `body` with a u16 and a u8 String cursor
    // type and yield its one result; returns the scf.if's result.
    Value byWidth(Value f, llvm::function_ref<Value(OpBuilder &, Location, SpanCursorType)> body) {
        Value isU16 = StringWidthOp::create(b, loc, b.getI1Type(), f);
        auto ifOp = scf::IfOp::create(b, loc, isU16,
            [&](OpBuilder &bb, Location l) {
                Value v = body(bb, l, SpanCursorType::get(ctx, SpanFamily::String, SpanElem::U16));
                scf::YieldOp::create(bb, l, ValueRange{v});
            },
            [&](OpBuilder &bb, Location l) {
                Value v = body(bb, l, SpanCursorType::get(ctx, SpanFamily::String, SpanElem::U8));
                scf::YieldOp::create(bb, l, ValueRange{v});
            });
        return ifOp.getResult(0);
    }

    // Calls the callback on `args`, returning a `resultType`: directly when the op names a callee
    // (with the captures first), else by applying the closure (`segmentation_unknown`).
    Value call(OpBuilder &bb, Location l, ValueRange args, Type resultType) {
        if (callee) {
            SmallVector<Value, 6> all(captures.begin(), captures.end());
            all.append(args.begin(), args.end());
            return CallOp::create(bb, l, TypeRange{resultType}, all, callee, nullptr, nullptr).getResults()[0];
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
        return PapExtendOp::create(bb, l, TypeRange{resultType}, operands, attrs).getResult();
    }
};

struct EcoSpanTemplatePass
    : public PassWrapper<EcoSpanTemplatePass, OperationPass<ModuleOp>> {
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(EcoSpanTemplatePass)

    StringRef getArgument() const override { return "eco-span-template"; }
    StringRef getDescription() const override {
        return "Expand the JsArray and String callback ops (eco.array.map, eco.string.map, ...) into span loops";
    }

    // Expands the String callback ops (plans/eco-span-04 P4).
    void expandStrings() {
        SmallVector<Operation *> ops;
        getOperation().walk([&](Operation *op) {
            if (isa<StringFoldlOp, StringFoldrOp, StringAnyOp, StringAllOp, StringMapOp, StringFilterOp,
                    ParserIsSubCharOp, StringReverseOp>(op))
                ops.push_back(op);
        });
        int64_t direct[8] = {}, generic[8] = {};
        for (Operation *op : ops) {
            int k = isa<StringFoldlOp>(op) ? kSFoldl : isa<StringFoldrOp>(op) ? kSFoldr
                  : isa<StringAnyOp>(op) ? kSAny : isa<StringAllOp>(op) ? kSAll
                  : isa<StringMapOp>(op) ? kSMap : isa<StringFilterOp>(op) ? kSFilter
                  : isa<StringReverseOp>(op) ? kSReverse : kSIsSubChar;
            (op->getAttr("callee") ? direct : generic)[k]++;
            if (auto o = dyn_cast<StringFoldlOp>(op)) {
                StringTemplateExpander e(o);
                e.replaceWith(e.templ(kSFoldl, o.getString(), o.getAcc()));
            } else if (auto o = dyn_cast<StringFoldrOp>(op)) {
                StringTemplateExpander e(o);
                e.replaceWith(e.templ(kSFoldr, o.getString(), o.getAcc()));
            } else if (auto o = dyn_cast<StringAnyOp>(op)) {
                StringTemplateExpander e(o);
                e.replaceWith(e.templ(kSAny, o.getString(), Value()));
            } else if (auto o = dyn_cast<StringAllOp>(op)) {
                StringTemplateExpander e(o);
                e.replaceWith(e.templ(kSAll, o.getString(), Value()));
            } else if (auto o = dyn_cast<StringMapOp>(op)) {
                StringTemplateExpander e(o);
                e.replaceWith(e.templ(kSMap, o.getString(), Value()));
            } else if (auto o = dyn_cast<StringFilterOp>(op)) {
                StringTemplateExpander e(o);
                e.replaceWith(e.templ(kSFilter, o.getString(), Value()));
            } else if (auto o = dyn_cast<StringReverseOp>(op)) {
                StringTemplateExpander e(o);
                e.replaceWith(e.reverse(o.getString()));
            } else {
                auto o2 = cast<ParserIsSubCharOp>(op);
                StringTemplateExpander e(o2);
                e.replaceWith(e.isSubChar(o2.getOffset(), o2.getString()));
            }
        }
        if (::getenv("ECO_SPAN_TEMPLATE_REPORT")) {
            for (int k = 0; k < 8; ++k)
                if (direct[k] || generic[k])
                    std::fprintf(stderr, "[span-template] %s direct=%lld generic=%lld\n", kStringKindNames[k],
                                 static_cast<long long>(direct[k]), static_cast<long long>(generic[k]));
        }
    }
    void getDependentDialects(DialectRegistry &registry) const override {
        registry.insert<arith::ArithDialect, scf::SCFDialect, func::FuncDialect>();
    }

    void runOnOperation() override {
        SmallVector<Operation *> ops;
        getOperation().walk([&](Operation *op) {
            if (isa<ArrayMapOp, ArrayIndexedMapOp, ArrayInitializeOp, ArrayFoldlOp, ArrayFoldrOp>(op))
                ops.push_back(op);
        });
        expandStrings();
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
