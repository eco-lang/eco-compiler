//===- EcoToJvmSpan.cpp - lowering of the ops that encode Bytes ----------===//
//
// This file finds the span that each cursor of a function moves in, and lowers
// the ops that encode Bytes: those that measure, allocate, write and copy.
//
// A span is a run of elements in a heap object, here the bytes of a Bytes value,
// and a cursor is a position in one. On the JVM a cursor is an int, counted from
// the start of its span. An int does not say which array it is a position in, and
// some ops, such as `eco.string.utf8_encode`, are given a cursor and no buffer. So
// before the body is lowered, `analyseCursors` traces every cursor to its root, the
// op that made the first cursor of the span:
//
//   * `eco.span.alloc` makes a new buffer, which is then written;
//   * `eco.span.cursor` starts to read a Bytes value that already exists. Such a
//     span is called published, and a write to it is an error.
//
// The cursors that come from one root form a cursor class. The classes are found
// with a union-find: two cursors are put in one set if an op makes one from the
// other, or if control flow passes one on as the other. A set with no root, or with
// two, is an error, because the lowering would have to guess the array.
//
// The root's lowering stores the span's `byte[]` in a variable of the method, and
// the later ops of the class use that variable instead of reading the array from
// the Bytes value again. A published span can start inside its array, because a
// Bytes value may be a slice that shares the array of another. Its root therefore
// has a second variable, the index where the span starts. A new buffer starts at
// index 0 and needs none.
//
// A cursor counts from the start of its span and holds no address, so it stays
// correct if a garbage collection moves the array.
//
// The ops that decode Bytes, such as `eco.span.read`, are not lowered here or
// elsewhere in the JVM back end, which reports them as unsupported. For a jar,
// `eco make` turns the compiler's setting `bytesFusion.decode` off, and a call of
// `Bytes.Decode.decode` then stays a kernel call.
//
//===----------------------------------------------------------------------===//

#include "EcoToJvmFunction.h"

#include "../dialect/EcoDialect.h"
#include "../dialect/EcoOps.h"

#include "mlir/Dialect/Func/IR/FuncOps.h"
#include "mlir/IR/Block.h"
#include "mlir/IR/Region.h"

#include <algorithm>
#include <map>

namespace eco::jvm {

namespace {

/// The internal name of the runtime class with the helper functions for spans of bytes.
constexpr const char *SpanBytes = "eco/kernel/elm/bytes/SpanBytes";
/// The internal name of the runtime class of the non-empty Bytes values. The empty one is the shared object `Empty`.
constexpr const char *ElmBytes = "eco/kernel/elm/bytes/ElmBytes";
/// The internal name of the runtime class that measures and writes Strings as UTF-8.
constexpr const char *Utf8 = "eco/kernel/elm/bytes/Utf8";
/// The internal name of the runtime class that writes the bytes an elm/bytes `Encoder` value describes.
constexpr const char *Encoder = "eco/kernel/elm/bytes/Encoder";

/// Returns whether `v` is a span cursor, of any family and element. A null `v` is not one.
bool isCursor(mlir::Value v) { return v && llvm::isa<::eco::SpanCursorType>(v.getType()); }

/// Returns whether `t` is the cursor type of the family `bytes` with elements `u8`, the only one that is lowered.
///
/// `ssaKind` makes the same test to give such a cursor its kind, and the two must agree.
bool familyLowered(::eco::SpanCursorType t) {
    return t.getFamily() == ::eco::SpanFamily::Bytes && t.getElem() == ::eco::SpanElem::U8;
}

/// A partition of cursors into sets that move in the same span, each with the root op of that span once it is known.
///
/// It is a union-find. Each cursor has a number, and each set is known by the number of one member, its representative.
/// The cursors and roots belong to the function being converted, which must not change while this is in use.
struct CursorClasses {
    llvm::DenseMap<mlir::Value, unsigned> id; ///< From a cursor to its number. Numbers count up from 0.
    std::vector<unsigned> parent;            ///< From a number to another of its set. A representative has its own.
    std::vector<mlir::Operation *> root;     ///< The set's root, or null if none is known. Valid at a representative.
    std::string error;                       ///< The message for the first set found to have two roots, or empty.

    /// Returns the number of `v`, which gets a set of its own if it is new.
    unsigned of(mlir::Value v) {
        auto [it, added] = id.try_emplace(v, static_cast<unsigned>(parent.size()));
        if (added) {
            parent.push_back(it->second);
            root.push_back(nullptr);
        }
        return it->second;
    }
    /// Returns the representative of the set that the number `x` is in. Shortens the path to it on the way.
    unsigned find(unsigned x) {
        while (parent[x] != x) {
            parent[x] = parent[parent[x]];
            x = parent[x];
        }
        return x;
    }
    /// Joins the sets of `a` and `b`. Does nothing unless both are cursors, so a caller can pass any pair of values.
    /// Two sets with different roots are joined all the same. Only the first such conflict is recorded in `error`.
    void unite(mlir::Value a, mlir::Value b) {
        if (!isCursor(a) || !isCursor(b)) {
            return;
        }
        unsigned x = find(of(a)), y = find(of(b));
        if (x == y) {
            return;
        }
        if (root[x] && root[y] && root[x] != root[y] && error.empty()) {
            error = "a cursor class reaches two spans (two eco.span.alloc/eco.span.cursor roots)";
        }
        if (!root[x]) {
            root[x] = root[y];
        }
        parent[y] = x;
    }
    /// Makes `op` the root of the set of `v`. If the set has another root already, that is replaced, and the conflict
    /// is recorded in `error` if it is the first.
    void setRoot(mlir::Value v, mlir::Operation *op) {
        unsigned x = find(of(v));
        if (root[x] && root[x] != op && error.empty()) {
            error = "a cursor class reaches two spans (two eco.span.alloc/eco.span.cursor roots)";
        }
        root[x] = op;
    }
};

/// Returns the terminator of the only block of `r`, or null if `r` does not have exactly one block or the block does
/// not end in a terminator. The op belongs to the block.
mlir::Operation *terminatorOf(mlir::Region &r) {
    if (r.empty() || !r.hasOneBlock() || r.front().empty()) {
        return nullptr;
    }
    mlir::Operation &t = r.front().back();
    return t.hasTrait<mlir::OpTrait::IsTerminator>() ? &t : nullptr;
}

/// Unites each result of `op`, an `scf.if` or `eco.case`, with the values that its regions yield for it. A region
/// that is not one block ending in `scf.yield` or `eco.yield` gives the results nothing.
void uniteYields(CursorClasses &uf, mlir::Operation *op) {
    for (mlir::Region &r : op->getRegions()) {
        mlir::Operation *t = terminatorOf(r);
        if (!t) {
            continue;
        }
        llvm::StringRef tn = t->getName().getStringRef();
        if (tn != "scf.yield" && tn != "eco.yield") {
            continue;
        }
        for (auto [res, v] : llvm::zip(op->getResults(), t->getOperands())) {
            uf.unite(res, v);
        }
    }
}

} // namespace

bool FunctionConverter::analyseCursors() {
    span_roots.clear();
    cursor_class.clear();
    CursorClasses uf;
    bool any = false;
    std::map<int64_t, mlir::Block *> joinpoint_bodies; // By id. Ids are taken to be unique in the function.
    fn.op->walk([&](mlir::Operation *op) {
        if (op->getName().getStringRef() == "eco.joinpoint" && op->getNumRegions() >= 1 &&
            op->getRegion(0).hasOneBlock()) {
            if (auto id = op->getAttrOfType<mlir::IntegerAttr>("id")) {
                joinpoint_bodies[id.getInt()] = &op->getRegion(0).front();
            }
        }
    });
    fn.op->walk([&](mlir::Operation *op) {
        for (mlir::Value r : op->getResults()) {
            if (isCursor(r)) {
                uf.of(r);
                any = true;
            }
        }
        for (mlir::Region &reg : op->getRegions()) {
            for (mlir::Block &b : reg) {
                for (mlir::Value a : b.getArguments()) {
                    if (isCursor(a)) {
                        uf.of(a);
                        any = true;
                    }
                }
            }
        }
        llvm::StringRef n = op->getName().getStringRef();
        if (auto a = llvm::dyn_cast<::eco::SpanAllocOp>(op)) {
            uf.setRoot(a.getCursor(), op);
        } else if (auto c = llvm::dyn_cast<::eco::SpanCursorOp>(op)) {
            uf.setRoot(c.getCursor(), op);
        } else if (auto cp = llvm::dyn_cast<::eco::SpanCopyOp>(op)) {
            uf.unite(cp.getDstResult(), cp.getDstCursor());
            uf.unite(cp.getSrcResult(), cp.getSrcCursor());
        } else if (n == "scf.while" && op->getNumRegions() == 2) {
            // The after region's arguments and the loop's results both receive what the condition passes on, so
            // they are united with each other.
            mlir::Region &before = op->getRegion(0), &after = op->getRegion(1);
            if (before.hasOneBlock() && after.hasOneBlock()) {
                for (auto [v, a] : llvm::zip(op->getOperands(), before.front().getArguments())) {
                    uf.unite(v, a);
                }
                if (mlir::Operation *cond = terminatorOf(before)) {
                    if (cond->getNumOperands() >= 1) {
                        for (auto [v, a] : llvm::zip(cond->getOperands().drop_front(), after.front().getArguments())) {
                            uf.unite(v, a);
                        }
                    }
                }
                for (auto [r, a] : llvm::zip(op->getResults(), after.front().getArguments())) {
                    uf.unite(r, a);
                }
                if (mlir::Operation *y = terminatorOf(after)) {
                    for (auto [v, a] : llvm::zip(y->getOperands(), before.front().getArguments())) {
                        uf.unite(v, a);
                    }
                }
            }
        } else if (n == "scf.for" && op->getNumRegions() == 1 && op->getRegion(0).hasOneBlock()) {
            mlir::Block &body = op->getRegion(0).front();
            // The first three operands are the bounds and the step, and the first argument is the induction variable.
            if (op->getNumOperands() >= 3 && body.getNumArguments() >= 1) {
                for (auto [v, a] : llvm::zip(op->getOperands().drop_front(3), body.getArguments().drop_front())) {
                    uf.unite(v, a);
                }
                for (auto [r, a] : llvm::zip(op->getResults(), body.getArguments().drop_front())) {
                    uf.unite(r, a);
                }
                if (mlir::Operation *y = terminatorOf(op->getRegion(0))) {
                    for (auto [v, a] : llvm::zip(y->getOperands(), body.getArguments().drop_front())) {
                        uf.unite(v, a);
                    }
                }
            }
        } else if (n == "scf.if" || n == "eco.case") {
            uniteYields(uf, op);
        } else if (n == "eco.jump") {
            auto target = op->getAttrOfType<mlir::IntegerAttr>("target");
            auto it = target ? joinpoint_bodies.find(target.getInt()) : joinpoint_bodies.end();
            if (it != joinpoint_bodies.end()) {
                for (auto [v, a] : llvm::zip(op->getOperands(), it->second->getArguments())) {
                    uf.unite(v, a);
                }
            }
        } else if (op->getNumRegions() == 0) {
            // An op with one cursor operand is taken to advance it, so its cursor results are in the same span. With
            // several cursor operands it is not known which one a result continues, so nothing is united here. Such a
            // result has no root, which is an error below, unless another op puts it in a set that has one.
            // `eco.span.copy` has two and is dealt with above.
            mlir::Value in;
            unsigned ins = 0;
            for (mlir::Value v : op->getOperands()) {
                if (isCursor(v)) {
                    in = v;
                    ++ins;
                }
            }
            if (ins == 1) {
                for (mlir::Value r : op->getResults()) {
                    uf.unite(r, in);
                }
            }
        }
    });
    if (!any) {
        return true;
    }
    if (!uf.error.empty()) {
        return fail(mlir::func::FuncOp(fn.op).getOperation(), uf.error);
    }
    // The cursors are visited by number, which is the order in which the walk met them. The order of `uf.id` depends
    // on addresses, so using it could make the first error and the order of `span_roots` differ between runs.
    llvm::DenseMap<mlir::Operation *, unsigned> root_index;
    std::vector<std::pair<mlir::Value, unsigned>> ordered(uf.id.begin(), uf.id.end());
    std::sort(ordered.begin(), ordered.end(), [](auto &a, auto &b) { return a.second < b.second; });
    for (auto &[v, x] : ordered) {
        mlir::Operation *r = uf.root[uf.find(x)];
        mlir::Operation *where = v.getDefiningOp();
        if (!where) {
            where = v.getParentBlock() ? v.getParentBlock()->getParentOp() : mlir::func::FuncOp(fn.op).getOperation();
        }
        if (!r) {
            return fail(where, "a span cursor of type " + typeStr(v.getType()) +
                                   " whose span is unknown: no eco.span.alloc or eco.span.cursor reaches it (the JVM "
                                   "lowering resolves every cursor to its root, JVM_SPAN_001)");
        }
        auto t = llvm::cast<::eco::SpanCursorType>(v.getType());
        if (!familyLowered(t)) {
            return fail(where, "span cursors of type " + typeStr(v.getType()) +
                                   " are not lowered by the JVM backend (only the bytes family, u8; JVM profile: "
                                   "spanIntrinsics=false)");
        }
        auto [it, added] = root_index.try_emplace(r, static_cast<unsigned>(span_roots.size()));
        if (added) {
            SpanRoot sr;
            sr.op = r;
            sr.built = llvm::isa<::eco::SpanAllocOp>(r);
            sr.has_base = !sr.built;
            span_roots.push_back(sr);
        }
        cursor_class[v] = it->second;
    }
    return true;
}

FunctionConverter::SpanRoot *FunctionConverter::spanRootOf(mlir::Value cursor, mlir::Operation *where) {
    auto it = cursor_class.find(cursor);
    if (it == cursor_class.end()) {
        fail(where, "internal: a span cursor without a cursor class");
        return nullptr;
    }
    SpanRoot &r = span_roots[it->second];
    if (!r.bound) {
        fail(where, "a span cursor used before its eco.span.alloc/eco.span.cursor is lowered");
        return nullptr;
    }
    return &r;
}

void FunctionConverter::pushSpanIndex(mlir::Value cursor, const SpanRoot &root) {
    push(cursor);
    if (root.has_base) {
        cb.load(root.base);
        cb.op(Op::IAdd);
    }
}

bool FunctionConverter::lowerSpanOp(mlir::Operation *op, bool &handled) {
    handled = true;
    // Returns the root that `op` is, given the cursor it makes, and creates the root's variables if they do not exist.
    // Returns null after an error.
    auto bindRoot = [&](mlir::Value cursor) -> SpanRoot * {
        auto it = cursor_class.find(cursor);
        if (it == cursor_class.end()) {
            fail(op, "internal: a span root without a cursor class");
            return nullptr;
        }
        SpanRoot &r = span_roots[it->second];
        if (!r.bound) {
            r.array = cb.newLocal(JType::Ref, "[B");
            if (r.has_base) {
                r.base = cb.newLocal(JType::Int);
            }
            r.bound = true;
        }
        return &r;
    };
    // Returns the root of a cursor that `op` writes through, or null after an error. A published span is an error.
    auto builtRoot = [&](mlir::Value cursor) -> SpanRoot * {
        SpanRoot *r = spanRootOf(cursor, op);
        if (r && !r->built) {
            fail(op, "a write through a cursor over a published span (eco.span.cursor): only an eco.span.alloc "
                     "span is written");
            return nullptr;
        }
        return r;
    };
    // Pushes an i32 or i64 count as an int. Only the low 32 bits of an i64 are kept.
    auto pushCount = [&](mlir::Value count) {
        push(count);
        if (kindOf(count, op) == SsaKind::I64) {
            cb.op(Op::L2I);
        }
    };

    if (auto a = llvm::dyn_cast<::eco::SpanAllocOp>(op)) {
        SpanRoot *r = bindRoot(a.getCursor());
        if (!r) {
            return false;
        }
        // The Bytes value is made before the bytes are written. It shares the array, so it sees the later writes. For
        // size 0, `wrap` returns `Empty`.
        push(a.getSize());
        cb.invokeStatic(SpanBytes, "alloc", "(I)[B");
        cb.store(r->array);
        cb.load(r->array);
        cb.invokeStatic(ElmBytes, "wrap", "([B)Ljava/lang/Object;");
        pop(a.getBuffer());
        cb.iconst(0);
        pop(a.getCursor());
        return true;
    }
    if (auto c = llvm::dyn_cast<::eco::SpanCursorOp>(op)) {
        SpanRoot *r = bindRoot(c.getCursor());
        if (!r) {
            return false;
        }
        push(c.getBuffer());
        cb.invokeStatic(SpanBytes, "arrayOf", "(Ljava/lang/Object;)[B");
        cb.store(r->array);
        push(c.getBuffer());
        cb.invokeStatic(SpanBytes, "offsetOf", "(Ljava/lang/Object;)I");
        cb.store(r->base);
        cb.iconst(0);
        pop(c.getCursor());
        return true;
    }
    if (auto l = llvm::dyn_cast<::eco::SpanLengthOp>(op)) {
        if (l.getFamily() != ::eco::SpanFamily::Bytes) {
            handled = false; // `lowerHeapOp` lowers it for a String and rejects the other families.
            return true;
        }
        push(l.getBuffer());
        cb.invokeStatic(ElmBytes, "width", "(Ljava/lang/Object;)I");
        if (kindOf(l.getLength(), op) == SsaKind::I64) {
            cb.op(Op::I2L);
        }
        pop(l.getLength());
        return true;
    }
    if (auto w = llvm::dyn_cast<::eco::SpanWriteOp>(op)) {
        SpanRoot *r = builtRoot(w.getCursor());
        if (!r) {
            return false;
        }
        if (kindOf(w.getValue(), op) != SsaKind::I64) {
            return fail(op, "a u8 span write of " + typeStr(w.getValue().getType()) + " (an i64 is written)");
        }
        // `putU8` returns the array index after what it wrote. That is also the new cursor, because a span that may be
        // written starts at index 0. The same holds for the other functions called below to write, except `arraycopy`.
        cb.load(r->array);
        pushSpanIndex(w.getCursor(), *r);
        push(w.getValue());
        cb.invokeStatic(SpanBytes, "putU8", "([BIJ)I");
        pop(w.getResult());
        return true;
    }
    if (auto w = llvm::dyn_cast<::eco::SpanWriteScalarOp>(op)) {
        SpanRoot *r = builtRoot(w.getCursor());
        if (!r) {
            return false;
        }
        const char *name = nullptr;
        bool is_float = false;
        switch (w.getScalar()) {
        case ::eco::SpanScalar::U16: name = "U16"; break;
        case ::eco::SpanScalar::I16: name = "I16"; break;
        case ::eco::SpanScalar::U32: name = "U32"; break;
        case ::eco::SpanScalar::I32: name = "I32"; break;
        case ::eco::SpanScalar::F32: name = "F32"; is_float = true; break;
        case ::eco::SpanScalar::F64: name = "F64"; is_float = true; break;
        default:
            return fail(op, "eco.span.write_scalar of a one-byte scalar (eco.span.write writes one byte)");
        }
        std::optional<::eco::SpanEndian> e = w.getEndian();
        if (!e) {
            return fail(op, "eco.span.write_scalar without a byte order");
        }
        SsaKind vk = kindOf(w.getValue(), op);
        if (vk != (is_float ? SsaKind::F64 : SsaKind::I64)) {
            return fail(op, "eco.span.write_scalar of " + typeStr(w.getValue().getType()) + " as " + name);
        }
        cb.load(r->array);
        pushSpanIndex(w.getCursor(), *r);
        push(w.getValue());
        std::string method = std::string("put") + name + (*e == ::eco::SpanEndian::BE ? "BE" : "LE");
        cb.invokeStatic(SpanBytes, method, is_float ? "([BID)I" : "([BIJ)I");
        pop(w.getResult());
        return true;
    }
    if (auto c = llvm::dyn_cast<::eco::SpanCopyOp>(op)) {
        SpanRoot *dst = builtRoot(c.getDstCursor());
        SpanRoot *src = dst ? spanRootOf(c.getSrcCursor(), op) : nullptr;
        if (!dst || !src) {
            return false;
        }
        cb.load(src->array);
        pushSpanIndex(c.getSrcCursor(), *src);
        cb.load(dst->array);
        pushSpanIndex(c.getDstCursor(), *dst);
        pushCount(c.getCount());
        cb.invokeStatic("java/lang/System", "arraycopy", "(Ljava/lang/Object;ILjava/lang/Object;II)V");
        push(c.getDstCursor());
        pushCount(c.getCount());
        cb.op(Op::IAdd);
        pop(c.getDstResult());
        push(c.getSrcCursor());
        pushCount(c.getCount());
        cb.op(Op::IAdd);
        pop(c.getSrcResult());
        return true;
    }
    if (auto f = llvm::dyn_cast<::eco::SpanFinishOp>(op)) {
        // The op marks the point after which nothing writes to the buffer. The Bytes value already exists, so there is
        // nothing to emit, and only the cursor is checked.
        return spanRootOf(f.getCursor(), op) != nullptr;
    }
    if (auto w = llvm::dyn_cast<::eco::StringUtf8WidthOp>(op)) {
        // The op's result is an `i32`, so only the low 32 bits of the width are kept.
        push(w.getString());
        cb.invokeStatic(Utf8, "width", "(Ljava/lang/Object;)J");
        cb.op(Op::L2I);
        pop(w.getWidth());
        return true;
    }
    if (auto e = llvm::dyn_cast<::eco::StringUtf8EncodeOp>(op)) {
        SpanRoot *r = builtRoot(e.getCursor());
        if (!r) {
            return false;
        }
        push(e.getString());
        cb.load(r->array);
        pushSpanIndex(e.getCursor(), *r);
        cb.invokeStatic(Utf8, "encodeInto", "(Ljava/lang/Object;[BI)I");
        pop(e.getResult());
        return true;
    }
    if (auto w = llvm::dyn_cast<::eco::BytesEncoderWidthOp>(op)) {
        push(w.getEncoder());
        cb.invokeStatic(SpanBytes, "encoderWidth", "(Ljava/lang/Object;)I");
        pop(w.getWidth());
        return true;
    }
    if (auto w = llvm::dyn_cast<::eco::BytesEncoderWriteOp>(op)) {
        SpanRoot *r = builtRoot(w.getCursor());
        if (!r) {
            return false;
        }
        push(w.getEncoder());
        cb.load(r->array);
        pushSpanIndex(w.getCursor(), *r);
        cb.invokeStatic(Encoder, "writeAt", "(Ljava/lang/Object;[BI)I");
        pop(w.getResult());
        return true;
    }
    handled = false;
    return true;
}

} // namespace eco::jvm
