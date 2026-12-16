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

#include <map>
#include <string>
#include "mlir/Dialect/SCF/IR/SCF.h"
#include "mlir/IR/Builders.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/Pass/Pass.h"

#include "../dialect/EcoDialect.h"
#include "../dialect/EcoOps.h"
#include "../../allocator/Heap.hpp" // LIST_CHUNK_MIN_ELEMS
#include "../Passes.h"

#include <cstdio>
#include <functional>
#include "mlir/IR/IRMapping.h"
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

//===----------------------------------------------------------------------===//
// List templates (plans/eco-span-05-list.md)
//===----------------------------------------------------------------------===//

// The List template ops, for the census.
enum ListKind : int { kLMap = 0, kLMapN, kLIndexedMap, kLFilter, kLFilterMap, kLFoldl, kLFoldr, kLLength,
                      kLReverse, kLAppend, kLConcat, kLTake, kLDrop, kLAny, kLAll, kLSortWith, kLCount };
const char *const kListKindNames[] = {"list.map", "list.mapN", "list.indexed_map", "list.filter", "list.filter_map",
                                      "list.foldl", "list.foldr", "list.length", "list.reverse", "list.append",
                                      "list.concat", "list.take", "list.drop", "list.any", "list.all", "list.sort_with"};

// The most elements one segment's backing holds: 16 + 8 * 510 = 4096 bytes, the largest inline allocation
// (plans/eco-span-05 D3, HEAP_034(a)).
constexpr int64_t kSegment = 510;

/**
 * Expands one List template op (eco.list.*) in place (plans/eco-span-05).
 *
 * An input list is walked by a *position*: the node's kind (0 Nil, 1 cons cell, 2 chunk), the node, the
 * chunk's backing (the node itself for a cell), the index of the current element in it, the end of the
 * chunk's run, and the node after the run (a cell's tail). A cell is a run of one. Every value is an SSA
 * value, so a collection in a callback relocates the nodes and backings (RS4GC), and the indices stay valid.
 *
 * A result list is built forward in segments of at most `kSegment` elements (D3): each segment is sized by
 * counting ahead (per node), allocated as a builder backing (eco.span.alloc, inline), filled, finished and
 * pushed onto a temporary list; the chunks are then linked from the newest backing to the oldest, each new
 * chunk pointing at the one made before it. A result of under four elements is plain cons cells.
 */
class ListTemplateExpander {
public:
    ListTemplateExpander(Operation *op) : op(op), b(op), loc(op->getLoc()), ctx(op->getContext()) {}

    // Reads the callback operands of a template op with a callback.
    template <typename OpT> void setCallback(OpT o) {
        callback = o.getCallback();
        callee = o.getCalleeAttr();
        for (Value v : o.getCaptures())
            captures.push_back(v);
        for (int64_t k : o.getInKinds())
            inKinds.push_back(k);
        resultKind = o.getResultKind();
    }

    void replaceWith(Value result) {
        op->getResult(0).replaceAllUsesWith(result);
        op->erase();
    }

    // A position: kind (i32), node, backing, index (i64), run end (i64), next.
    struct Pos {
        Value kind, node, backing, i, end, next;
        SmallVector<Value, 6> vals() const { return {kind, node, backing, i, end, next}; }
        static Pos of(ValueRange v) { return {v[0], v[1], v[2], v[3], v[4], v[5]}; }
    };
    SmallVector<Type, 6> posTypes() { return {i32(), V(), V(), i64(), i64(), V()}; }

    //===--- building blocks ---===//

    Type i64() { return b.getI64Type(); }
    Type i32() { return b.getI32Type(); }
    Type i1() { return b.getI1Type(); }
    Type V() { return ValueType::get(ctx); }
    Value c64(OpBuilder &bb, int64_t v) { return arith::ConstantOp::create(bb, loc, bb.getI64IntegerAttr(v)); }
    Value c32(OpBuilder &bb, int32_t v) { return arith::ConstantOp::create(bb, loc, bb.getI32IntegerAttr(v)); }
    Value nil(OpBuilder &bb) { return eco::ConstantOp::create(bb, loc, V(), eco::ConstantKind::Empty); }
    Value eq(OpBuilder &bb, Value a, Value c) { return arith::CmpIOp::create(bb, loc, arith::CmpIPredicate::eq, a, c); }
    Value ne(OpBuilder &bb, Value a, Value c) { return arith::CmpIOp::create(bb, loc, arith::CmpIPredicate::ne, a, c); }
    Value slt(OpBuilder &bb, Value a, Value c) { return arith::CmpIOp::create(bb, loc, arith::CmpIPredicate::slt, a, c); }
    Value sle(OpBuilder &bb, Value a, Value c) { return arith::CmpIOp::create(bb, loc, arith::CmpIPredicate::sle, a, c); }
    Value sge(OpBuilder &bb, Value a, Value c) { return arith::CmpIOp::create(bb, loc, arith::CmpIPredicate::sge, a, c); }
    Value add(OpBuilder &bb, Value a, Value c) { return arith::AddIOp::create(bb, loc, a, c); }
    Value sub(OpBuilder &bb, Value a, Value c) { return arith::SubIOp::create(bb, loc, a, c); }
    Value minS(OpBuilder &bb, Value a, Value c) { return arith::MinSIOp::create(bb, loc, a, c); }
    Value andI(OpBuilder &bb, Value a, Value c) { return arith::AndIOp::create(bb, loc, a, c); }
    Value sel(OpBuilder &bb, Value c, Value t, Value f) { return arith::SelectOp::create(bb, loc, c, t, f); }
    SpanCursorType cursorOf(int64_t kind) { return SpanCursorType::get(ctx, SpanFamily::Chunk, elemOfKind(kind)); }

    // `scf.if` with results of `types`, the branches built by `t` and `f` (each returning its yields).
    SmallVector<Value> ifElse(OpBuilder &bb, Value cond, TypeRange types,
                              llvm::function_ref<SmallVector<Value>(OpBuilder &)> t,
                              llvm::function_ref<SmallVector<Value>(OpBuilder &)> f) {
        auto ifOp = scf::IfOp::create(bb, loc, cond,
            [&](OpBuilder &b2, Location) { scf::YieldOp::create(b2, loc, t(b2)); },
            [&](OpBuilder &b2, Location) { scf::YieldOp::create(b2, loc, f(b2)); });
        (void)types;
        return SmallVector<Value>(ifOp.getResults().begin(), ifOp.getResults().end());
    }

    Value nodeKind(OpBuilder &bb, Value node) { return ListNodeKindOp::create(bb, loc, i32(), node); }
    // A placeholder of slot kind `kind`'s type, for a value that is never used.
    Value dummyOf(OpBuilder &bb, int64_t kind) {
        switch (kind) {
        case 1: return c64(bb, 0);
        case 2: return arith::ConstantOp::create(bb, loc, bb.getF64FloatAttr(0.0));
        case 3: return arith::ConstantOp::create(bb, loc, bb.getIntegerAttr(typeOfKind(ctx, 3), 0));
        default: return nil(bb);
        }
    }
    Value capacity(OpBuilder &bb, Value backing) {
        auto len = SpanLengthOp::create(bb, loc, i64(), SpanFamily::Chunk, backing);
        len.setPublished(true);
        return len;
    }
    // Element `i` (i64) of `backing`, of slot kind `kind`.
    Value loadAt(OpBuilder &bb, Value backing, Value i, int64_t kind) {
        auto cur = SpanCursorOp::create(bb, loc, cursorOf(kind), backing);
        cur.setPublished(true);
        return SpanLoadOp::create(bb, loc, typeOfKind(ctx, kind), backing, cur, i);
    }
    Value cons(OpBuilder &bb, Value head, int64_t kind, Value tail) {
        auto c = ListConstructOp::create(bb, loc, V(), head, tail);
        c.setHeadUnboxed(kind != 0);
        c.setHeadKind(kind);
        return c;
    }
    // The node after `node` (a cons cell or a chunk).
    Value nextOf(OpBuilder &bb, Value node) {
        Value k = nodeKind(bb, node);
        return ifElse(bb, eq(bb, k, c32(bb, 2)), {V()},
            [&](OpBuilder &b2) -> SmallVector<Value> { return {ListChunkOp::create(b2, loc, TypeRange{V(), i64(), i64(), V()}, node).getResult(3)}; },
            [&](OpBuilder &b2) -> SmallVector<Value> { return {ListConsTailOp::create(b2, loc, V(), node)}; })[0];
    }

    // The position at the start of `node`.
    Pos enter(OpBuilder &bb, Value node) {
        Value k = nodeKind(bb, node);
        SmallVector<Value> r = ifElse(bb, eq(bb, k, c32(bb, 2)), {V(), i64(), i64(), V()},
            [&](OpBuilder &b2) -> SmallVector<Value> {
                auto ch = ListChunkOp::create(b2, loc, TypeRange{V(), i64(), i64(), V()}, node);
                Value cap = capacity(b2, ch.getBacking());
                Value run = minS(b2, ch.getLen(), sub(b2, cap, ch.getOffset()));
                return {ch.getBacking(), ch.getOffset(), add(b2, ch.getOffset(), run), ch.getNext()};
            },
            [&](OpBuilder &b2) -> SmallVector<Value> {
                Value isCons = eq(b2, k, c32(b2, 1));
                Value tail = ifElse(b2, isCons, {V()},
                    [&](OpBuilder &b3) -> SmallVector<Value> { return {ListConsTailOp::create(b3, loc, V(), node)}; },
                    [&](OpBuilder &) -> SmallVector<Value> { return {node}; })[0];
                return {node, c64(b2, 0), sel(b2, isCons, c64(b2, 1), c64(b2, 0)), tail};
            });
        return {k, node, r[0], r[1], r[2], r[3]};
    }
    // The current element, of slot kind `kind` (the position must not be at Nil).
    Value elem(OpBuilder &bb, const Pos &p, int64_t kind) {
        return ifElse(bb, eq(bb, p.kind, c32(bb, 2)), {typeOfKind(ctx, kind)},
            [&](OpBuilder &b2) -> SmallVector<Value> { return {loadAt(b2, p.backing, p.i, kind)}; },
            [&](OpBuilder &b2) -> SmallVector<Value> {
                return {ListConsHeadOp::create(b2, loc, typeOfKind(ctx, kind), p.node)};
            })[0];
    }
    // The position one element on.
    Pos advance(OpBuilder &bb, const Pos &p) {
        Value i1v = add(bb, p.i, c64(bb, 1));
        Value stay = andI(bb, eq(bb, p.kind, c32(bb, 2)), slt(bb, i1v, p.end));
        SmallVector<Value> r = ifElse(bb, stay, posTypes(),
            [&](OpBuilder &) -> SmallVector<Value> { return {p.kind, p.node, p.backing, i1v, p.end, p.next}; },
            [&](OpBuilder &b2) -> SmallVector<Value> { return enter(b2, p.next).vals(); });
        return Pos::of(r);
    }
    Value atNil(OpBuilder &bb, const Pos &p) { return eq(bb, p.kind, c32(bb, 0)); }


    // How many elements are left from `p`, counted per node, up to `limit`.
    Value countAhead(OpBuilder &bb, const Pos &p, Value limit) {
        SmallVector<Value> inits = p.vals();
        inits.push_back(c64(bb, 0));
        SmallVector<Type> types = posTypes();
        types.push_back(i64());
        auto w = scf::WhileOp::create(bb, loc, types, inits,
            [&](OpBuilder &b2, Location, ValueRange a) {
                Value go = andI(b2, slt(b2, a[6], limit), ne(b2, a[0], c32(b2, 0)));
                scf::ConditionOp::create(b2, loc, go, a);
            },
            [&](OpBuilder &b2, Location, ValueRange a) {
                Pos q = Pos::of(a);
                Value take = minS(b2, sub(b2, q.end, q.i), sub(b2, limit, a[6]));
                SmallVector<Value> y = enter(b2, q.next).vals();
                y.push_back(add(b2, a[6], take));
                scf::YieldOp::create(b2, loc, y);
            });
        return w.getResult(6);
    }

    // The length of `list`: its leading cons cells, then the first chunk's `len` (HEAP_037).
    Value lengthOf(OpBuilder &bb, Value list) {
        auto w = scf::WhileOp::create(bb, loc, TypeRange{V(), i64()}, ValueRange{list, c64(bb, 0)},
            [&](OpBuilder &b2, Location, ValueRange a) {
                scf::ConditionOp::create(b2, loc, eq(b2, nodeKind(b2, a[0]), c32(b2, 1)), a);
            },
            [&](OpBuilder &b2, Location, ValueRange a) {
                scf::YieldOp::create(b2, loc, ValueRange{ListConsTailOp::create(b2, loc, V(), a[0]),
                                                          add(b2, a[1], c64(b2, 1))});
            });
        Value node = w.getResult(0), n = w.getResult(1);
        return ifElse(bb, eq(bb, nodeKind(bb, node), c32(bb, 2)), {i64()},
            [&](OpBuilder &b2) -> SmallVector<Value> {
                return {add(b2, n, ListChunkOp::create(b2, loc, TypeRange{V(), i64(), i64(), V()}, node).getLen())};
            },
            [&](OpBuilder &) -> SmallVector<Value> { return {n}; })[0];
    }

    // Links the finished backings in `temp` (newest first; the newest holds `lastCount` elements, every other
    // its capacity) in front of `tail`, of length `tailLen`; `total` elements in all, of slot kind `kind`.
    // Under four elements (one backing), cons cells instead. A null `tailLen` is computed here, and only for a
    // chunked result: counting walks the tail's cons cells, so `xs ++ ys` would cost the length of ys's cons
    // prefix even when it builds cons cells (plans/native-perf-gaps-from-jvm-study.md P3.6).
    // With `consOut`, every result is cons cells, built from the newest backing's last element back (the
    // backings are then temporary).
    bool consOut = false;
    Value link(OpBuilder &bb, Value temp, Value total, Value lastCount, Value tail, Value tailLen, int64_t kind) {
        if (consOut)
            return linkCons(bb, temp, lastCount, tail, kind);
        return ifElse(bb, eq(bb, total, c64(bb, 0)), {V()},
            [&](OpBuilder &) -> SmallVector<Value> { return {tail}; },
            [&](OpBuilder &b2) -> SmallVector<Value> {
                return {ifElse(b2, slt(b2, total, c64(b2, Elm::LIST_CHUNK_MIN_ELEMS)), {V()},
                    [&](OpBuilder &b3) -> SmallVector<Value> {
                        Value bk = ListConsHeadOp::create(b3, loc, V(), temp);
                        auto f = scf::ForOp::create(b3, loc, c64(b3, 0), total, c64(b3, 1), ValueRange{tail},
                            [&](OpBuilder &b4, Location, Value j, ValueRange it) {
                                Value idx = sub(b4, sub(b4, total, c64(b4, 1)), j);
                                scf::YieldOp::create(b4, loc, ValueRange{cons(b4, loadAt(b4, bk, idx, kind), kind, it[0])});
                            });
                        return {f.getResult(0)};
                    },
                    [&](OpBuilder &b3) -> SmallVector<Value> {
                        Value tl = tailLen ? tailLen : lengthOf(b3, tail);
                        auto w = scf::WhileOp::create(b3, loc, TypeRange{V(), V(), i64(), i1()},
                            ValueRange{temp, tail, tl, arith::ConstantOp::create(b3, loc, b3.getBoolAttr(true))},
                            [&](OpBuilder &b4, Location, ValueRange a) {
                                scf::ConditionOp::create(b4, loc, eq(b4, nodeKind(b4, a[0]), c32(b4, 1)), a);
                            },
                            [&](OpBuilder &b4, Location, ValueRange a) {
                                Value bk = ListConsHeadOp::create(b4, loc, V(), a[0]);
                                Value k = sel(b4, a[3], lastCount, capacity(b4, bk));
                                Value len = add(b4, a[2], k);
                                Value ch = ListMakeChunkOp::create(b4, loc, V(), bk, c64(b4, 0), len, a[1],
                                                                   b4.getI64IntegerAttr(kind));
                                scf::YieldOp::create(b4, loc, ValueRange{ListConsTailOp::create(b4, loc, V(), a[0]), ch, len,
                                    arith::ConstantOp::create(b4, loc, b4.getBoolAttr(false))});
                            });
                        return {w.getResult(1)};
                    })[0]};
            })[0];
    }

    // The backings in `temp` (newest first; the newest holds `lastCount` elements, every other its capacity)
    // as cons cells in front of `tail`.
    Value linkCons(OpBuilder &bb, Value temp, Value lastCount, Value tail, int64_t kind) {
        auto w = scf::WhileOp::create(bb, loc, TypeRange{V(), V(), i1()},
            ValueRange{temp, tail, arith::ConstantOp::create(bb, loc, bb.getBoolAttr(true))},
            [&](OpBuilder &b2, Location, ValueRange a) {
                scf::ConditionOp::create(b2, loc, eq(b2, nodeKind(b2, a[0]), c32(b2, 1)), a);
            },
            [&](OpBuilder &b2, Location, ValueRange a) {
                Value bk = ListConsHeadOp::create(b2, loc, V(), a[0]);
                Value k = sel(b2, a[2], lastCount, capacity(b2, bk));
                auto f = scf::ForOp::create(b2, loc, c64(b2, 0), k, c64(b2, 1), ValueRange{a[1]},
                    [&](OpBuilder &b3, Location, Value j, ValueRange it) {
                        Value idx = sub(b3, sub(b3, k, c64(b3, 1)), j);
                        scf::YieldOp::create(b3, loc, ValueRange{cons(b3, loadAt(b3, bk, idx, kind), kind, it[0])});
                    });
                scf::YieldOp::create(b2, loc, ValueRange{ListConsTailOp::create(b2, loc, V(), a[0]), f.getResult(0),
                                                          arith::ConstantOp::create(b2, loc, b2.getBoolAttr(false))});
            });
        return w.getResult(1);
    }

    // A one-to-one forward build (map, mapN, indexedMap, a copy): from the positions `ins`, `produce` gives
    // each element of the result and the positions after it (and the carried `extras`), until the shortest
    // input ends or, with `limit`, `limit` elements are made. The result goes in front of `tail`.
    using Produce = llvm::function_ref<std::pair<Value, SmallVector<Value>>(OpBuilder &, ArrayRef<Pos>, ValueRange)>;
    // Under four elements (every input ends within three, or `limit` is under four), the elements are made
    // straight into SSA values and consed, with no backing; otherwise `buildLong`.
    Value build(OpBuilder &bb, ArrayRef<Pos> ins, int64_t outKind, ValueRange extras, Produce produce,
                Value tail, Value tailLen, Value limit = Value()) {
        Value c0 = c64(bb, 4);
        if (limit) c0 = minS(bb, c0, limit);
        for (const Pos &p : ins) c0 = minS(bb, c0, countAhead(bb, p, c64(bb, 4)));
        return ifElse(bb, slt(bb, c0, c64(bb, 4)), {V()},
            [&](OpBuilder &b2) -> SmallVector<Value> {
                SmallVector<Value> state;
                for (const Pos &p : ins) { auto v = p.vals(); state.append(v.begin(), v.end()); }
                state.append(extras.begin(), extras.end());
                SmallVector<Type> stTypes;
                for (Value v : state) stTypes.push_back(v.getType());
                Type rt = typeOfKind(ctx, outKind);
                size_t n = ins.size(), ne = extras.size();
                SmallVector<Value, 3> vals, conds;
                for (int j = 0; j < 3; ++j) {
                    Value cj = slt(b2, c64(b2, j), c0);
                    SmallVector<Type> ts{rt};
                    ts.append(stTypes.begin(), stTypes.end());
                    SmallVector<Value> r = ifElse(b2, cj, ts,
                        [&](OpBuilder &b3) -> SmallVector<Value> {
                            SmallVector<Pos> ps;
                            for (size_t k = 0; k < n; ++k) ps.push_back(Pos::of(ValueRange(state).slice(k * 6, 6)));
                            auto pr = produce(b3, ps, ValueRange(state).slice(n * 6, ne));
                            SmallVector<Value> y{pr.first};
                            y.append(pr.second.begin(), pr.second.end());
                            return y;
                        },
                        [&](OpBuilder &b3) -> SmallVector<Value> {
                            SmallVector<Value> y{dummyOf(b3, outKind)};
                            y.append(state.begin(), state.end());
                            return y;
                        });
                    vals.push_back(r[0]);
                    conds.push_back(cj);
                    state.assign(r.begin() + 1, r.end());
                }
                Value res = tail;
                for (int j = 2; j >= 0; --j) {
                    Value cur = res;
                    res = ifElse(b2, conds[j], {V()},
                        [&](OpBuilder &b3) -> SmallVector<Value> { return {cons(b3, vals[j], outKind, cur)}; },
                        [&](OpBuilder &) -> SmallVector<Value> { return {cur}; })[0];
                }
                return {res};
            },
            [&](OpBuilder &b2) -> SmallVector<Value> {
                return {buildLong(b2, ins, outKind, extras, produce, tail, tailLen, limit)};
            })[0];
    }

    Value buildLong(OpBuilder &bb, ArrayRef<Pos> ins, int64_t outKind, ValueRange extras, Produce produce,
                    Value tail, Value tailLen, Value limit = Value()) {
        size_t n = ins.size(), ne = extras.size();
        SmallVector<Value> inits;
        SmallVector<Type> types;
        for (const Pos &p : ins) {
            auto v = p.vals();
            inits.append(v.begin(), v.end());
            auto t = posTypes();
            types.append(t.begin(), t.end());
        }
        size_t base = n * 6; // temp, total, lastCount, then the extras
        inits.append({nil(bb), c64(bb, 0), c64(bb, 0)});
        types.append({V(), i64(), i64()});
        inits.append(extras.begin(), extras.end());
        for (Value e : extras) types.push_back(e.getType());
        SmallVector<Type> condTypes(types);
        condTypes.push_back(i64()); // the segment's size
        auto w = scf::WhileOp::create(bb, loc, condTypes, inits,
            [&](OpBuilder &b2, Location, ValueRange a) {
                Value lim = c64(b2, kSegment);
                if (limit) lim = minS(b2, lim, sub(b2, limit, a[base + 1]));
                Value c = lim;
                for (size_t k = 0; k < n; ++k)
                    c = minS(b2, c, countAhead(b2, Pos::of(a.slice(k * 6, 6)), lim));
                SmallVector<Value> fwd(a.begin(), a.end());
                fwd.push_back(c);
                scf::ConditionOp::create(b2, loc, sgtZero(b2, c), fwd);
            },
            [&](OpBuilder &b2, Location, ValueRange a) {
                Value c = a.back();
                auto alloc = SpanAllocOp::create(b2, loc, V(), cursorOf(outKind),
                                                 arith::TruncIOp::create(b2, loc, i32(), c));
                Value bk = alloc.getBuffer(), cur = alloc.getCursor();
                SmallVector<Value> fInits(a.begin(), a.begin() + base);
                fInits.append(a.begin() + base + 3, a.begin() + base + 3 + ne);
                auto f = scf::ForOp::create(b2, loc, c64(b2, 0), c, c64(b2, 1), fInits,
                    [&](OpBuilder &b3, Location, Value j, ValueRange it) {
                        SmallVector<Pos> ps;
                        for (size_t k = 0; k < n; ++k) ps.push_back(Pos::of(it.slice(k * 6, 6)));
                        auto pr = produce(b3, ps, it.slice(base, ne));
                        SpanStoreOp::create(b3, loc, bk, cur, j, pr.first);
                        scf::YieldOp::create(b3, loc, pr.second);
                    });
                SpanFinishOp::create(b2, loc, bk, cur);
                SmallVector<Value> y(f.getResults().begin(), f.getResults().begin() + base);
                y.push_back(cons(b2, bk, 0, a[base]));
                y.push_back(add(b2, a[base + 1], c));
                y.push_back(c);
                y.append(f.getResults().begin() + base, f.getResults().end());
                scf::YieldOp::create(b2, loc, y);
            });
        return link(bb, w.getResult(base), w.getResult(base + 1), w.getResult(base + 2), tail, tailLen, outKind);
    }

    // A filtering forward build (filter, filterMap): from `in`, `keep` gives whether the current element is
    // kept and what goes in the result. Each backing is sized by the input left (up to kSegment) and filled
    // until full or the input ends, so only the last can be short of its capacity, which a list's last chunk
    // may be (HEAP_037); a backing that kept nothing is dropped.
    // `keep` gives whether the current element is kept, and a builder of what goes in the result, run only
    // where it is kept.
    using ValueFn = std::function<Value(OpBuilder &)>;
    using Keep = llvm::function_ref<std::pair<Value, ValueFn>(OpBuilder &, const Pos &)>;
    Value filterBuild(OpBuilder &bb, const Pos &in, int64_t outKind, Keep keep) {
        Value c0 = countAhead(bb, in, c64(bb, 4));
        return ifElse(bb, slt(bb, c0, c64(bb, 4)), {V()},
            [&](OpBuilder &b2) -> SmallVector<Value> {
                // Under four input elements: each kept value made straight into an SSA value, then consed.
                Pos p = in;
                Type rt = typeOfKind(ctx, outKind);
                SmallVector<Value, 3> vals, kept;
                for (int j = 0; j < 3; ++j) {
                    Value cj = slt(b2, c64(b2, j), c0);
                    SmallVector<Type> ts{i1(), rt};
                    auto pt = posTypes();
                    ts.append(pt.begin(), pt.end());
                    SmallVector<Value> r = ifElse(b2, cj, ts,
                        [&](OpBuilder &b3) -> SmallVector<Value> {
                            auto kv = keep(b3, p);
                            Value v = ifElse(b3, kv.first, {rt},
                                [&](OpBuilder &b4) -> SmallVector<Value> { return {kv.second(b4)}; },
                                [&](OpBuilder &b4) -> SmallVector<Value> { return {dummyOf(b4, outKind)}; })[0];
                            SmallVector<Value> y{kv.first, v};
                            auto nv = advance(b3, p).vals();
                            y.append(nv.begin(), nv.end());
                            return y;
                        },
                        [&](OpBuilder &b3) -> SmallVector<Value> {
                            SmallVector<Value> y{arith::ConstantOp::create(b3, loc, b3.getBoolAttr(false)), dummyOf(b3, outKind)};
                            auto pv = p.vals();
                            y.append(pv.begin(), pv.end());
                            return y;
                        });
                    kept.push_back(r[0]);
                    vals.push_back(r[1]);
                    p = Pos::of(ValueRange(r).slice(2, 6));
                }
                Value res = nil(b2);
                for (int j = 2; j >= 0; --j) {
                    Value cur = res;
                    res = ifElse(b2, kept[j], {V()},
                        [&](OpBuilder &b3) -> SmallVector<Value> { return {cons(b3, vals[j], outKind, cur)}; },
                        [&](OpBuilder &) -> SmallVector<Value> { return {cur}; })[0];
                }
                return {res};
            },
            [&](OpBuilder &b2) -> SmallVector<Value> { return {filterBuildLong(b2, in, outKind, keep)}; })[0];
    }

    Value filterBuildLong(OpBuilder &bb, const Pos &in, int64_t outKind, Keep keep) {
        SmallVector<Value> inits = in.vals();
        SmallVector<Type> types = posTypes();
        inits.append({nil(bb), c64(bb, 0), c64(bb, 0)});
        types.append({V(), i64(), i64()});
        SmallVector<Type> condTypes(types);
        condTypes.push_back(i64());
        auto w = scf::WhileOp::create(bb, loc, condTypes, inits,
            [&](OpBuilder &b2, Location, ValueRange a) {
                Value c = countAhead(b2, Pos::of(a.slice(0, 6)), c64(b2, kSegment));
                SmallVector<Value> fwd(a.begin(), a.end());
                fwd.push_back(c);
                scf::ConditionOp::create(b2, loc, sgtZero(b2, c), fwd);
            },
            [&](OpBuilder &b2, Location, ValueRange a) {
                Value cap = a.back();
                auto alloc = SpanAllocOp::create(b2, loc, V(), cursorOf(outKind),
                                                 arith::TruncIOp::create(b2, loc, i32(), cap));
                Value bk = alloc.getBuffer(), cur = alloc.getCursor();
                SmallVector<Value> iInits(a.begin(), a.begin() + 6);
                iInits.push_back(c64(b2, 0));
                SmallVector<Type> iTypes = posTypes();
                iTypes.push_back(i64());
                auto inner = scf::WhileOp::create(b2, loc, iTypes, iInits,
                    [&](OpBuilder &b3, Location, ValueRange x) {
                        Value go = andI(b3, slt(b3, x[6], cap), ne(b3, x[0], c32(b3, 0)));
                        scf::ConditionOp::create(b3, loc, go, x);
                    },
                    [&](OpBuilder &b3, Location, ValueRange x) {
                        Pos p = Pos::of(x.slice(0, 6));
                        auto kv = keep(b3, p);
                        Value k = kv.first;
                        scf::IfOp::create(b3, loc, k, [&](OpBuilder &b4, Location) {
                            SpanStoreOp::create(b4, loc, bk, cur, x[6], kv.second(b4));
                            scf::YieldOp::create(b4, loc);
                        });
                        SmallVector<Value> y = advance(b3, p).vals();
                        y.push_back(sel(b3, k, add(b3, x[6], c64(b3, 1)), x[6]));
                        scf::YieldOp::create(b3, loc, y);
                    });
                Value kept = inner.getResult(6);
                SmallVector<Value> r = ifElse(b2, sgtZero(b2, kept), {V(), i64(), i64()},
                    [&](OpBuilder &b3) -> SmallVector<Value> {
                        SpanFinishOp::create(b3, loc, bk, cur);
                        return {cons(b3, bk, 0, a[6]), add(b3, a[7], kept), kept};
                    },
                    [&](OpBuilder &) -> SmallVector<Value> { return {a[6], a[7], a[8]}; });
                SmallVector<Value> y(inner.getResults().begin(), inner.getResults().begin() + 6);
                y.append(r.begin(), r.end());
                scf::YieldOp::create(b2, loc, y);
            });
        return link(bb, w.getResult(6), w.getResult(7), w.getResult(8), nil(bb), c64(bb, 0), outKind);
    }

    // Calls the callback on `args`, returning a `resultType` (directly with the captures first, or by applying
    // the closure).
    Value call(OpBuilder &bb, ValueRange args, Type resultType) {
        if (callee) {
            SmallVector<Value, 6> all(captures.begin(), captures.end());
            all.append(args.begin(), args.end());
            return CallOp::create(bb, loc, TypeRange{resultType}, all, callee, nullptr, nullptr).getResults()[0];
        }
        SmallVector<int8_t, 4> kinds;
        for (Value a : args)
            kinds.push_back(kindOfType(a.getType()));
        SmallVector<NamedAttribute, 4> attrs{
            bb.getNamedAttr("slot_kinds", bb.getDenseI8ArrayAttr(kinds)),
            bb.getNamedAttr("_call_kind", bb.getStringAttr("segmentation_unknown")),
            bb.getNamedAttr("_result_kind", bb.getIntegerAttr(bb.getIntegerType(8), kindOfType(resultType)))};
        SmallVector<Value, 4> operands{callback};
        operands.append(args.begin(), args.end());
        return PapExtendOp::create(bb, loc, TypeRange{resultType}, operands, attrs).getResult();
    }

    //===--- the templates ---===//

    // map, map2-map5, indexedMap (`indexed`): f over the inputs in lockstep.
    Value mapN(ValueRange lists, bool indexed) {
        SmallVector<Pos> ins;
        for (Value l : lists) ins.push_back(enter(b, l));
        Type rt = typeOfKind(ctx, resultKind);
        SmallVector<Value> extras;
        if (indexed) extras.push_back(c64(b, 0));
        return build(b, ins, resultKind, extras,
            [&](OpBuilder &bb, ArrayRef<Pos> ps, ValueRange ex) -> std::pair<Value, SmallVector<Value>> {
                SmallVector<Value> args;
                if (indexed) args.push_back(ex[0]);
                for (size_t k = 0; k < ps.size(); ++k) args.push_back(elem(bb, ps[k], inKinds[k]));
                Value v = call(bb, args, rt);
                SmallVector<Value> next;
                for (const Pos &p : ps) {
                    auto vv = advance(bb, p).vals();
                    next.append(vv.begin(), vv.end());
                }
                if (indexed) next.push_back(add(bb, ex[0], c64(bb, 1)));
                return {v, next};
            },
            nil(b), c64(b, 0));
    }

    // any / all (plans/eco-span-06 D3): the elements first to last, stopping at the first one f accepts (any)
    // or rejects (all), as elm/core's own loops do. The carried i1 is the answer so far: False for any, True
    // for all, so an empty list gives elm/core's answer too.
    Value anyAll(Value list, bool isAll) {
        Pos p0 = enter(b, list);
        SmallVector<Value> inits = p0.vals();
        inits.push_back(arith::ConstantOp::create(b, loc, b.getBoolAttr(isAll)));
        SmallVector<Type> types = posTypes();
        types.push_back(i1());
        auto w = scf::WhileOp::create(b, loc, types, inits,
            [&](OpBuilder &bb, Location, ValueRange a) {
                Value undecided = isAll ? a[6]
                                        : arith::XOrIOp::create(bb, loc, a[6],
                                                                arith::ConstantOp::create(bb, loc, bb.getBoolAttr(true)));
                scf::ConditionOp::create(bb, loc, andI(bb, ne(bb, a[0], c32(bb, 0)), undecided), a);
            },
            [&](OpBuilder &bb, Location, ValueRange a) {
                Pos p = Pos::of(a.slice(0, 6));
                Value r = call(bb, ValueRange{elem(bb, p, inKinds[0])}, V());
                SmallVector<Value> y = advance(bb, p).vals();
                y.push_back(UnboxOp::create(bb, loc, i1(), r));
                scf::YieldOp::create(bb, loc, y);
            });
        return BoxOp::create(b, loc, V(), w.getResult(6));
    }

    // sortWith (plans/eco-span-06 D3): the elements into an array-family scratch array E (any length, through
    // eco_array_builder_alloc), their indices into I, I sorted by a stable bottom-up merge (runs of kSortRun
    // by insertion, then pairwise merges ping-ponging I and a second index array), and the result built from E
    // at the sorted indices in order, the input's own positions counting it off (build, so chunks as
    // reverse's). An element goes ahead of an earlier one only when the comparator gives GT (Order tag 2), so
    // equal elements keep their order, as elm/core's sort does. The comparator is a GC point: E, I and the
    // other index array are SSA values relocated across it, read and written through index cursors.
    static constexpr int64_t kSortRun = 16;
    Value sortWith(Value list) {
        int64_t ek = inKinds[0];
        Type et = typeOfKind(ctx, ek);
        auto arrCur = [&](int64_t k) { return SpanCursorType::get(ctx, SpanFamily::Array, elemOfKind(k)); };
        Value n = lengthOf(b, list);
        return ifElse(b, slt(b, n, c64(b, 2)), {V()},
            [&](OpBuilder &) -> SmallVector<Value> { return {list}; },
            [&](OpBuilder &bb) -> SmallVector<Value> {
                Value n32 = arith::TruncIOp::create(bb, loc, i32(), n);
                auto ea = SpanAllocOp::create(bb, loc, V(), arrCur(ek), n32);
                auto ia = SpanAllocOp::create(bb, loc, V(), arrCur(1), n32);
                auto ja = SpanAllocOp::create(bb, loc, V(), arrCur(1), n32);
                Value E = ea.getBuffer(), ec = ea.getCursor();
                Value I = ia.getBuffer(), ic = ia.getCursor();
                Value J = ja.getBuffer(), jc = ja.getCursor();
                // Fill: E[i] = the i-th element, I[i] = i.
                {
                    Pos p0 = enter(bb, list);
                    SmallVector<Value> inits = p0.vals();
                    inits.push_back(c64(bb, 0));
                    SmallVector<Type> types = posTypes();
                    types.push_back(i64());
                    scf::WhileOp::create(bb, loc, types, inits,
                        [&](OpBuilder &b2, Location, ValueRange a) {
                            scf::ConditionOp::create(b2, loc, ne(b2, a[0], c32(b2, 0)), a);
                        },
                        [&](OpBuilder &b2, Location, ValueRange a) {
                            Pos p = Pos::of(a.slice(0, 6));
                            Value i = a[6];
                            SpanStoreOp::create(b2, loc, E, ec, i, elem(b2, p, ek));
                            SpanStoreOp::create(b2, loc, I, ic, i, i);
                            SmallVector<Value> y = advance(b2, p).vals();
                            y.push_back(add(b2, i, c64(b2, 1)));
                            scf::YieldOp::create(b2, loc, y);
                        });
                }
                // Whether the comparator puts E[xa] after E[xb].
                auto gtE = [&](OpBuilder &b3, Value xa, Value xb) -> Value {
                    Value x = SpanLoadOp::create(b3, loc, et, E, ec, xa);
                    Value y = SpanLoadOp::create(b3, loc, et, E, ec, xb);
                    Value ord = call(b3, ValueRange{x, y}, V());
                    return eq(b3, GetTagOp::create(b3, loc, i32(), ord), c32(b3, 2));
                };
                auto falseV = [&](OpBuilder &b3) { return arith::ConstantOp::create(b3, loc, b3.getBoolAttr(false)); };
                // Insertion sort of each run of kSortRun.
                scf::ForOp::create(bb, loc, c64(bb, 0), n, c64(bb, kSortRun), ValueRange{},
                    [&](OpBuilder &b2, Location, Value s, ValueRange) {
                        Value e = minS(b2, add(b2, s, c64(b2, kSortRun)), n);
                        scf::ForOp::create(b2, loc, add(b2, s, c64(b2, 1)), e, c64(b2, 1), ValueRange{},
                            [&](OpBuilder &b3, Location, Value i, ValueRange) {
                                Value v = SpanLoadOp::create(b3, loc, i64(), I, ic, i);
                                auto w = scf::WhileOp::create(b3, loc, TypeRange{i64()}, ValueRange{i},
                                    [&](OpBuilder &b4, Location, ValueRange a) {
                                        Value j = a[0];
                                        Value go = ifElse(b4, slt(b4, s, j), {i1()},
                                            [&](OpBuilder &b5) -> SmallVector<Value> {
                                                Value prev = SpanLoadOp::create(b5, loc, i64(), I, ic, sub(b5, j, c64(b5, 1)));
                                                return {gtE(b5, prev, v)};
                                            },
                                            [&](OpBuilder &b5) -> SmallVector<Value> { return {falseV(b5)}; })[0];
                                        scf::ConditionOp::create(b4, loc, go, a);
                                    },
                                    [&](OpBuilder &b4, Location, ValueRange a) {
                                        Value jm = sub(b4, a[0], c64(b4, 1));
                                        SpanStoreOp::create(b4, loc, I, ic, a[0], SpanLoadOp::create(b4, loc, i64(), I, ic, jm));
                                        scf::YieldOp::create(b4, loc, ValueRange{jm});
                                    });
                                SpanStoreOp::create(b3, loc, I, ic, w.getResult(0), v);
                                scf::YieldOp::create(b3, loc);
                            });
                        scf::YieldOp::create(b2, loc);
                    });
                // Merge passes: runs of `width` from src into runs of twice that in dst, then swap.
                SmallVector<Type> pt{i64(), V(), arrCur(1), V(), arrCur(1)};
                auto passes = scf::WhileOp::create(bb, loc, pt, ValueRange{c64(bb, kSortRun), I, ic, J, jc},
                    [&](OpBuilder &b2, Location, ValueRange a) {
                        scf::ConditionOp::create(b2, loc, slt(b2, a[0], n), a);
                    },
                    [&](OpBuilder &b2, Location, ValueRange a) {
                        Value width = a[0], src = a[1], sc = a[2], dst = a[3], dc = a[4];
                        Value w2 = add(b2, width, width);
                        scf::ForOp::create(b2, loc, c64(b2, 0), n, w2, ValueRange{},
                            [&](OpBuilder &b3, Location, Value lo, ValueRange) {
                                Value mid = minS(b3, add(b3, lo, width), n);
                                Value hi = minS(b3, add(b3, lo, w2), n);
                                scf::WhileOp::create(b3, loc, TypeRange{i64(), i64(), i64()}, ValueRange{lo, mid, lo},
                                    [&](OpBuilder &b4, Location, ValueRange m) {
                                        scf::ConditionOp::create(b4, loc, slt(b4, m[2], hi), m);
                                    },
                                    [&](OpBuilder &b4, Location, ValueRange m) {
                                        Value i = m[0], j = m[1], k = m[2];
                                        Value leftLive = slt(b4, i, mid);
                                        Value takeLeft = ifElse(b4, andI(b4, leftLive, slt(b4, j, hi)), {i1()},
                                            [&](OpBuilder &b5) -> SmallVector<Value> {
                                                Value xi = SpanLoadOp::create(b5, loc, i64(), src, sc, i);
                                                Value xj = SpanLoadOp::create(b5, loc, i64(), src, sc, j);
                                                Value after = gtE(b5, xi, xj);
                                                return {arith::XOrIOp::create(b5, loc, after,
                                                                              arith::ConstantOp::create(b5, loc, b5.getBoolAttr(true)))};
                                            },
                                            [&](OpBuilder &) -> SmallVector<Value> { return {leftLive}; })[0];
                                        Value v = ifElse(b4, takeLeft, {i64()},
                                            [&](OpBuilder &b5) -> SmallVector<Value> { return {SpanLoadOp::create(b5, loc, i64(), src, sc, i)}; },
                                            [&](OpBuilder &b5) -> SmallVector<Value> { return {SpanLoadOp::create(b5, loc, i64(), src, sc, j)}; })[0];
                                        SpanStoreOp::create(b4, loc, dst, dc, k, v);
                                        Value one = c64(b4, 1);
                                        scf::YieldOp::create(b4, loc, ValueRange{sel(b4, takeLeft, add(b4, i, one), i),
                                                                                 sel(b4, takeLeft, j, add(b4, j, one)),
                                                                                 add(b4, k, one)});
                                    });
                                scf::YieldOp::create(b3, loc);
                            });
                        scf::YieldOp::create(b2, loc, ValueRange{w2, dst, dc, src, sc});
                    });
                Value sorted = passes.getResult(1), scur = passes.getResult(2);
                Pos q0 = enter(bb, list);
                return {build(bb, ArrayRef<Pos>{q0}, ek, ValueRange{c64(bb, 0)},
                    [&](OpBuilder &b3, ArrayRef<Pos> ps, ValueRange ex) -> std::pair<Value, SmallVector<Value>> {
                        Value idx = SpanLoadOp::create(b3, loc, i64(), sorted, scur, ex[0]);
                        Value x = SpanLoadOp::create(b3, loc, et, E, ec, idx);
                        SmallVector<Value> next = advance(b3, ps[0]).vals();
                        next.push_back(add(b3, ex[0], c64(b3, 1)));
                        return {x, next};
                    },
                    nil(bb), c64(bb, 0))};
            })[0];
    }

    Value filter(Value list) {
        return filterBuild(b, enter(b, list), inKinds[0], [&](OpBuilder &bb, const Pos &p) -> std::pair<Value, ValueFn> {
            Value x = elem(bb, p, inKinds[0]);
            Value r = call(bb, ValueRange{x}, V());
            return {UnboxOp::create(bb, loc, i1(), r), [x](OpBuilder &) { return x; }};
        });
    }

    // Clones the one-block region `r` at `bb` with its argument bound to `arg`; returns the yielded value.
    Value inlineRegion(OpBuilder &bb, Region &r, Value arg) {
        Block &blk = r.front();
        IRMapping map;
        map.map(blk.getArgument(0), arg);
        for (Operation &o : blk.without_terminator())
            bb.clone(o, map);
        return map.lookupOrDefault(cast<ListUnwrapYieldOp>(blk.getTerminator()).getValue());
    }

    Value filterMap(ListFilterMapOp fm) {
        return filterBuild(b, enter(b, fm.getList()), resultKind, [&](OpBuilder &bb, const Pos &p) -> std::pair<Value, ValueFn> {
            Value x = elem(bb, p, inKinds[0]);
            Value r = call(bb, ValueRange{x}, V());
            Value k = inlineRegion(bb, fm.getIsJust(), r);
            return {k, [this, &fm, r](OpBuilder &b4) { return inlineRegion(b4, fm.getPayload(), r); }};
        });
    }

    Value foldl(Value acc0, Value list) {
        Pos p0 = enter(b, list);
        Type at = acc0.getType();
        SmallVector<Value> inits = p0.vals();
        inits.push_back(acc0);
        SmallVector<Type> types = posTypes();
        types.push_back(at);
        auto w = scf::WhileOp::create(b, loc, types, inits,
            [&](OpBuilder &bb, Location, ValueRange a) { scf::ConditionOp::create(bb, loc, ne(bb, a[0], c32(bb, 0)), a); },
            [&](OpBuilder &bb, Location, ValueRange a) {
                Pos p = Pos::of(a.slice(0, 6));
                Value acc = call(bb, ValueRange{elem(bb, p, inKinds[0]), a[6]}, at);
                SmallVector<Value> y = advance(bb, p).vals();
                y.push_back(acc);
                scf::YieldOp::create(bb, loc, y);
            });
        return w.getResult(6);
    }

    // foldr: the spine's nodes recorded forward in boxed backings (newest first on a temporary list), then
    // folded from the last node, each chunk's run read backwards (SPAN_014).
    Value foldr(Value acc0, Value list) {
        Type at = acc0.getType();
        // Record.
        SmallVector<Type> condTypes{V(), V(), i64()};
        auto rec = scf::WhileOp::create(b, loc, condTypes, ValueRange{list, nil(b)},
            [&](OpBuilder &bb, Location, ValueRange a) {
                auto cw = scf::WhileOp::create(bb, loc, TypeRange{V(), i64()}, ValueRange{a[0], c64(bb, 0)},
                    [&](OpBuilder &b2, Location, ValueRange x) {
                        Value go = andI(b2, slt(b2, x[1], c64(b2, kSegment)), ne(b2, nodeKind(b2, x[0]), c32(b2, 0)));
                        scf::ConditionOp::create(b2, loc, go, x);
                    },
                    [&](OpBuilder &b2, Location, ValueRange x) {
                        scf::YieldOp::create(b2, loc, ValueRange{nextOf(b2, x[0]), add(b2, x[1], c64(b2, 1))});
                    });
                scf::ConditionOp::create(bb, loc, sgtZero(bb, cw.getResult(1)), ValueRange{a[0], a[1], cw.getResult(1)});
            },
            [&](OpBuilder &bb, Location, ValueRange a) {
                Value c = a[2];
                auto alloc = SpanAllocOp::create(bb, loc, V(), cursorOf(0), arith::TruncIOp::create(bb, loc, i32(), c));
                Value bk = alloc.getBuffer(), cur = alloc.getCursor();
                auto f = scf::ForOp::create(bb, loc, c64(bb, 0), c, c64(bb, 1), ValueRange{a[0]},
                    [&](OpBuilder &b2, Location, Value j, ValueRange it) {
                        SpanStoreOp::create(b2, loc, bk, cur, j, it[0]);
                        scf::YieldOp::create(b2, loc, ValueRange{nextOf(b2, it[0])});
                    });
                SpanFinishOp::create(bb, loc, bk, cur);
                scf::YieldOp::create(bb, loc, ValueRange{f.getResult(0), cons(bb, bk, 0, a[1])});
            });
        Value temp = rec.getResult(1);
        // Fold.
        auto w = scf::WhileOp::create(b, loc, TypeRange{V(), at}, ValueRange{temp, acc0},
            [&](OpBuilder &bb, Location, ValueRange a) { scf::ConditionOp::create(bb, loc, eq(bb, nodeKind(bb, a[0]), c32(bb, 1)), a); },
            [&](OpBuilder &bb, Location, ValueRange a) {
                Value bk = ListConsHeadOp::create(bb, loc, V(), a[0]);
                Value k = capacity(bb, bk);
                auto f = scf::ForOp::create(bb, loc, c64(bb, 0), k, c64(bb, 1), ValueRange{a[1]},
                    [&](OpBuilder &b2, Location, Value j, ValueRange it) {
                        Value node = loadAt(b2, bk, sub(b2, sub(b2, k, c64(b2, 1)), j), 0);
                        Value acc = ifElse(b2, eq(b2, nodeKind(b2, node), c32(b2, 1)), {at},
                            [&](OpBuilder &b3) -> SmallVector<Value> {
                                Value x = ListConsHeadOp::create(b3, loc, typeOfKind(ctx, inKinds[0]), node);
                                return {call(b3, ValueRange{x, it[0]}, at)};
                            },
                            [&](OpBuilder &b3) -> SmallVector<Value> {
                                Pos p = enter(b3, node);
                                Value run = sub(b3, p.end, p.i);
                                auto g = scf::ForOp::create(b3, loc, c64(b3, 0), run, c64(b3, 1), ValueRange{it[0]},
                                    [&](OpBuilder &b4, Location, Value t, ValueRange it2) {
                                        Value idx = sub(b4, sub(b4, p.end, c64(b4, 1)), t);
                                        Value x = loadAt(b4, p.backing, idx, inKinds[0]);
                                        scf::YieldOp::create(b4, loc, ValueRange{call(b4, ValueRange{x, it2[0]}, at)});
                                    });
                                return {g.getResult(0)};
                            })[0];
                        scf::YieldOp::create(b2, loc, ValueRange{acc});
                    });
                scf::YieldOp::create(bb, loc, ValueRange{ListConsTailOp::create(bb, loc, V(), a[0]), f.getResult(0)});
            });
        return w.getResult(1);
    }

    Value length(Value list) { return lengthOf(b, list); }

    // reverse: segments counted ahead, each backing filled back to front, each chunk pointing at the one
    // before (the first segment's chunk is the result's tail).
    Value reverse(Value list, int64_t kind) {
        Pos p0 = enter(b, list);
        SmallVector<Value> inits = p0.vals();
        inits.append({nil(b), c64(b, 0)});
        SmallVector<Type> types = posTypes();
        types.append({V(), i64()});
        SmallVector<Type> condTypes(types);
        condTypes.push_back(i64());
        auto w = scf::WhileOp::create(b, loc, condTypes, inits,
            [&](OpBuilder &bb, Location, ValueRange a) {
                Value c = countAhead(bb, Pos::of(a.slice(0, 6)), c64(bb, kSegment));
                SmallVector<Value> fwd(a.begin(), a.end());
                fwd.push_back(c);
                scf::ConditionOp::create(bb, loc, sgtZero(bb, c), fwd);
            },
            [&](OpBuilder &bb, Location, ValueRange a) {
                Value c = a[8];
                auto alloc = SpanAllocOp::create(bb, loc, V(), cursorOf(kind), arith::TruncIOp::create(bb, loc, i32(), c));
                Value bk = alloc.getBuffer(), cur = alloc.getCursor();
                auto f = scf::ForOp::create(bb, loc, c64(bb, 0), c, c64(bb, 1), a.slice(0, 6),
                    [&](OpBuilder &b2, Location, Value j, ValueRange it) {
                        Pos p = Pos::of(it);
                        SpanStoreOp::create(b2, loc, bk, cur, sub(b2, sub(b2, c, c64(b2, 1)), j), elem(b2, p, kind));
                        scf::YieldOp::create(b2, loc, advance(b2, p).vals());
                    });
                SpanFinishOp::create(bb, loc, bk, cur);
                Pos after = Pos::of(f.getResults());
                Value small = andI(bb, andI(bb, eq(bb, a[7], c64(bb, 0)), slt(bb, c, c64(bb, Elm::LIST_CHUNK_MIN_ELEMS))),
                                   atNil(bb, after));
                Value res = ifElse(bb, small, {V()},
                    [&](OpBuilder &b2) -> SmallVector<Value> {
                        auto g = scf::ForOp::create(b2, loc, c64(b2, 0), c, c64(b2, 1), ValueRange{a[6]},
                            [&](OpBuilder &b3, Location, Value j, ValueRange it) {
                                Value idx = sub(b3, sub(b3, c, c64(b3, 1)), j);
                                scf::YieldOp::create(b3, loc, ValueRange{cons(b3, loadAt(b3, bk, idx, kind), kind, it[0])});
                            });
                        return {g.getResult(0)};
                    },
                    [&](OpBuilder &b2) -> SmallVector<Value> {
                        return {ListMakeChunkOp::create(b2, loc, V(), bk, c64(b2, 0), add(b2, a[7], c), a[6],
                                                        b2.getI64IntegerAttr(kind))};
                    })[0];
                SmallVector<Value> y = after.vals();
                y.append({res, add(bb, a[7], c)});
                scf::YieldOp::create(bb, loc, y);
            });
        return w.getResult(6);
    }

    // A copy of `xs` (all of it, or its first `limit` elements) in front of `tail`.
    Value copyOnto(OpBuilder &bb, Value xs, int64_t kind, Value tail, Value tailLen, Value limit = Value()) {
        Pos p = enter(bb, xs);
        return build(bb, {p}, kind, {},
            [&](OpBuilder &b2, ArrayRef<Pos> ps, ValueRange) -> std::pair<Value, SmallVector<Value>> {
                Value x = elem(b2, ps[0], kind);
                auto nv = advance(b2, ps[0]).vals();
                return {x, SmallVector<Value>(nv.begin(), nv.end())};
            },
            tail, tailLen, limit);
    }

    // xs ++ ys: `ys` when xs is empty, `xs` when ys is, else xs copied in front of ys.
    Value appendOf(OpBuilder &bb, Value xs, Value ys, int64_t kind) {
        return ifElse(bb, eq(bb, nodeKind(bb, xs), c32(bb, 0)), {V()},
            [&](OpBuilder &) -> SmallVector<Value> { return {ys}; },
            [&](OpBuilder &b2) -> SmallVector<Value> {
                return {ifElse(b2, eq(b2, nodeKind(b2, ys), c32(b2, 0)), {V()},
                    [&](OpBuilder &) -> SmallVector<Value> { return {xs}; },
                    // ys's length only if the copy is chunked (`link`).
                    [&](OpBuilder &b3) -> SmallVector<Value> { return {copyOnto(b3, xs, kind, ys, Value())}; })[0]};
            })[0];
    }

    // concat: one forward build across the inner lists, in segments, the last non-empty inner list shared as
    // the tail, so the result is chunked as a single copy is (not a chain of per-list appends).
    Value concat(Value lists, int64_t kind) {
        // Pass 1: the last non-empty inner list, and how many elements come before it (a walk of the outer
        // list by position, which allocates nothing).
        Pos q0 = enter(b, lists);
        SmallVector<Value> qi = q0.vals();
        qi.append({nil(b), c64(b, 0), c64(b, 0)}); // last, total before last, total
        SmallVector<Type> qt = posTypes();
        qt.append({V(), i64(), i64()});
        auto p1w = scf::WhileOp::create(b, loc, qt, qi,
            [&](OpBuilder &bb, Location, ValueRange a) { scf::ConditionOp::create(bb, loc, ne(bb, a[0], c32(bb, 0)), a); },
            [&](OpBuilder &bb, Location, ValueRange a) {
                Pos p = Pos::of(a.slice(0, 6));
                Value inner = elem(bb, p, 0);
                Value len = lengthOf(bb, inner);
                Value nonEmpty = sgtZero(bb, len);
                SmallVector<Value> y = advance(bb, p).vals();
                y.append({sel(bb, nonEmpty, inner, a[6]), sel(bb, nonEmpty, a[8], a[7]), add(bb, a[8], len)});
                scf::YieldOp::create(bb, loc, y);
            });
        struct { Value r1, r2; Value getResult(int i) { return i == 1 ? r1 : r2; } } p1{p1w.getResult(6), p1w.getResult(7)};
        Value last = p1.getResult(1), before = p1.getResult(2);
        // Pass 2: `before` elements copied from the inner lists in order, in front of `last`.
        Pos out0 = enter(b, lists);
        Value firstInner = ifElse(b, atNil(b, out0), {V()},
            [&](OpBuilder &bb) -> SmallVector<Value> { return {nil(bb)}; },
            [&](OpBuilder &bb) -> SmallVector<Value> { return {elem(bb, out0, 0)}; })[0];
        SmallVector<Value> inits = out0.vals();               // the outer position
        auto in0 = enter(b, firstInner).vals();
        inits.append(in0.begin(), in0.end());                  // the inner position
        inits.append({nil(b), c64(b, 0), c64(b, 0)});          // temp, total, lastCount
        SmallVector<Type> types = posTypes();
        auto pt = posTypes();
        types.append(pt.begin(), pt.end());
        types.append({V(), i64(), i64()});
        SmallVector<Type> condTypes(types);
        condTypes.push_back(i64());
        auto w = scf::WhileOp::create(b, loc, condTypes, inits,
            [&](OpBuilder &bb, Location, ValueRange a) {
                Value c = minS(bb, c64(bb, kSegment), sub(bb, before, a[13]));
                SmallVector<Value> fwd(a.begin(), a.end());
                fwd.push_back(c);
                scf::ConditionOp::create(bb, loc, sgtZero(bb, c), fwd);
            },
            [&](OpBuilder &bb, Location, ValueRange a) {
                Value c = a.back();
                auto alloc = SpanAllocOp::create(bb, loc, V(), cursorOf(kind), arith::TruncIOp::create(bb, loc, i32(), c));
                Value bk = alloc.getBuffer(), cur = alloc.getCursor();
                SmallVector<Value> fi(a.begin(), a.begin() + 12);
                fi.push_back(c64(bb, 0));
                SmallVector<Type> ft = posTypes();
                ft.append(pt.begin(), pt.end());
                ft.push_back(i64());
                auto fill = scf::WhileOp::create(bb, loc, ft, fi,
                    [&](OpBuilder &b2, Location, ValueRange x) { scf::ConditionOp::create(b2, loc, slt(b2, x[12], c), x); },
                    [&](OpBuilder &b2, Location, ValueRange x) {
                        Pos outer = Pos::of(x.slice(0, 6)), inner = Pos::of(x.slice(6, 6));
                        SmallVector<Value> y = ifElse(b2, atNil(b2, inner), ft,
                            [&](OpBuilder &b3) -> SmallVector<Value> {
                                // The inner list is done: the next inner list.
                                Pos o2 = advance(b3, outer);
                                Value nx = elem(b3, o2, 0);
                                SmallVector<Value> r = o2.vals();
                                auto iv = enter(b3, nx).vals();
                                r.append(iv.begin(), iv.end());
                                r.push_back(x[12]);
                                return r;
                            },
                            [&](OpBuilder &b3) -> SmallVector<Value> {
                                SpanStoreOp::create(b3, loc, bk, cur, x[12], elem(b3, inner, kind));
                                SmallVector<Value> r = outer.vals();
                                auto iv = advance(b3, inner).vals();
                                r.append(iv.begin(), iv.end());
                                r.push_back(add(b3, x[12], c64(b3, 1)));
                                return r;
                            });
                        scf::YieldOp::create(b2, loc, y);
                    });
                SpanFinishOp::create(bb, loc, bk, cur);
                SmallVector<Value> y(fill.getResults().begin(), fill.getResults().begin() + 12);
                y.append({cons(bb, bk, 0, a[12]), add(bb, a[13], c), c});
                scf::YieldOp::create(bb, loc, y);
            });
        return link(b, w.getResult(12), w.getResult(13), w.getResult(14), last, lengthOf(b, last), kind);
    }

    // take n: Nil when n <= 0, the list itself when n reaches its length, else a copy of the first n.
    Value take(Value n, Value list, int64_t kind) {
        return ifElse(b, sle(b, n, c64(b, 0)), {V()},
            [&](OpBuilder &bb) -> SmallVector<Value> { return {nil(bb)}; },
            [&](OpBuilder &bb) -> SmallVector<Value> {
                return {ifElse(bb, sge(bb, n, lengthOf(bb, list)), {V()},
                    [&](OpBuilder &) -> SmallVector<Value> { return {list}; },
                    [&](OpBuilder &b2) -> SmallVector<Value> { return {copyOnto(b2, list, kind, nil(b2), c64(b2, 0), n)}; })[0]};
            })[0];
    }

    // drop n: walks cons cells; in a chunk, Nil when n reaches `len`, a view at offset + n when n is inside
    // the run, else the next node with n less the run.
    Value drop(Value n, Value list, int64_t kind) {
        auto w = scf::WhileOp::create(b, loc, TypeRange{V(), i64(), V(), i1()},
            ValueRange{list, n, nil(b), arith::ConstantOp::create(b, loc, b.getBoolAttr(false))},
            [&](OpBuilder &bb, Location, ValueRange a) {
                Value go = andI(bb, andI(bb, arith::CmpIOp::create(bb, loc, arith::CmpIPredicate::sgt, a[1], c64(bb, 0)),
                                         ne(bb, nodeKind(bb, a[0]), c32(bb, 0))),
                                arith::XOrIOp::create(bb, loc, a[3], arith::ConstantOp::create(bb, loc, bb.getBoolAttr(true))));
                scf::ConditionOp::create(bb, loc, go, a);
            },
            [&](OpBuilder &bb, Location, ValueRange a) {
                Value node = a[0], m = a[1];
                SmallVector<Value> y = ifElse(bb, eq(bb, nodeKind(bb, node), c32(bb, 1)), {V(), i64(), V(), i1()},
                    [&](OpBuilder &b2) -> SmallVector<Value> {
                        return {ListConsTailOp::create(b2, loc, V(), node), sub(b2, m, c64(b2, 1)), a[2], a[3]};
                    },
                    [&](OpBuilder &b2) -> SmallVector<Value> {
                        auto ch = ListChunkOp::create(b2, loc, TypeRange{V(), i64(), i64(), V()}, node);
                        Value run = minS(b2, ch.getLen(), sub(b2, capacity(b2, ch.getBacking()), ch.getOffset()));
                        return ifElse(b2, sge(b2, m, ch.getLen()), {V(), i64(), V(), i1()},
                            [&](OpBuilder &b3) -> SmallVector<Value> {
                                return {nil(b3), c64(b3, 0), nil(b3), arith::ConstantOp::create(b3, loc, b3.getBoolAttr(false))};
                            },
                            [&](OpBuilder &b3) -> SmallVector<Value> {
                                return ifElse(b3, slt(b3, m, run), {V(), i64(), V(), i1()},
                                    [&](OpBuilder &b4) -> SmallVector<Value> {
                                        Value view = ListMakeChunkOp::create(b4, loc, V(), ch.getBacking(),
                                            add(b4, ch.getOffset(), m), sub(b4, ch.getLen(), m), ch.getNext(),
                                            b4.getI64IntegerAttr(kind));
                                        return {node, c64(b4, 0), view, arith::ConstantOp::create(b4, loc, b4.getBoolAttr(true))};
                                    },
                                    [&](OpBuilder &b4) -> SmallVector<Value> {
                                        return {ch.getNext(), sub(b4, m, run), a[2], a[3]};
                                    });
                            });
                    });
                scf::YieldOp::create(bb, loc, y);
            });
        // A view, when one was made; else the node the walk stopped at.
        return sel(b, w.getResult(3), w.getResult(2), w.getResult(0));
    }

    Value sgtZero(OpBuilder &bb, Value v) { return arith::CmpIOp::create(bb, loc, arith::CmpIPredicate::sgt, v, c64(bb, 0)); }

    Operation *op;
    OpBuilder b;
    Location loc;
    MLIRContext *ctx;
    Value callback;
    FlatSymbolRefAttr callee;
    SmallVector<Value, 4> captures;
    SmallVector<int64_t, 5> inKinds;
    int64_t resultKind = 0;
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
    // Replaces each eco.list.append with a `kind` that is not the whole body of its function (as it is in
    // List.append's specializations) by a call to a private `__eco_list_append_k<kind>`, created once per kind,
    // whose body is that append. `++` on lists carries a kind since plans/native-vs-js-gaps.md N1, and one
    // expansion of the append template is several KB, so the many `++` sites share one copy per kind.
    void outlineAppends() {
        ModuleOp m = getOperation();
        SmallVector<ListAppendOp> sites;
        m.walk([&](ListAppendOp a) {
            if (!a.getKind())
                return;
            auto f = a->getParentOfType<func::FuncOp>();
            bool wholeBody = f && f.getBody().hasOneBlock() &&
                             f.getBody().front().getOperations().size() == 2 &&
                             a->getParentOp() == f.getOperation() &&
                             llvm::is_contained(f.getArguments(), a.getLhs()) &&
                             llvm::is_contained(f.getArguments(), a.getRhs());
            if (!wholeBody)
                sites.push_back(a);
        });
        if (sites.empty())
            return;
        MLIRContext *ctx = m.getContext();
        Type v = ValueType::get(ctx);
        std::map<int64_t, FlatSymbolRefAttr> helpers;
        for (ListAppendOp a : sites) {
            int64_t k = *a.getKind();
            FlatSymbolRefAttr &sym = helpers[k];
            if (!sym) {
                std::string name = "__eco_list_append_k" + std::to_string(k);
                if (!m.lookupSymbol<func::FuncOp>(name)) {
                    OpBuilder fb(ctx);
                    fb.setInsertionPointToEnd(m.getBody());
                    auto f = func::FuncOp::create(fb, m.getLoc(), name, fb.getFunctionType({v, v}, {v}));
                    f.setPrivate();
                    f->setAttr("eco.logical_param_types", fb.getStrArrayAttr({"value", "value"}));
                    f->setAttr("eco.logical_result_types", fb.getStrArrayAttr({"value"}));
                    Block *entry = f.addEntryBlock();
                    OpBuilder bb = OpBuilder::atBlockBegin(entry);
                    auto body = ListAppendOp::create(bb, m.getLoc(), v, entry->getArgument(0), entry->getArgument(1),
                                                     bb.getI64IntegerAttr(k));
                    ReturnOp::create(bb, m.getLoc(), ValueRange{body.getResult()});
                }
                sym = FlatSymbolRefAttr::get(ctx, name);
            }
            OpBuilder b(a);
            auto call = CallOp::create(b, a.getLoc(), TypeRange{v}, ValueRange{a.getLhs(), a.getRhs()}, sym, nullptr,
                                       nullptr);
            a.getResult().replaceAllUsesWith(call->getResult(0));
            a.erase();
        }
    }

    // Expands the List template ops (plans/eco-span-05). An eco.list.append without `kind` keeps its C++
    // lowering (list.chunks off, D8).
    void expandLists() {
        outlineAppends();
        SmallVector<Operation *> ops;
        getOperation().walk([&](Operation *op) {
            if (isa<ListMapOp, ListMap2Op, ListMap3Op, ListMap4Op, ListMap5Op, ListIndexedMapOp, ListFilterOp,
                    ListFilterMapOp, ListFoldlOp, ListFoldrOp, ListAnyOp, ListAllOp, ListSortWithOp, ListLengthOp,
                    ListReverseOp, ListConcatOp, ListTakeOp, ListDropOp>(op))
                ops.push_back(op);
            else if (auto a = dyn_cast<ListAppendOp>(op))
                if (a.getKind())
                    ops.push_back(op);
        });
        int64_t direct[kLCount] = {}, generic[kLCount] = {};
        // The map family builds cons cells (plans/eco-span-05, P3 measurement): a chunked result costs every
        // later `x :: rest` walk in compiled Elm a view per element. ECO_LIST_TEMPLATE_CHUNKS=1 builds chunks.
        const char *chunksEnv = ::getenv("ECO_LIST_TEMPLATE_CHUNKS");
        bool consMaps = !(chunksEnv && chunksEnv[0] == '1');
        for (Operation *op : ops) {
            ListTemplateExpander e(op);
            e.consOut = consMaps && isa<ListMapOp, ListMap2Op, ListMap3Op, ListMap4Op, ListMap5Op, ListIndexedMapOp,
                                         ListFilterOp, ListFilterMapOp>(op);
            int k = kLCount;
            Value r;
            if (auto o = dyn_cast<ListMapOp>(op)) {
                e.setCallback(o); k = kLMap; r = e.mapN(ValueRange{o.getList()}, false);
            } else if (auto o = dyn_cast<ListMap2Op>(op)) {
                e.setCallback(o); k = kLMapN; r = e.mapN(ValueRange{o.getXs(), o.getYs()}, false);
            } else if (auto o = dyn_cast<ListMap3Op>(op)) {
                e.setCallback(o); k = kLMapN; r = e.mapN(ValueRange{o.getXs(), o.getYs(), o.getZs()}, false);
            } else if (auto o = dyn_cast<ListMap4Op>(op)) {
                e.setCallback(o); k = kLMapN; r = e.mapN(ValueRange{o.getWs(), o.getXs(), o.getYs(), o.getZs()}, false);
            } else if (auto o = dyn_cast<ListMap5Op>(op)) {
                e.setCallback(o); k = kLMapN;
                r = e.mapN(ValueRange{o.getVs(), o.getWs(), o.getXs(), o.getYs(), o.getZs()}, false);
            } else if (auto o = dyn_cast<ListIndexedMapOp>(op)) {
                e.setCallback(o); k = kLIndexedMap; r = e.mapN(ValueRange{o.getList()}, true);
            } else if (auto o = dyn_cast<ListFilterOp>(op)) {
                e.setCallback(o); k = kLFilter; r = e.filter(o.getList());
            } else if (auto o = dyn_cast<ListFilterMapOp>(op)) {
                e.setCallback(o); k = kLFilterMap; r = e.filterMap(o);
            } else if (auto o = dyn_cast<ListFoldlOp>(op)) {
                e.setCallback(o); k = kLFoldl; r = e.foldl(o.getAcc(), o.getList());
            } else if (auto o = dyn_cast<ListFoldrOp>(op)) {
                e.setCallback(o); k = kLFoldr; r = e.foldr(o.getAcc(), o.getList());
            } else if (auto o = dyn_cast<ListAnyOp>(op)) {
                e.setCallback(o); k = kLAny; r = e.anyAll(o.getList(), false);
            } else if (auto o = dyn_cast<ListAllOp>(op)) {
                e.setCallback(o); k = kLAll; r = e.anyAll(o.getList(), true);
            } else if (auto o = dyn_cast<ListSortWithOp>(op)) {
                e.setCallback(o); k = kLSortWith; r = e.sortWith(o.getList());
            } else if (auto o = dyn_cast<ListLengthOp>(op)) {
                k = kLLength; r = e.length(o.getList());
            } else if (auto o = dyn_cast<ListReverseOp>(op)) {
                k = kLReverse; r = e.reverse(o.getList(), o.getKind());
            } else if (auto o = dyn_cast<ListAppendOp>(op)) {
                k = kLAppend; r = e.appendOf(e.b, o.getLhs(), o.getRhs(), *o.getKind());
            } else if (auto o = dyn_cast<ListConcatOp>(op)) {
                k = kLConcat; r = e.concat(o.getLists(), o.getKind());
            } else if (auto o = dyn_cast<ListTakeOp>(op)) {
                k = kLTake; r = e.take(o.getN(), o.getList(), o.getKind());
            } else if (auto o = dyn_cast<ListDropOp>(op)) {
                k = kLDrop; r = e.drop(o.getN(), o.getList(), o.getKind());
            }
            (op->getAttr("callee") ? direct : generic)[k]++;
            e.replaceWith(r);
        }
        if (::getenv("ECO_SPAN_TEMPLATE_REPORT"))
            for (int k = 0; k < kLCount; ++k)
                if (direct[k] || generic[k])
                    std::fprintf(stderr, "[span-template] %s direct=%lld generic=%lld\n", kListKindNames[k],
                                 static_cast<long long>(direct[k]), static_cast<long long>(generic[k]));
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
        expandLists();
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
