//===- EcoToJvmSpan.cpp - span ops on the JVM: cursor classes, the bytes family ===//
//
// JVM phase 6 K1 and K10 (plans/jvm-phase6-01-bytes-fusion.md, JVM_SPAN_001): the lowering of the
// span ops that fused Bytes encoders consist of (compiler/src/Compiler/GenerateMlir/BytesFusion/
// Emit.elm), built as a family layer that later families (the array family, the bytes decode side)
// extend:
//
//   * a cursor (`!eco.span.cursor<family, elem>`) is an int position (JvmTypes.cpp ssaKind). Nothing
//     moves under a JVM reference, so there is none of native's rebase or builder machinery
//     (BFOPS_025, BFOPS_039, SPAN_002);
//   * every cursor value belongs to a cursor class, the cursors derived from one root: an
//     eco.span.alloc (a span being built) or an eco.span.cursor (a published object). analyseCursors
//     finds the classes before the body is lowered, by a union-find over the function's cursor-typed
//     values through the ops that advance a cursor and through the block arguments, results and
//     yields of scf.while, scf.if, scf.for, eco.case and eco.joinpoint/eco.jump. A cursor no root
//     reaches, or a class two roots reach, is an error (JVM_CGEN_003): the lowering never guesses;
//   * each root keeps the span's typed array in a hidden local (and, for an eco.span.cursor, the offset
//     of the object's first element in it), so eco.string.utf8_encode and eco.bytes.encoder_write,
//     which carry only a cursor, find their array, and no write re-reads the buffer object;
//   * reads, writes and copies are array accesses, small static helpers and System.arraycopy.
//
// Lowered now, the bytes family's encoder side (Emit.elm before its decoder part):
//
//   eco.span.alloc         SpanBytes.alloc(n) into the array local; the buffer is ElmBytes.wrap(a)
//                          (Empty for 0 bytes, HEAP_071's JVM twin); the cursor 0
//   eco.span.cursor        SpanBytes.arrayOf(b) / offsetOf(b) into the locals (Empty: an empty array);
//                          the cursor 0
//   eco.span.length        ElmBytes.width(b)
//   eco.span.write         SpanBytes.putU8(a, pos, v)
//   eco.span.write_scalar  SpanBytes.put<U16|I16|U32|I32|F32|F64><LE|BE>(a, pos, v)
//   eco.span.copy          System.arraycopy; both result cursors advance by the count
//   eco.span.finish        nothing (the publication point, SPAN_003)
//   eco.string.utf8_width  (int) Utf8.width(s)
//   eco.string.utf8_encode Utf8.encodeInto(s, a, pos)
//   eco.bytes.encoder_width  SpanBytes.encoderWidth(enc)
//   eco.bytes.encoder_write  Encoder.writeAt(enc, a, pos)
//
// The decoder side (eco.span.require/read/read_scalar/advance/extract, eco.string.utf8_decode) stays
// unlowered: the JVM profile keeps bytesFusion.decode off (K1), and eco-jvmc names that switch.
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

constexpr const char *SpanBytes = "eco/kernel/elm/bytes/SpanBytes";
constexpr const char *ElmBytes = "eco/kernel/elm/bytes/ElmBytes";
constexpr const char *Utf8 = "eco/kernel/elm/bytes/Utf8";
constexpr const char *Encoder = "eco/kernel/elm/bytes/Encoder";

bool isCursor(mlir::Value v) { return v && llvm::isa<::eco::SpanCursorType>(v.getType()); }

// Whether eco-jvmc lowers spans of this family and element (JVM_SPAN_001): the bytes family, u8.
bool familyLowered(::eco::SpanCursorType t) {
    return t.getFamily() == ::eco::SpanFamily::Bytes && t.getElem() == ::eco::SpanElem::U8;
}

// A union-find over values, each set with at most one root op.
struct CursorClasses {
    llvm::DenseMap<mlir::Value, unsigned> id;
    std::vector<unsigned> parent;
    std::vector<mlir::Operation *> root;
    std::string error; // First conflict.

    unsigned of(mlir::Value v) {
        auto [it, added] = id.try_emplace(v, static_cast<unsigned>(parent.size()));
        if (added) {
            parent.push_back(it->second);
            root.push_back(nullptr);
        }
        return it->second;
    }
    unsigned find(unsigned x) {
        while (parent[x] != x) {
            parent[x] = parent[parent[x]];
            x = parent[x];
        }
        return x;
    }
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
    void setRoot(mlir::Value v, mlir::Operation *op) {
        unsigned x = find(of(v));
        if (root[x] && root[x] != op && error.empty()) {
            error = "a cursor class reaches two spans (two eco.span.alloc/eco.span.cursor roots)";
        }
        root[x] = op;
    }
};

// The terminator of a region's single block, or null.
mlir::Operation *terminatorOf(mlir::Region &r) {
    if (r.empty() || !r.hasOneBlock() || r.front().empty()) {
        return nullptr;
    }
    mlir::Operation &t = r.front().back();
    return t.hasTrait<mlir::OpTrait::IsTerminator>() ? &t : nullptr;
}

// Unites a region-holding op's results with its regions' terminator operands (scf.if, eco.case).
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
    std::map<int64_t, mlir::Block *> joinpoint_bodies; // eco.joinpoint id -> body block (CGEN_031: unique)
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
            // An op that advances a cursor: its cursor results continue its one cursor operand (the
            // span ops' AllTypesMatch<cursor, result>, eco.string.utf8_encode/decode,
            // eco.bytes.encoder_write). An op with several cursor operands (other than copy) relates
            // none; its results stay without a root.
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
    // One SpanRoot per root op, in first-seen order of the values (deterministic: the walk order).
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
    // Binds the locals of the root `op` (its class's hidden array, and base).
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
    // The root of a cursor written through: it must be a span being built.
    auto builtRoot = [&](mlir::Value cursor) -> SpanRoot * {
        SpanRoot *r = spanRootOf(cursor, op);
        if (r && !r->built) {
            fail(op, "a write through a cursor over a published span (eco.span.cursor): only an eco.span.alloc "
                     "span is written");
            return nullptr;
        }
        return r;
    };
    // Pushes an i32 or i64 count as an int.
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
            handled = false; // the String family: EcoToJvmHeap.cpp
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
        // The publication point (SPAN_003): nothing is written after it, and it has no JVM code.
        return spanRootOf(f.getCursor(), op) != nullptr;
    }
    if (auto w = llvm::dyn_cast<::eco::StringUtf8WidthOp>(op)) {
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
