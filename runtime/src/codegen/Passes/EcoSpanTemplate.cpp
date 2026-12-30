//===- EcoSpanTemplate.cpp - Array, String and list ops to loops ----------===//
//
// Many of Elm's core functions on arrays, Strings and lists, such as `map` and
// `foldl`, call a function that the program passes in once per element. When
// they are calls into C++, the compiler can neither inline that function into
// the loop nor see the loop. The front end therefore emits an op for such a
// call, called a template op, and this pass replaces the op by the code of the
// loop. A few template ops have no callback (`eco.string.reverse`,
// `eco.list.append` and others) and are expanded for the loop alone.
// `eco.parser.is_sub_char` does have a callback, but it tests a single
// character and becomes code without a loop.
//
// Each kind of container has a class that expands its ops: `TemplateExpander`
// for JsArrays, the flat arrays that Elm's `Array` is built from,
// `StringTemplateExpander` for Strings, and `ListTemplateExpander` for lists.
// `EcoSpanTemplatePass` finds the ops and runs the expanders. The list expander
// is the largest part of the file, because a list mixes two kinds of node.
//
// The callback. A template op holds the closure and, when the front end has
// proved which function it must be, that function's name (`callee`) and the
// closure's captured values. With a `callee` the loop calls the function
// directly, captures first, and LLVM can inline it. Without one it applies the
// closure through an `eco.papExtend` marked `segmentation_unknown`, which works
// however the closure takes its arguments. Values pass to and from the callback
// in the slot kinds of their Elm types: 0 a heap word, 1 Int, 2 Float, 3 Char.
// An Int, Float or Char is thus never boxed on the way. A Bool is passed as a
// heap word, and is unboxed to an `i1` where the loop tests it.
//
// Memory. The loops read and write with the `eco.span` ops, which address the
// elements of an object through a cursor. The callback may run a collection,
// which moves objects. The loops are written so that this is safe:
//
// - Objects are held as SSA values, which LLVM's RS4GC pass relocates. Cursors
//   of arrays and of list backings are indices, which do not change.
//   SpanToLLVM rebuilds the ones that do hold pointers, those of Strings.
// - Array accesses marked `resolved` go through a base address from
//   `eco.span.resolve`, taken once before the loop and carried through it as an
//   iteration argument. SpanToLLVM takes it again after each op that may
//   collect, and the backend drops that again where it finds that no
//   collection can happen.
// - A new array or list backing is a builder, an object that the collector
//   knows is still being filled, from `eco.span.alloc` to `eco.span.finish`.
//   The collector must not read slots that are not filled yet: storing into an
//   array of heap words raises its length, and a backing of heap words is
//   zeroed when it is allocated.
//
// An op marked `published` reads an object that no longer changes, and counts
// as having no memory effect.
//
// The order of the callback's calls is kept only where the result depends on
// it. `foldl` goes first to last and `foldr` last to first. The other ops with a
// callback, except `eco.list.sort_with`, go first to last, whatever order the
// function they replace has, so `Debug.log` calls in a callback may print in
// another order. `eco.list.sort_with` calls its comparator in the order that its
// merge sort needs.
//
// When `ECO_SPAN_TEMPLATE_REPORT` is set, to any value, the pass prints to
// stderr how many ops of each kind it expanded with a `callee` and without.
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

/// The array template ops, as indices into `kKindNames` and the pass's counters.
enum TemplateKind : int64_t { kMap = 0, kIndexedMap = 1, kInitialize = 2, kFoldl = 3, kFoldr = 4 };

/// The names the report prints for the values of `TemplateKind`, in their order.
const char *const kKindNames[] = {"map", "indexed_map", "initialize", "foldl", "foldr"};

/// Returns the span element of slot kind `kind` (1 Int, 2 Float, 3 Char). Any other number gives `Boxed`.
SpanElem elemOfKind(int64_t kind) {
    switch (kind) {
    case 1: return SpanElem::Int;
    case 2: return SpanElem::Float;
    case 3: return SpanElem::Char;
    default: return SpanElem::Boxed;
    }
}

/// Returns the SSA type that holds a value of slot kind `kind`. Any number but 1 to 3 gives `!eco.value`.
Type typeOfKind(MLIRContext *ctx, int64_t kind) {
    switch (kind) {
    case 1: return IntegerType::get(ctx, 64);
    case 2: return Float64Type::get(ctx);
    case 3: return getEcoCharType(ctx);
    default: return ValueType::get(ctx);
    }
}

/// Returns the slot kind of a value of SSA type `t`: 0 for every type but those of Int, Float and Char.
int8_t kindOfType(Type t) {
    if (t.isInteger(64)) return 1;
    if (t.isF64()) return 2;
    if (isEcoCharType(t)) return 3;
    return 0;
}

/// The expansion of one array template op.
///
/// It is made from the op, builds the loop just before it with `mapLike`, `initialize` or `fold`, and then replaces the
/// op with `replaceWith`. It refers to the op, which must not be erased before that. After `replaceWith` the object
/// must not be used.
class TemplateExpander {
public:
    /// Creates the expansion of `typedOp`, one of the `eco.array` ops with a callback, and reads its callback,
    /// captures and slot kinds. Adds nothing to the IR.
    template <typename OpT>
    explicit TemplateExpander(OpT typedOp)
        : op(typedOp.getOperation()), b(typedOp), loc(typedOp.getLoc()), ctx(typedOp.getContext()),
          callback(typedOp.getCallback()), callee(typedOp.getCalleeAttr()),
          elemKind(typedOp.getElemKind()), resultKind(typedOp.getResultKind()) {
        for (Value v : typedOp.getCaptures())
            captures.push_back(v);
    }

    /// Makes every use of the op's result use `result` instead, and erases the op.
    void replaceWith(Value result) {
        op->getResult(0).replaceAllUsesWith(result);
        op->erase();
    }

private:
    /// The op being expanded, never null. It belongs to the module and is erased by `replaceWith`.
    Operation *op;
    /// Inserts just before `op`. The functions that take a builder insert where that one stands.
    OpBuilder b;
    Location loc;
    MLIRContext *ctx;               ///< The context of `op`, which outlives this object.
    Value callback;                 ///< The closure.
    FlatSymbolRefAttr callee;       ///< The function the closure must be, or null if it is not known.
    int64_t elemKind, resultKind;   ///< The slot kinds of the array's elements and of the callback's result.
    SmallVector<Value, 4> captures; ///< The leading arguments of a direct call of `callee`.

    /// Returns the type `i64`.
    Type i64() { return b.getI64Type(); }
    /// Returns the type `i32`.
    Type i32() { return b.getI32Type(); }
    /// Emits the `i64` constant `v`.
    Value i64Const(OpBuilder &bb, int64_t v) {
        return arith::ConstantOp::create(bb, loc, bb.getI64IntegerAttr(v));
    }
    /// Returns the type of a cursor over an array whose elements have slot kind `kind`.
    SpanCursorType cursorOfKind(int64_t kind) { return SpanCursorType::get(ctx, SpanFamily::Array, elemOfKind(kind)); }

    /// Emits the resolution of the array `v` and returns the base address that `load` and `store` take.
    Value resolve(Value v) { return SpanResolveOp::create(b, loc, v.getType(), SpanFamily::Array, v, Value()); }

    /// Emits a read of element `i` through `base`, a result of `resolve`. `cursor` is a cursor over the same array and
    /// `t` the element's SSA type.
    Value load(OpBuilder &bb, Location l, Type t, Value base, Value cursor, Value i) {
        auto ld = SpanLoadOp::create(bb, l, t, base, cursor, i);
        ld.setResolved(true);
        return ld;
    }
    /// Emits a write of `v` as element `i` through `base`, a result of `resolve` for an array that is being built.
    /// `cursor` is the cursor from that array's allocation. Elements must be written in index order.
    void store(OpBuilder &bb, Location l, Value base, Value cursor, Value i, Value v) {
        auto st = SpanStoreOp::create(bb, l, base, cursor, i, v);
        st.setResolved(true);
    }

    /// Emits a call of the callback on `args` and returns its result, of type `resultType`: a direct call of `callee`
    /// if there is one, and otherwise an application of the closure.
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

    /// Emits a cursor over the whole of the op's input `array`.
    Value publishedCursor(Value array) {
        auto c = SpanCursorOp::create(b, loc, cursorOfKind(elemKind), array);
        c.setPublished(true);
        return c;
    }

    /// Emits a read of the length of the op's input `array`, and returns it as an `i32` and as an `i64`.
    std::pair<Value, Value> lengthOf(Value array) {
        auto len = SpanLengthOp::create(b, loc, i32(), SpanFamily::Array, array);
        len.setPublished(true);
        Value n32 = len;
        Value n64 = arith::ExtUIOp::create(b, loc, i64(), n32);
        return {n32, n64};
    }

    /// Emits the allocation of the result array for `n32` elements, and returns the array and its cursor. The array is
    /// a builder until `eco.span.finish`.
    std::pair<Value, Value> allocResult(Value n32) {
        auto alloc = SpanAllocOp::create(b, loc, ValueType::get(ctx),
                                         cursorOfKind(resultKind), n32);
        return {alloc.getBuffer(), alloc.getCursor()};
    }

public:
    /// Emits the loop of `map`, or of `indexed_map` when `offset` is not null, and returns the new array. Its element
    /// i is `f(a[i])`, or `f(offset + i, a[i])`.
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

    /// Emits the loop of `initialize` and returns the new array, whose element i is `f(offset + i)` for i in
    /// `[0, size)`. A negative `size` gives an empty array.
    ///
    /// A `size` of 2^32 or more is not handled, and nothing checks for it. The array is allocated with the low 32 bits
    /// of `size` as its capacity, but the loop runs to the whole of `size`, so it writes past the end of the array.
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

    /// Emits the loop of `foldl`, or of `foldr` when `reverse`, and returns the final accumulator. Each step computes
    /// `acc = f(a[j], acc)`, starting from `acc0`, for j ascending, or descending when `reverse`.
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
// String templates
//===----------------------------------------------------------------------===//

/// Adds a private declaration of the runtime function `name`, of type `ft`, to `m`, unless `m` already has a function
/// of that name.
void ensureKernelDecl(ModuleOp m, StringRef name, FunctionType ft) {
    if (m.lookupSymbol<func::FuncOp>(name))
        return;
    OpBuilder b(m.getContext());
    b.setInsertionPointToEnd(m.getBody());
    auto f = func::FuncOp::create(b, m.getLoc(), name, ft);
    f.setPrivate();
    f->setAttr("is_kernel", b.getBoolAttr(true));
}

/// The String template ops, as indices into `kStringKindNames` and the pass's counters.
enum StringKind : int { kSFoldl = 0, kSFoldr, kSAny, kSAll, kSMap, kSFilter, kSIsSubChar, kSReverse };
/// The names the report prints for the values of `StringKind`, in their order.
const char *const kStringKindNames[] = {"string.foldl", "string.foldr", "string.any",   "string.all",
                                        "string.map",   "string.filter", "parser.is_sub_char", "string.reverse"};

/// The expansion of one String template op, `eco.parser.is_sub_char` included.
///
/// It is made from the op, builds the replacement code just before it with `templ`, `reverse` or `isSubChar`, and then
/// replaces the op with `replaceWith`. It refers to the op, which must not be erased before that. After `replaceWith`
/// the object must not be used.
///
/// A String is a sequence of UTF-16 units, stored in one of two widths: u8, which holds only ASCII units, or u16. It is
/// either flat, with its units in one place, or a rope, a tree whose leaves are flat Strings of either width. Code is
/// emitted for both widths, and the String's form selects between them at run time. Only `isSubChar` flattens a rope.
/// The others visit its leaves in turn, so a surrogate pair may be split between two leaves; `walk` handles that.
///
/// A callback that collects may move the String. SpanToLLVM then rebuilds the cursor from the flat String or leaf.
class StringTemplateExpander {
public:
    /// Creates the expansion of `typedOp`, a String template op with a callback, and reads its callback and captures.
    /// Adds nothing to the IR.
    template <typename OpT>
    explicit StringTemplateExpander(OpT typedOp)
        : op(typedOp.getOperation()), b(typedOp), loc(typedOp.getLoc()), ctx(typedOp.getContext()),
          callback(typedOp.getCallback()), callee(typedOp.getCalleeAttr()) {
        for (Value v : typedOp.getCaptures())
            captures.push_back(v);
    }

    /// Creates the expansion of `r`, which has no callback, so only `reverse` may be used on it.
    explicit StringTemplateExpander(StringReverseOp r)
        : op(r.getOperation()), b(r), loc(r.getLoc()), ctx(r.getContext()) {}

    /// Makes every use of the op's result use `result` instead, and erases the op.
    void replaceWith(Value result) {
        op->getResult(0).replaceAllUsesWith(result);
        op->erase();
    }

    /// Emits the expansion of `foldl`, `foldr`, `any`, `all`, `map` or `filter` over `str`, and returns the result.
    /// `kind` must be one of those six. `acc` is the initial accumulator of a fold, and null for the others.
    ///
    /// `foldr` visits the code points last to first and the others first to last. `any` and `all` stop at the first
    /// code point that decides the answer. `map` and `filter` collect their result in the runtime's String unit
    /// scratch, a per-thread stack of units, because its length is not known in advance.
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
        // Named, because a StepFn does not own the callable it refers to.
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
            default: { // filter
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
        if (kind == kSAny) // until a Char is accepted
            keep = [&](OpBuilder &bb, Location l, ValueRange carried) -> Value {
                return arith::XOrIOp::create(bb, l, carried[0], arith::ConstantOp::create(bb, l, bb.getBoolAttr(true)));
            };
        else if (kind == kSAll) // until a Char is rejected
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

    /// Emits the expansion of `String.reverse` on `str` and returns the new String. A surrogate pair stays in order.
    ///
    /// A flat String is copied into a new one of the same length and width, read from the end, with nothing between the
    /// allocation and `eco.span.finish` that can collect. A rope is walked backward into the runtime's String unit
    /// scratch, which chooses the width when the String is made from it.
    Value reverse(Value str) {
        ModuleOp m = op->getParentOfType<ModuleOp>();
        declareWalkHelpers(m);
        ensureKernelDecl(m, "eco_string_scratch_mark", FunctionType::get(ctx, {}, {i64()}));
        ensureKernelDecl(m, "eco_string_scratch_push_cp", FunctionType::get(ctx, {i64()}, {}));
        ensureKernelDecl(m, "eco_string_scratch_finish", FunctionType::get(ctx, {i64()}, {ValueType::get(ctx)}));
        Value isRope = ropeTest(b, loc, str);
        auto ifOp = scf::IfOp::create(b, loc, isRope,
            [&](OpBuilder &bb, Location l) {
                // `walk` and `scratch` below emit through `b`, so it stands in this branch meanwhile.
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
                // `byWidth` emits through `b`, so it stands in this branch meanwhile.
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

    /// Emits the expansion of elm/parser's `isSubChar` on the character of `str` at unit `offset`, and returns an
    /// `i64`:
    ///
    /// - -1 if `offset` is outside the String or the callback rejects the character;
    /// - -2 if the callback accepts it and it is a newline;
    /// - otherwise the offset after it, which is `offset + 2` if the unit at `offset` is any surrogate, paired or not,
    ///   and `offset + 1` if not.
    Value isSubChar(Value offset, Value str) {
        Value f = StringFlatOp::create(b, loc, ValueType::get(ctx), str);
        auto len = SpanLengthOp::create(b, loc, i64(), SpanFamily::String, f);
        len.setPublished(true);
        Value nonNeg = arith::CmpIOp::create(b, loc, arith::CmpIPredicate::sge, offset, i64Const(b, loc, 0));
        Value below = arith::CmpIOp::create(b, loc, arith::CmpIPredicate::slt, offset, len);
        Value inRange = arith::AndIOp::create(b, loc, nonNeg, below);
        auto outer = scf::IfOp::create(b, loc, inRange,
            [&](OpBuilder &bb, Location l) {
                // `byWidth` emits through `b`, so it stands in this branch meanwhile.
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
    /// The op being expanded, never null. It belongs to the module and is erased by `replaceWith`.
    Operation *op;
    /// Inserts just before `op`, except while `reverse` or `isSubChar` builds a branch. The functions that take a
    /// builder insert where that one stands.
    OpBuilder b;
    Location loc;
    MLIRContext *ctx;               ///< The context of `op`, which outlives this object.
    Value callback;                 ///< The closure, or null for `eco.string.reverse`.
    FlatSymbolRefAttr callee;       ///< The function the closure must be, or null if it is not known.
    SmallVector<Value, 4> captures; ///< The leading arguments of a direct call of `callee`.

    /// Returns the type `i64`.
    Type i64() { return b.getI64Type(); }
    /// Emits the `i64` constant `v`.
    Value i64Const(OpBuilder &bb, Location l, int64_t v) {
        return arith::ConstantOp::create(bb, l, bb.getI64IntegerAttr(v));
    }

    /// Emits a call of the runtime function `name`, which must be declared in the module, and returns its results. It
    /// is used for the String unit scratch and for the leaf stack.
    SmallVector<Value, 1> scratch(OpBuilder &bb, Location l, StringRef name, ValueRange args, TypeRange results) {
        auto c = CallOp::create(bb, l, results, args, FlatSymbolRefAttr::get(ctx, name), nullptr, nullptr);
        return SmallVector<Value, 1>(c.getResults().begin(), c.getResults().end());
    }

    /// Emits the work on one code point: takes it as an `i32`, with the carried values, and returns the next carried
    /// values.
    ///
    /// `walk` calls it several times, each time in another block, so it must emit all that it needs at the builder it
    /// is given. It does not own the callable, which must live until the walk has been built.
    using StepFn = llvm::function_ref<SmallVector<Value>(OpBuilder &, Location, Value, ValueRange)>;
    /// Emits the test whether to go on, an `i1` computed from the carried values. An empty one means that the walk does
    /// not stop early. `walk` calls it several times, each time in another block.
    using KeepFn = std::function<Value(OpBuilder &, Location, ValueRange)>;

    /// Declares in `m` the runtime functions of the leaf stack, which `walk` uses: a per-thread stack that holds the
    /// leaves of a rope and that the collector keeps current.
    void declareWalkHelpers(ModuleOp m) {
        ensureKernelDecl(m, "eco_string_leaves_mark", FunctionType::get(ctx, {}, {i64()}));
        ensureKernelDecl(m, "eco_string_leaves_push", FunctionType::get(ctx, {ValueType::get(ctx)}, {i64()}));
        ensureKernelDecl(m, "eco_string_leaf_at", FunctionType::get(ctx, {i64(), i64()}, {ValueType::get(ctx)}));
        ensureKernelDecl(m, "eco_string_leaves_pop", FunctionType::get(ctx, {i64()}, {}));
    }

    /// Emits the test whether `str` is a rope, as an `i1`.
    Value ropeTest(OpBuilder &bb, Location l, Value str) {
        Value r = StringShapeOp::create(bb, l, bb.getI32Type(), str);
        return arith::CmpIOp::create(bb, l, arith::CmpIPredicate::eq, r,
                                     arith::ConstantOp::create(bb, l, bb.getI32IntegerAttr(3)));
    }

    /// Emits the test whether the unit `u` (`i64`) is a high surrogate, the first unit of a pair.
    Value isHighSurrogate(OpBuilder &bb, Location l, Value u) {
        Value m = arith::AndIOp::create(bb, l, u, i64Const(bb, l, 0xFC00));
        return arith::CmpIOp::create(bb, l, arith::CmpIPredicate::eq, m, i64Const(bb, l, 0xD800));
    }
    /// Emits the test whether the unit `u` (`i64`) is a low surrogate, the second unit of a pair.
    Value isLowSurrogate(OpBuilder &bb, Location l, Value u) {
        Value m = arith::AndIOp::create(bb, l, u, i64Const(bb, l, 0xFC00));
        return arith::CmpIOp::create(bb, l, arith::CmpIPredicate::eq, m, i64Const(bb, l, 0xDC00));
    }
    /// Emits the code point, an `i32`, of the surrogate pair `hi`, `lo` (`i64` units). The value means nothing if the
    /// two are not a pair.
    Value combine(OpBuilder &bb, Location l, Value hi, Value lo) {
        Value h = arith::ShLIOp::create(bb, l, arith::SubIOp::create(bb, l, hi, i64Const(bb, l, 0xD800)), i64Const(bb, l, 10));
        Value v = arith::AddIOp::create(bb, l, arith::AddIOp::create(bb, l, h,
                      arith::SubIOp::create(bb, l, lo, i64Const(bb, l, 0xDC00))), i64Const(bb, l, 0x10000));
        return arith::TruncIOp::create(bb, l, bb.getI32Type(), v);
    }
    /// Emits the unit `u` (`i64`) as a Char, an `i32`.
    Value toChar(OpBuilder &bb, Location l, Value u) { return arith::TruncIOp::create(bb, l, bb.getI32Type(), u); }
    /// Emits a read of the unit at position `pos` of `leaf`, as an `i64`. `c`, of type `ct`, is a cursor at its start.
    Value unitAt(OpBuilder &bb, Location l, Value leaf, Value c, SpanCursorType ct, Value pos) {
        Value c1 = SpanAdvanceOp::create(bb, l, ct, c, pos);
        return SpanReadOp::create(bb, l, i64(), ct, leaf, c1).getValue();
    }

    /// Emits `keep` on `carried`, or the constant true if `keep` is empty.
    Value going(OpBuilder &bb, Location l, const KeepFn &keep, ValueRange carried) {
        return keep ? keep(bb, l, carried) : Value(arith::ConstantOp::create(bb, l, bb.getBoolAttr(true)));
    }

    /// Emits `step` on `cp` under the condition `cond`, and returns the carried values after it. Where `cond` is false
    /// they are `carried`. `types` is not used.
    SmallVector<Value> stepIf(OpBuilder &bb, Location l, Value cond, Value cp, ValueRange carried,
                              TypeRange types, StepFn step) {
        auto ifOp = scf::IfOp::create(bb, l, cond,
            [&](OpBuilder &b2, Location l2) { scf::YieldOp::create(b2, l2, step(b2, l2, cp, carried)); },
            [&](OpBuilder &b2, Location l2) { scf::YieldOp::create(b2, l2, carried); });
        (void)types;
        return SmallVector<Value>(ifOp.getResults().begin(), ifOp.getResults().end());
    }

    /// Emits a walk over the code points of `str`, first to last, or last to first when `backward`, and returns the
    /// carried values after it. They start as `inits`, of types `types`, and `step` computes the next ones for each
    /// code point. The walk ends early once `keep`, if there is one, is false.
    ///
    /// An outer loop visits the leaves. Those of a rope are first pushed on the runtime's leaf stack; a flat String is
    /// its own single leaf. An inner loop, chosen by the leaf's width, visits the code points of one leaf.
    ///
    /// The halves of a surrogate pair may lie in two leaves. A leaf that ends, in the direction of the walk, in a half
    /// that the next leaf could complete does not pass it to `step`. It hands the unit on as `pending`, an `i64` in
    /// which 0 means none. The next leaf passes on the pair, or the pending unit alone if its own first unit does not
    /// complete it. So `step` sees the code points of the whole String, wherever it is split.
    SmallVector<Value> walk(Value str, bool backward, ValueRange inits, TypeRange types, StepFn step,
                            KeepFn keep) {
        // One read of the shape tells a rope from a flat String and gives the flat one's width, so walking a flat
        // String needs no call to the runtime's leaf stack.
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
        SmallVector<Value> oInits{i64Const(b, loc, 0), i64Const(b, loc, 0)}; // leaves done, pending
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

    /// Emits the walk over `leaf`, a leaf of width u8, or the Empty constant, for which only a pending unit is visited.
    /// The parameters are as for `walk`, with `ct` the cursor type, `pending` the unit handed on by the leaf before,
    /// and `carried` the carried values. Returns the new pending unit, which is always 0, and then the carried values.
    ///
    /// ASCII units cannot complete a pair, so a pending unit goes to `step` alone, before the leaf's own units.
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

    /// Emits the forward walk over `leaf`, a leaf of width u16. The parameters are as for `leaf8`, with `isLast` an
    /// `i1`, whether this is the last leaf. Returns the new pending unit and then the carried values.
    ///
    /// The code has three parts. The entry deals with a pending high surrogate, pairing it with the leaf's first unit
    /// if that is a low one. The main loop runs while two units remain, so that it never splits a pair. The tail deals
    /// with a single remaining unit: a high surrogate becomes pending unless the leaf is the last, and any other goes
    /// to `step`.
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
        // Tail. After the main loop more than one unit is left only if `keep` ended it.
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

    /// Emits the backward walk over `leaf`, a leaf of width u16: the mirror image of `leafFwd16`. A pending unit is a
    /// low surrogate, which a high one at the end of this leaf completes, and `isFirst` is whether this leaf holds the
    /// String's first units.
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

    /// Emits a test of the width of `f`, a flat String or the Empty constant, with `body` in both branches, and returns
    /// the one value that `body` returns. `body` is called twice, with the cursor type of a u16 and of a u8 String.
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

    /// Emits a call of the callback on `args` and returns its result, of type `resultType`: a direct call of `callee`
    /// if there is one, and otherwise an application of the closure.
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
// List templates
//===----------------------------------------------------------------------===//

/// The list template ops, as indices into `kListKindNames` and the pass's counters. `kLMapN` stands for `map2` to
/// `map5`, and `kLCount` is the number of the others.
enum ListKind : int { kLMap = 0, kLMapN, kLIndexedMap, kLFilter, kLFilterMap, kLFoldl, kLFoldr, kLLength,
                      kLReverse, kLAppend, kLConcat, kLTake, kLDrop, kLAny, kLAll, kLSortWith, kLCount };
/// The names the report prints for the values of `ListKind`, in their order, without `kLCount`.
const char *const kListKindNames[] = {"list.map", "list.mapN", "list.indexed_map", "list.filter", "list.filter_map",
                                      "list.foldl", "list.foldr", "list.length", "list.reverse", "list.append",
                                      "list.concat", "list.take", "list.drop", "list.any", "list.all", "list.sort_with"};

/// The most elements in one backing that a template makes. With its 16 bytes of header and 8 for each element such a
/// backing is 4,096 bytes, the largest object that native code allocates inline.
constexpr int64_t kSegment = 510;

/// The expansion of one list template op.
///
/// It is made from the op, builds the replacement code just before it with one of the functions under "the templates",
/// and then replaces the op with `replaceWith`. For an op with a callback, `setCallback` comes first. The object refers
/// to the op, which must not be erased before `replaceWith`. After that the object must not be used.
///
/// A list is a chain of nodes ending in Nil. A node is a cons cell, which holds one element, or a chunk, which stands
/// for a run of consecutive elements in a backing, an array that several chunks may share. The templates read lists
/// that mix the two. Those that visit elements in order from the front do so by a position (`Pos`), which goes from
/// element to element inside a run without making a new node. `length`, `drop` and the first pass of `foldr` go from
/// node to node instead.
///
/// Most new lists are built front to back in segments. The exceptions include `build` when it makes fewer than four
/// elements, and `filterBuild` when its input has fewer than four, which use no backing. For each segment the code
/// counts how many elements are left, up to `kSegment`, allocates a backing for that many, fills it, and puts it at the
/// front of a temporary list. `link` then goes through the temporary list, newest backing first, and puts a node or
/// nodes for each backing in front of what it has linked so far. The nodes are chunks, or cons cells when fewer than
/// `Elm::LIST_CHUNK_MIN_ELEMS` elements are built or copied, not counting those of a shared tail, or when `consOut` is
/// set.
class ListTemplateExpander {
public:
    /// Creates the expansion of `op`, a list template op, which must not be null. Adds nothing to the IR.
    ListTemplateExpander(Operation *op) : op(op), b(op), loc(op->getLoc()), ctx(op->getContext()) {}

    /// Whether `foldr` treats a list of fewer than four elements apart, without allocating.
    bool shortFoldr = false;

    /// Reads the callback, the captures and the slot kinds of `o`, which must be the op given to the constructor and
    /// have a callback. The templates that call the callback need it.
    template <typename OpT> void setCallback(OpT o) {
        callback = o.getCallback();
        callee = o.getCalleeAttr();
        for (Value v : o.getCaptures())
            captures.push_back(v);
        for (int64_t k : o.getInKinds())
            inKinds.push_back(k);
        resultKind = o.getResultKind();
    }

    /// Makes every use of the op's result use `result` instead, and erases the op.
    void replaceWith(Value result) {
        op->getResult(0).replaceAllUsesWith(result);
        op->erase();
    }

    /// A place in a list during a walk, as six SSA values that a loop can carry.
    ///
    /// `kind` (`i32`) is what `node` is: 0 Nil, 1 a cons cell, 2 a chunk. `i` and `end` (`i64`) are the index of the
    /// current element and the end of the node's run, and `next` is the node after `node`. In a chunk both indices
    /// count in `backing`. A cons cell is a run of one, from 0 to 1, and has no backing, so `backing` is the cell
    /// itself. At Nil the run is empty, and `backing` and `next` are Nil too. Nothing enforces these rules; `enter` and
    /// `advance` keep them.
    struct Pos {
        Value kind, node, backing, i, end, next;
        /// Returns the six values in the order of the members, which is the order in which loops carry them.
        SmallVector<Value, 6> vals() const { return {kind, node, backing, i, end, next}; }
        /// Returns the position whose values are the first six of `v`, in the order of `vals`.
        static Pos of(ValueRange v) { return {v[0], v[1], v[2], v[3], v[4], v[5]}; }
    };
    /// Returns the types of a position's values, in the order of `Pos::vals`.
    SmallVector<Type, 6> posTypes() { return {i32(), V(), V(), i64(), i64(), V()}; }

    //===--- building blocks ---===//

    /// Returns the type `i64`.
    Type i64() { return b.getI64Type(); }
    /// Returns the type `i32`.
    Type i32() { return b.getI32Type(); }
    /// Returns the type `i1`.
    Type i1() { return b.getI1Type(); }
    /// Returns the type of a heap word, `!eco.value`.
    Type V() { return ValueType::get(ctx); }
    /// Emits the `i64` constant `v`.
    Value c64(OpBuilder &bb, int64_t v) { return arith::ConstantOp::create(bb, loc, bb.getI64IntegerAttr(v)); }
    /// Emits the `i32` constant `v`.
    Value c32(OpBuilder &bb, int32_t v) { return arith::ConstantOp::create(bb, loc, bb.getI32IntegerAttr(v)); }
    /// Emits Nil, the empty list.
    Value nil(OpBuilder &bb) { return eco::ConstantOp::create(bb, loc, V(), eco::ConstantKind::Empty); }
    /// Emits `a == c`, on integers.
    Value eq(OpBuilder &bb, Value a, Value c) { return arith::CmpIOp::create(bb, loc, arith::CmpIPredicate::eq, a, c); }
    /// Emits `a != c`, on integers.
    Value ne(OpBuilder &bb, Value a, Value c) { return arith::CmpIOp::create(bb, loc, arith::CmpIPredicate::ne, a, c); }
    /// Emits `a < c`, signed.
    Value slt(OpBuilder &bb, Value a, Value c) { return arith::CmpIOp::create(bb, loc, arith::CmpIPredicate::slt, a, c); }
    /// Emits `a <= c`, signed.
    Value sle(OpBuilder &bb, Value a, Value c) { return arith::CmpIOp::create(bb, loc, arith::CmpIPredicate::sle, a, c); }
    /// Emits `a >= c`, signed.
    Value sge(OpBuilder &bb, Value a, Value c) { return arith::CmpIOp::create(bb, loc, arith::CmpIPredicate::sge, a, c); }
    /// Emits `a + c`, on integers.
    Value add(OpBuilder &bb, Value a, Value c) { return arith::AddIOp::create(bb, loc, a, c); }
    /// Emits `a - c`, on integers.
    Value sub(OpBuilder &bb, Value a, Value c) { return arith::SubIOp::create(bb, loc, a, c); }
    /// Emits the smaller of `a` and `c`, signed.
    Value minS(OpBuilder &bb, Value a, Value c) { return arith::MinSIOp::create(bb, loc, a, c); }
    /// Emits the bitwise and of `a` and `c`, which for `i1` is the logical one.
    Value andI(OpBuilder &bb, Value a, Value c) { return arith::AndIOp::create(bb, loc, a, c); }
    /// Emits `c ? t : f`. Both values are computed in any case.
    Value sel(OpBuilder &bb, Value c, Value t, Value f) { return arith::SelectOp::create(bb, loc, c, t, f); }
    /// Returns the type of a cursor over a backing whose elements have slot kind `kind`.
    SpanCursorType cursorOf(int64_t kind) { return SpanCursorType::get(ctx, SpanFamily::Chunk, elemOfKind(kind)); }

    /// Emits an `scf.if` on `cond` and returns its results. `t` and `f` emit the two branches, and each returns the
    /// values its branch yields, which must have the same types in both. `types` is not used.
    SmallVector<Value> ifElse(OpBuilder &bb, Value cond, TypeRange types,
                              llvm::function_ref<SmallVector<Value>(OpBuilder &)> t,
                              llvm::function_ref<SmallVector<Value>(OpBuilder &)> f) {
        auto ifOp = scf::IfOp::create(bb, loc, cond,
            [&](OpBuilder &b2, Location) { scf::YieldOp::create(b2, loc, t(b2)); },
            [&](OpBuilder &b2, Location) { scf::YieldOp::create(b2, loc, f(b2)); });
        (void)types;
        return SmallVector<Value>(ifOp.getResults().begin(), ifOp.getResults().end());
    }

    /// Emits the kind of `node`, an `i32`: 0 Nil, 1 a cons cell, 2 a chunk.
    Value nodeKind(OpBuilder &bb, Value node) { return ListNodeKindOp::create(bb, loc, i32(), node); }
    /// Emits a value of the type for slot kind `kind`, for a branch that must yield one that nothing uses.
    Value dummyOf(OpBuilder &bb, int64_t kind) {
        switch (kind) {
        case 1: return c64(bb, 0);
        case 2: return arith::ConstantOp::create(bb, loc, bb.getF64FloatAttr(0.0));
        case 3: return arith::ConstantOp::create(bb, loc, bb.getIntegerAttr(typeOfKind(ctx, 3), 0));
        default: return nil(bb);
        }
    }
    /// Emits the capacity in elements (`i64`) of the finished backing `backing`.
    Value capacity(OpBuilder &bb, Value backing) {
        auto len = SpanLengthOp::create(bb, loc, i64(), SpanFamily::Chunk, backing);
        len.setPublished(true);
        return len;
    }
    /// Emits a read of element `i` (`i64`) of the finished backing `backing`, whose elements have slot kind `kind`.
    Value loadAt(OpBuilder &bb, Value backing, Value i, int64_t kind) {
        auto cur = SpanCursorOp::create(bb, loc, cursorOf(kind), backing);
        cur.setPublished(true);
        return SpanLoadOp::create(bb, loc, typeOfKind(ctx, kind), backing, cur, i);
    }
    /// Emits a cons cell of `head`, of slot kind `kind`, in front of `tail`.
    Value cons(OpBuilder &bb, Value head, int64_t kind, Value tail) {
        auto c = ListConstructOp::create(bb, loc, V(), head, tail);
        c.setHeadUnboxed(kind != 0);
        c.setHeadKind(kind);
        return c;
    }
    /// Emits the node after `node`, which must not be Nil. After a chunk that is the node after its whole run.
    Value nextOf(OpBuilder &bb, Value node) {
        Value k = nodeKind(bb, node);
        return ifElse(bb, eq(bb, k, c32(bb, 2)), {V()},
            [&](OpBuilder &b2) -> SmallVector<Value> { return {ListChunkOp::create(b2, loc, TypeRange{V(), i64(), i64(), V()}, node).getResult(3)}; },
            [&](OpBuilder &b2) -> SmallVector<Value> { return {ListConsTailOp::create(b2, loc, V(), node)}; })[0];
    }

    /// Emits the position at the first element of the list `node`, or at Nil if it is empty.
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
    /// Emits the element at `p`, of slot kind `kind`. `p` must not be at Nil.
    Value elem(OpBuilder &bb, const Pos &p, int64_t kind) {
        return ifElse(bb, eq(bb, p.kind, c32(bb, 2)), {typeOfKind(ctx, kind)},
            [&](OpBuilder &b2) -> SmallVector<Value> { return {loadAt(b2, p.backing, p.i, kind)}; },
            [&](OpBuilder &b2) -> SmallVector<Value> {
                return {ListConsHeadOp::create(b2, loc, typeOfKind(ctx, kind), p.node)};
            })[0];
    }
    /// Emits the position one element after `p`. From Nil it is Nil again.
    Pos advance(OpBuilder &bb, const Pos &p) {
        Value i1v = add(bb, p.i, c64(bb, 1));
        Value stay = andI(bb, eq(bb, p.kind, c32(bb, 2)), slt(bb, i1v, p.end));
        SmallVector<Value> r = ifElse(bb, stay, posTypes(),
            [&](OpBuilder &) -> SmallVector<Value> { return {p.kind, p.node, p.backing, i1v, p.end, p.next}; },
            [&](OpBuilder &b2) -> SmallVector<Value> { return enter(b2, p.next).vals(); });
        return Pos::of(r);
    }
    /// Emits the test whether `p` is at Nil.
    Value atNil(OpBuilder &bb, const Pos &p) { return eq(bb, p.kind, c32(bb, 0)); }


    /// Emits the number of elements from `p` to the end of the list, or `limit` (`i64`) if that is smaller. The loop
    /// takes one step for each node, not for each element.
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

    /// Emits the length of `list` (`i64`). It counts cons cells only up to the first chunk, because a chunk holds the
    /// length of the whole list that starts with it.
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

    /// Whether `link` makes cons cells whatever the length of the result.
    bool consOut = false;
    /// Emits the list of the elements in the backings of `temp`, in front of `tail`, and returns it.
    ///
    /// `temp` is a list of cons cells that hold finished backings, the newest and so last part of the result first.
    /// `total` is the number of elements in all of them and `lastCount` the number in the newest; every other backing
    /// is full. `kind` is the elements' slot kind. If `total` is 0 the result is `tail`.
    ///
    /// `tailLen` is the length of `tail`, or null to have it computed here. Computing it can mean walking many cons
    /// cells, so that is done only on the path that makes chunks, which hold it.
    ///
    /// Cons cells for a total too small for chunks are read from the newest backing alone. It is then the only one,
    /// because a second is begun only after a full one of `kSegment` elements.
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

    /// Emits the same list as `link`, made of cons cells. The parameters are as for `link`.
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

    /// Emits the making of one element. It takes the current position in each input and the extra carried values, and
    /// returns the element, and then the values of the positions after it followed by the next extra values.
    ///
    /// `build` calls it several times, each time in another block, so it must emit all that it needs at the builder it
    /// is given. It does not own the callable, which must live until `build` returns.
    using Produce = llvm::function_ref<std::pair<Value, SmallVector<Value>>(OpBuilder &, ArrayRef<Pos>, ValueRange)>;
    /// Emits the building of a list with one element for each step along the inputs `ins`, in front of `tail`, and
    /// returns it. It ends with the shortest input, or after `limit` elements if `limit` is not null.
    ///
    /// `produce` makes the elements, which have slot kind `outKind`. `extras` are the initial values of what it carries
    /// besides the positions. `tailLen` is as for `link`.
    ///
    /// If fewer than four elements are made, not counting those of `tail`, there is no backing: the elements are held
    /// in SSA values and then put in cons cells. `buildLong` makes a longer run. The code writes the four as a literal,
    /// which equals `Elm::LIST_CHUNK_MIN_ELEMS`.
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

    /// Emits the general form of `build`, in segments, for a result of any length. The parameters are as for `build`.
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
        size_t base = n * 6; // where temp, total and lastCount are, with the extras after them
        inits.append({nil(bb), c64(bb, 0), c64(bb, 0)});
        types.append({V(), i64(), i64()});
        inits.append(extras.begin(), extras.end());
        for (Value e : extras) types.push_back(e.getType());
        SmallVector<Type> condTypes(types);
        condTypes.push_back(i64()); // the next segment's size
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

    /// Emits the value that an element puts in a result, at the builder it is given.
    using ValueFn = std::function<Value(OpBuilder &)>;
    /// Emits the test of the element at a position. It returns an `i1`, whether the element is kept, and a `ValueFn`
    /// for what goes in the result, whose code is placed where it runs only if the element is kept.
    ///
    /// `filterBuild` calls it several times, each time in another block. It does not own the callable, which must live
    /// until `filterBuild` returns.
    using Keep = llvm::function_ref<std::pair<Value, ValueFn>(OpBuilder &, const Pos &)>;
    /// Emits the building of a list from the elements at and after `in` that `keep` accepts, in order, and returns it.
    /// The values in it have slot kind `outKind`.
    ///
    /// An input of fewer than four elements is handled without a backing: the values are held in SSA values and then
    /// put in cons cells. `filterBuildLong` handles a longer one. The four is a literal here, as in `build`.
    Value filterBuild(OpBuilder &bb, const Pos &in, int64_t outKind, Keep keep) {
        Value c0 = countAhead(bb, in, c64(bb, 4));
        return ifElse(bb, slt(bb, c0, c64(bb, 4)), {V()},
            [&](OpBuilder &b2) -> SmallVector<Value> {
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

    /// Emits the general form of `filterBuild`, in segments, for an input of any length. The parameters are as for
    /// `filterBuild`.
    ///
    /// A backing has room for all the input that is left, up to `kSegment`, and is filled until it is full or the input
    /// ends. So only the last can stay partly empty, which a list allows only of its last chunk. A backing in which
    /// nothing was kept is dropped.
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

    /// Emits a call of the callback on `args` and returns its result, of type `resultType`: a direct call of `callee`
    /// if there is one, and otherwise an application of the closure.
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

    /// Emits the expansion of `map` and `map2` to `map5`, and of `indexedMap` when `indexed`, and returns the new list.
    /// The callback gets one element of each of `lists`, after the index if `indexed`. The result ends with the
    /// shortest list.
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

    /// Emits the expansion of `all` on `list` if `isAll`, and otherwise of `any`, and returns the answer as a boxed
    /// Bool. The elements are tested first to last, up to the first that decides the answer. On an empty list `any` is
    /// False and `all` is True.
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

    /// The length of the runs that `sortWith` sorts by insertion before it merges them.
    static constexpr int64_t kSortRun = 16;
    /// Emits the expansion of `sortWith` on `list` and returns the sorted list, or `list` itself if it has fewer than
    /// two elements.
    ///
    /// The elements are copied into an array, and an array of their indices is sorted by a merge sort that works from
    /// short runs to long ones. The result is then built from the elements in the order of the sorted indices.
    ///
    /// The comparator is always called with the element that is earlier in `list` first, and its answer is tested only
    /// for GT. GT puts the later element ahead. LT and EQ are treated alike and keep the two in order. So elements that
    /// count as equal keep their order if the comparator answers EQ or LT for them, but not if it answers GT. For
    /// example, `\a b -> if a.k < b.k then LT else GT` never answers EQ. It answers GT for elements with equal keys,
    /// and they come out in reverse order.
    ///
    /// The elements and indices are in arrays because a backing that a template makes holds at most `kSegment`
    /// elements. The arrays stay builders and are never finished, since nothing outside the sort sees them. The reads
    /// are not marked `published`, because that is only for an object that is not a builder and no longer changes.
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
                // Fill: E[i] is the i-th element and I[i] is i.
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
                // Emits the test whether the comparator says GT, which has tag 2, for E[xa] and E[xb].
                auto gtE = [&](OpBuilder &b3, Value xa, Value xb) -> Value {
                    Value x = SpanLoadOp::create(b3, loc, et, E, ec, xa);
                    Value y = SpanLoadOp::create(b3, loc, et, E, ec, xb);
                    Value ord = call(b3, ValueRange{x, y}, V());
                    return eq(b3, GetTagOp::create(b3, loc, i32(), ord), c32(b3, 2));
                };
                auto falseV = [&](OpBuilder &b3) { return arith::ConstantOp::create(b3, loc, b3.getBoolAttr(false)); };
                // Sort each run of kSortRun indices by insertion.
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
                // Merge runs of `width` from src into runs of twice that in dst, then swap the two arrays.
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
                // The input is walked again only to count the elements; `ex[0]` is the place in the sorted order.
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

    /// Emits the expansion of `filter` on `list` and returns the new list.
    Value filter(Value list) {
        return filterBuild(b, enter(b, list), inKinds[0], [&](OpBuilder &bb, const Pos &p) -> std::pair<Value, ValueFn> {
            Value x = elem(bb, p, inKinds[0]);
            Value r = call(bb, ValueRange{x}, V());
            return {UnboxOp::create(bb, loc, i1(), r), [x](OpBuilder &) { return x; }};
        });
    }

    /// Clones the body of the one-block region `r` at `bb`, with its argument replaced by `arg`, and returns the value
    /// that it yields. `r` itself is not changed.
    Value inlineRegion(OpBuilder &bb, Region &r, Value arg) {
        Block &blk = r.front();
        IRMapping map;
        map.map(blk.getArgument(0), arg);
        for (Operation &o : blk.without_terminator())
            bb.clone(o, map);
        return map.lookupOrDefault(cast<ListUnwrapYieldOp>(blk.getTerminator()).getValue());
    }

    /// Emits the expansion of `filterMap` and returns the new list. How a `Maybe` is represented is known only to the
    /// front end, so the op has a region that tests the callback's result for `Just` and one that takes the value out
    /// of it. The second is placed where it runs only for a `Just`.
    Value filterMap(ListFilterMapOp fm) {
        return filterBuild(b, enter(b, fm.getList()), resultKind, [&](OpBuilder &bb, const Pos &p) -> std::pair<Value, ValueFn> {
            Value x = elem(bb, p, inKinds[0]);
            Value r = call(bb, ValueRange{x}, V());
            Value k = inlineRegion(bb, fm.getIsJust(), r);
            return {k, [this, &fm, r](OpBuilder &b4) { return inlineRegion(b4, fm.getPayload(), r); }};
        });
    }

    /// Emits the expansion of `foldl` on `list`, starting from `acc0`, and returns the final accumulator.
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

    /// Emits the expansion of `foldr` on `list`, starting from `acc0`, and returns the final accumulator. The callback
    /// runs on the last element first.
    ///
    /// A list can only be followed forward, so a first pass records its nodes, up to `kSegment` in a backing, with the
    /// newest backing at the front of a temporary list. The second pass goes through the nodes backward and reads the
    /// run of each chunk from its end.
    Value foldr(Value acc0, Value list) {
        if (!shortFoldr) return foldrLong(b, acc0, list);
        // Fewer than four elements are held in SSA values, as `build` does it.
        Type at = acc0.getType();
        Pos p0 = enter(b, list);
        Value n = countAhead(b, p0, c64(b, 4));
        return ifElse(b, slt(b, n, c64(b, 4)), {at},
            [&](OpBuilder &b2) -> SmallVector<Value> {
                Pos p = p0;
                SmallVector<Value, 3> xs, have;
                for (int j = 0; j < 3; ++j) {
                    have.push_back(slt(b2, c64(b2, j), n));
                    SmallVector<Value> r = ifElse(b2, have[j], {},
                        [&](OpBuilder &b3) -> SmallVector<Value> {
                            SmallVector<Value> y{elem(b3, p, inKinds[0])};
                            auto q = advance(b3, p).vals();
                            y.append(q.begin(), q.end());
                            return y;
                        },
                        [&](OpBuilder &b3) -> SmallVector<Value> {
                            SmallVector<Value> y{dummyOf(b3, inKinds[0])};
                            auto q = p.vals();
                            y.append(q.begin(), q.end());
                            return y;
                        });
                    xs.push_back(r[0]);
                    p = Pos::of(ValueRange(r).slice(1, 6));
                }
                Value acc = acc0;
                for (int j = 2; j >= 0; --j) {
                    Value cur = acc;
                    acc = ifElse(b2, have[j], {at},
                        [&](OpBuilder &b3) -> SmallVector<Value> { return {call(b3, ValueRange{xs[j], cur}, at)}; },
                        [&](OpBuilder &) -> SmallVector<Value> { return {cur}; })[0];
                }
                return {acc};
            },
            [&](OpBuilder &b2) -> SmallVector<Value> { return {foldrLong(b2, acc0, list)}; })[0];
    }

    /// The general form of `foldr`, for a list of any length.
    Value foldrLong(OpBuilder &b, Value acc0, Value list) {
        Type at = acc0.getType();
        // Record the nodes.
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
        // Fold over them, last to first.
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

    /// Emits the expansion of `length` on `list` and returns the length, an `i64`.
    Value length(Value list) { return lengthOf(b, list); }

    /// Emits the expansion of `reverse` on `list`, whose elements have slot kind `kind`, and returns the new list.
    ///
    /// Each segment of the input is written back to front into a backing of its own, and becomes a chunk in front of
    /// those made before it. A list of fewer than `Elm::LIST_CHUNK_MIN_ELEMS` elements becomes cons cells instead.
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

    /// Emits a copy of `xs`, or of its first `limit` elements if `limit` is not null, in front of `tail`, and returns
    /// it. `kind` is the elements' slot kind, and `tailLen` is as for `link`.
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

    /// Emits the expansion of `xs ++ ys` and returns the list, whose elements have slot kind `kind`. It is `ys` itself
    /// if `xs` is empty, `xs` itself if `ys` is, and otherwise a copy of `xs` in front of `ys`.
    Value appendOf(OpBuilder &bb, Value xs, Value ys, int64_t kind) {
        return ifElse(bb, eq(bb, nodeKind(bb, xs), c32(bb, 0)), {V()},
            [&](OpBuilder &) -> SmallVector<Value> { return {ys}; },
            [&](OpBuilder &b2) -> SmallVector<Value> {
                return {ifElse(b2, eq(b2, nodeKind(b2, ys), c32(b2, 0)), {V()},
                    [&](OpBuilder &) -> SmallVector<Value> { return {xs}; },
                    // A null length, so that `ys` is walked only if `link` needs it.
                    [&](OpBuilder &b3) -> SmallVector<Value> { return {copyOnto(b3, xs, kind, ys, Value())}; })[0]};
            })[0];
    }

    /// Emits the expansion of `concat` on `lists`, a list of lists whose elements have slot kind `kind`, and returns
    /// the new list. The last inner list that is not empty is shared as the end of the result.
    ///
    /// The segments run across the borders between the inner lists, so that many short lists still give full backings.
    Value concat(Value lists, int64_t kind) {
        // Pass 1: find the last inner list that is not empty, and count the elements before it.
        Pos q0 = enter(b, lists);
        SmallVector<Value> qi = q0.vals();
        qi.append({nil(b), c64(b, 0), c64(b, 0)}); // last, the elements before it, all elements so far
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
        // Pass 2: copy the first `before` elements, in front of `last`.
        Pos out0 = enter(b, lists);
        Value firstInner = ifElse(b, atNil(b, out0), {V()},
            [&](OpBuilder &bb) -> SmallVector<Value> { return {nil(bb)}; },
            [&](OpBuilder &bb) -> SmallVector<Value> { return {elem(bb, out0, 0)}; })[0];
        SmallVector<Value> inits = out0.vals();               // the position in the outer list
        auto in0 = enter(b, firstInner).vals();
        inits.append(in0.begin(), in0.end());                  // the position in the inner list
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
                                // This inner list is used up. There is another, as elements are still to be copied.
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

    /// Emits the expansion of `take` on `list`, whose elements have slot kind `kind`, and returns the list of its first
    /// `n` elements. It is Nil if `n` is 0 or less, and `list` itself if `n` is at least its length.
    Value take(Value n, Value list, int64_t kind) {
        return ifElse(b, sle(b, n, c64(b, 0)), {V()},
            [&](OpBuilder &bb) -> SmallVector<Value> { return {nil(bb)}; },
            [&](OpBuilder &bb) -> SmallVector<Value> {
                return {ifElse(bb, sge(bb, n, lengthOf(bb, list)), {V()},
                    [&](OpBuilder &) -> SmallVector<Value> { return {list}; },
                    [&](OpBuilder &b2) -> SmallVector<Value> { return {copyOnto(b2, list, kind, nil(b2), c64(b2, 0), n)}; })[0]};
            })[0];
    }

    /// Emits the expansion of `drop` on `list`, whose elements have slot kind `kind`, and returns the list without its
    /// first `n` elements. It is `list` itself if `n` is 0 or less, and Nil if `n` is at least its length. No element
    /// is copied.
    ///
    /// The loop goes from node to node. If the result starts inside a chunk's run, a new chunk over the same backing is
    /// made for it.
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
        // The new chunk if one was made, and otherwise the node the walk stopped at.
        return sel(b, w.getResult(3), w.getResult(2), w.getResult(0));
    }

    /// Emits the test `v > 0`, signed, on an `i64`.
    Value sgtZero(OpBuilder &bb, Value v) { return arith::CmpIOp::create(bb, loc, arith::CmpIPredicate::sgt, v, c64(bb, 0)); }

    /// The op being expanded, never null. It belongs to the module and is erased by `replaceWith`.
    Operation *op;
    /// Inserts just before `op`. The functions that take a builder insert where that one stands.
    OpBuilder b;
    Location loc;
    MLIRContext *ctx;               ///< The context of `op`, which outlives this object.
    Value callback;                  ///< The closure. This and the members below are set by `setCallback`.
    FlatSymbolRefAttr callee;        ///< The function the closure must be, or null if it is not known.
    SmallVector<Value, 4> captures;  ///< The leading arguments of a direct call of `callee`.
    /// The slot kinds of the elements the callback takes: one for each input, or two for the comparator of `sortWith`.
    SmallVector<int64_t, 5> inKinds;
    int64_t resultKind = 0;          ///< The slot kind of the callback's result.
};

/// The pass that expands the template ops of a module, first those on Strings, then lists, then arrays.
///
/// It works on the whole module, on one thread, because it adds functions and declarations to it.
struct EcoSpanTemplatePass
    : public PassWrapper<EcoSpanTemplatePass, OperationPass<ModuleOp>> {
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(EcoSpanTemplatePass)

    const bool shortFoldr;
    explicit EcoSpanTemplatePass(bool shortFoldr) : shortFoldr(shortFoldr) {}
    EcoSpanTemplatePass(const EcoSpanTemplatePass &other) : PassWrapper(other), shortFoldr(other.shortFoldr) {}

    StringRef getArgument() const override { return "eco-span-template"; }
    StringRef getDescription() const override {
        return "Expand the JsArray and String callback ops (eco.array.map, eco.string.map, ...) into span loops";
    }

    /// Expands every String template op in the module, and prints their counts if the report is asked for. An
    /// `eco.string.reverse` has no `callee`, so it is counted as generic.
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
    /// Replaces the `eco.list.append` ops that have a `kind` by calls of a private function for that kind, so that the
    /// many `++` in a program share one copy of the large expansion. The function is named `__eco_list_append_k<kind>`,
    /// and is made if the module does not have it. Its body is an append, which `expandLists` then expands.
    ///
    /// An append is left in place if its function consists of it and one more op, and its operands are parameters of
    /// that function. Such a function is already no more than the append, as the new ones are.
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
                std::string name = kListAppendHelper + std::to_string(k);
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

    /// Expands every list template op in the module, and prints their counts if the report is asked for. An op without
    /// a callback has no `callee`, so it is counted as generic. An `eco.list.append` without a `kind` is left for
    /// EcoToLLVM, which lowers it to a call into the runtime.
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
        // The map and filter ops make cons cells, unless the variable starts with 1. Taking the tail of a list inside a
        // chunk's run allocates a new chunk, so Elm code that walks a chunked list can pay for that at every element.
        const char *chunksEnv = ::getenv("ECO_LIST_TEMPLATE_CHUNKS");
        bool consMaps = !(chunksEnv && chunksEnv[0] == '1');
        for (Operation *op : ops) {
            ListTemplateExpander e(op);
            e.shortFoldr = shortFoldr;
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
        // Collected first, because an expansion erases its op.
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

std::unique_ptr<Pass> createEcoSpanTemplatePass(bool shortFoldr) {
    return std::make_unique<EcoSpanTemplatePass>(shortFoldr);
}

} // namespace eco
