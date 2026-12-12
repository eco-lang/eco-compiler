//===- JvmOpsHeap.cpp - Heap objects, boxing, strings, lists, debug ---------===//
//
// D4 (plans/jvm-backend-00-master.md): heap fields are uniformly boxed; a
// construct boxes each primitive operand by its SSA type and a projection
// unboxes to its result type (slot_kinds, unboxed_bitmap and head_kind are not
// read). SSA aggregates (eco.make.*, to_heap, from_heap) are the heap objects
// themselves. Empty is the one singleton for (), {}, [], Nothing and "";
// nullary constructors are NullCons.of(tag); Bool values are Boolean.TRUE /
// FALSE.
//
//===----------------------------------------------------------------------===//

#include "JvmFunction.h"

#include "EcoDialect.h"
#include "EcoOps.h"

#include "mlir/IR/BuiltinAttributes.h"

namespace eco::jvm {

// Splits UTF-8 text into pieces of at most `max` bytes of modified UTF-8, at code-point
// boundaries.
std::vector<std::string> splitUtf8(llvm::StringRef s, size_t max) {
    std::vector<std::string> out;
    std::string cur;
    size_t cur_len = 0;
    size_t i = 0;
    while (i < s.size()) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        size_t len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : 4;
        len = std::min(len, s.size() - i);
        // Modified UTF-8: U+0000 takes 2 bytes, a supplementary character 6.
        size_t mlen = (len == 1 && c == 0) ? 2 : len == 4 ? 6 : len;
        if (cur_len + mlen > max && !cur.empty()) {
            out.push_back(std::move(cur));
            cur.clear();
            cur_len = 0;
        }
        cur.append(s.data() + i, len);
        cur_len += mlen;
        i += len;
    }
    if (!cur.empty() || out.empty()) {
        out.push_back(std::move(cur));
    }
    return out;
}

std::optional<std::string> stringLiteralText(llvm::StringRef raw) {
    if (modifiedUtf8Length(raw).has_value()) {
        return raw.str();
    }
    // Not valid UTF-8: the native lowering stores the literal as the UTF-16 units of
    // eco::detail::utf8ToUtf16 (Passes/EcoToLLVMRuntime.cpp:1125-1170), a lenient decoder: a lead byte
    // takes as many following bytes as it announces whatever they are, and a byte that is no lead
    // (0x80-0xBF, 0xF8-0xFF) becomes U+FFFD. The same units are re-encoded here as UTF-8.
    std::vector<uint32_t> cps;
    const unsigned char *p = reinterpret_cast<const unsigned char *>(raw.data());
    const unsigned char *end = p + raw.size();
    while (p < end) {
        uint32_t cp;
        unsigned char c = *p++;
        if ((c & 0x80) == 0) {
            cp = c;
        } else if ((c & 0xE0) == 0xC0) {
            cp = (c & 0x1Fu) << 6;
            if (p < end) cp |= (*p++ & 0x3Fu);
        } else if ((c & 0xF0) == 0xE0) {
            cp = (c & 0x0Fu) << 12;
            if (p < end) cp |= (*p++ & 0x3Fu) << 6;
            if (p < end) cp |= (*p++ & 0x3Fu);
        } else if ((c & 0xF8) == 0xF0) {
            cp = (c & 0x07u) << 18;
            if (p < end) cp |= (*p++ & 0x3Fu) << 12;
            if (p < end) cp |= (*p++ & 0x3Fu) << 6;
            if (p < end) cp |= (*p++ & 0x3Fu);
        } else {
            cp = 0xFFFD;
        }
        cps.push_back(cp);
    }
    // To UTF-16 units as the native code does (a value above 0xFFFF becomes a surrogate pair, even
    // above 0x10FFFF), then back to code points; an unpaired surrogate cannot be written as UTF-8.
    std::vector<uint16_t> units;
    for (uint32_t cp : cps) {
        if (cp <= 0xFFFF) {
            units.push_back(static_cast<uint16_t>(cp));
        } else {
            cp -= 0x10000;
            units.push_back(static_cast<uint16_t>(0xD800 + (cp >> 10)));
            units.push_back(static_cast<uint16_t>(0xDC00 + (cp & 0x3FF)));
        }
    }
    std::string out;
    for (size_t i = 0; i < units.size(); ++i) {
        uint32_t u = units[i];
        if (u >= 0xD800 && u <= 0xDBFF && i + 1 < units.size() && units[i + 1] >= 0xDC00 && units[i + 1] <= 0xDFFF) {
            u = 0x10000 + ((u - 0xD800) << 10) + (units[i + 1] - 0xDC00);
            ++i;
        } else if (u >= 0xD800 && u <= 0xDFFF) {
            return std::nullopt;
        }
        if (u < 0x80) {
            out += static_cast<char>(u);
        } else if (u < 0x800) {
            out += static_cast<char>(0xC0 | (u >> 6));
            out += static_cast<char>(0x80 | (u & 0x3F));
        } else if (u < 0x10000) {
            out += static_cast<char>(0xE0 | (u >> 12));
            out += static_cast<char>(0x80 | ((u >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (u & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (u >> 18));
            out += static_cast<char>(0x80 | ((u >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((u >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (u & 0x3F));
        }
    }
    return out;
}

void FunctionLowerer::emitConstant(mlir::Operation *op) {
    llvm::StringRef n = op->getName().getStringRef();
    if (n == "eco.constant") {
        switch (llvm::cast<::eco::ConstantOp>(op).getKind()) {
        case ::eco::ConstantKind::Empty:
            cb.getStatic(rt::Empty, "INSTANCE", "Leco/runtime/Empty;");
            break;
        case ::eco::ConstantKind::True:
            cb.getStatic("java/lang/Boolean", "TRUE", "Ljava/lang/Boolean;");
            break;
        case ::eco::ConstantKind::False:
            cb.getStatic("java/lang/Boolean", "FALSE", "Ljava/lang/Boolean;");
            break;
        }
    } else if (n == "eco.constant.null_cons") {
        auto tag = op->getAttrOfType<mlir::IntegerAttr>("tag");
        cb.iconst(tag ? static_cast<i32>(tag.getInt()) : 0);
        if (!tag) {
            fail(op, "eco.constant.null_cons without a tag");
        }
        callRt("nullCons", "(I)Ljava/lang/Object;");
    } else if (n == "eco.string_literal") {
        std::string v = stringLiteralText(op->getAttrOfType<mlir::StringAttr>("value").getValue()).value_or("");
        if (v.empty()) {
            // D4: no zero-length String exists beside Empty.
            cb.getStatic(rt::Empty, "INSTANCE", "Leco/runtime/Empty;");
        } else {
            // A literal over the 65,535-byte constant limit is split and concatenated.
            std::vector<std::string> pieces = splitUtf8(v, 65535);
            cb.ldcString(pieces[0]);
            for (size_t i = 1; i < pieces.size(); ++i) {
                cb.ldcString(pieces[i]);
                cb.invokeVirtual(rt::String, "concat", "(Ljava/lang/String;)Ljava/lang/String;");
            }
        }
    } else if (n == "arith.constant") {
        mlir::Type t = op->getResult(0).getType();
        mlir::Attribute a = op->getAttr("value");
        if (t.isF64()) {
            cb.dconst(llvm::cast<mlir::FloatAttr>(a).getValueAsDouble());
        } else {
            llvm::APInt v = llvm::cast<mlir::IntegerAttr>(a).getValue();
            if (t.isInteger(64)) {
                cb.lconst(v.getSExtValue());
            } else if (t.isInteger(32)) {
                cb.iconst(static_cast<i32>(v.getSExtValue()));
            } else {
                cb.iconst(v.isZero() ? 0 : 1);
            }
        }
    } else {
        fail(op, "internal: not a rematerialisable constant");
    }
}

bool FunctionLowerer::isProjection(mlir::Operation *op) {
    llvm::StringRef n = op->getName().getStringRef();
    return n == "eco.project.custom" || n == "eco.project.record" || n == "eco.project.tuple2" ||
           n == "eco.project.tuple3" || n == "eco.project.list_head" || n == "eco.project.list_tail";
}

// Pushes the projected field, unboxed to the op's result type (D4).
bool FunctionLowerer::emitProjection(mlir::Operation *op) {
    llvm::StringRef n = op->getName().getStringRef();
    mlir::Value r = op->getResult(0);
    if (n == "eco.project.custom" || n == "eco.project.record") {
        auto idx = op->getAttrOfType<mlir::IntegerAttr>("field_index");
        if (!idx) {
            return fail(op, "projection without field_index");
        }
        const char *cls = n == "eco.project.custom" ? rt::Custom : rt::Record;
        push(op->getOperand(0));
        cb.checkcast(cls);
        cb.getField(cls, "fields", rt::ObjArrDesc);
        cb.iconst(static_cast<i32>(idx.getInt()));
        cb.op(Op::AALoad);
    } else if (n == "eco.project.tuple2" || n == "eco.project.tuple3") {
        auto field = op->getAttrOfType<mlir::IntegerAttr>("field");
        int64_t f = field ? field.getInt() : -1;
        int64_t arity = n == "eco.project.tuple2" ? 2 : 3;
        if (f < 0 || f >= arity) {
            return fail(op, "tuple projection with a bad field");
        }
        const char *cls = arity == 2 ? rt::Tuple2 : rt::Tuple3;
        static const char *names[] = {"a", "b", "c"};
        push(op->getOperand(0));
        cb.checkcast(cls);
        cb.getField(cls, names[f], rt::ObjDesc);
    } else {
        bool head = n == "eco.project.list_head";
        push(op->getOperand(0));
        cb.checkcast(rt::Cons);
        cb.getField(rt::Cons, head ? "head" : "tail", rt::ObjDesc);
    }
    unbox(kindOf(r, op));
    return true;
}

bool FunctionLowerer::lowerHeapOp(mlir::Operation *op, bool &handled) {
    llvm::StringRef n = op->getName().getStringRef();
    handled = true;
    auto result = [&]() { return op->getResult(0); };

    // ----- Boxing -----
    if (n == "eco.box") {
        pushBoxed(op->getOperand(0));
        pop(result());
        return true;
    }
    if (n == "eco.unbox") {
        push(op->getOperand(0));
        unbox(kindOf(result(), op));
        pop(result());
        return true;
    }

    // ----- Construction -----
    if (n == "eco.construct.list") {
        pushBoxed(op->getOperand(0));
        push(op->getOperand(1));
        callRt("cons", "(Ljava/lang/Object;Ljava/lang/Object;)Leco/runtime/Cons;");
        pop(result());
        return true;
    }
    if (n == "eco.construct.tuple2" || n == "eco.make.tuple2") {
        pushBoxed(op->getOperand(0));
        pushBoxed(op->getOperand(1));
        callRt("tuple2", "(Ljava/lang/Object;Ljava/lang/Object;)Leco/runtime/Tuple2;");
        pop(result());
        return true;
    }
    if (n == "eco.construct.tuple3" || n == "eco.make.tuple3") {
        pushBoxed(op->getOperand(0));
        pushBoxed(op->getOperand(1));
        pushBoxed(op->getOperand(2));
        callRt("tuple3", "(Ljava/lang/Object;Ljava/lang/Object;Ljava/lang/Object;)Leco/runtime/Tuple3;");
        pop(result());
        return true;
    }
    if (n == "eco.construct.record") {
        pushObjectArray(op->getOperands());
        callRt("record", "([Ljava/lang/Object;)Ljava/lang/Object;");
        pop(result());
        return true;
    }
    if (n == "eco.construct.custom" || n == "eco.make.custom") {
        auto tag = op->getAttrOfType<mlir::IntegerAttr>("tag");
        if (!tag) {
            return fail(op, "constructor without a tag");
        }
        if (op->getNumOperands() == 0) {
            return fail(op, "constructor with no fields (nullary constructors are constants)");
        }
        if (op->hasAttr("hash_slot")) {
            return fail(op, "hash_slot constructors are not supported (JVM profile: hashedSpine=false)");
        }
        cb.iconst(static_cast<i32>(tag.getInt()));
        pushObjectArray(op->getOperands());
        callRt("custom", "(I[Ljava/lang/Object;)Ljava/lang/Object;");
        pop(result());
        return true;
    }
    if (n == "eco.to_heap" || n == "eco.from_heap") {
        // D4: an SSA aggregate is the heap object.
        push(op->getOperand(0));
        pop(result());
        return true;
    }

    // ----- Projection -----
    if (isProjection(op)) {
        if (!emitProjection(op)) {
            return false;
        }
        pop(result());
        return true;
    }
    if (n == "eco.span.length") {
        // Only the string family is compiler output under the JVM profile: a String's length in
        // UTF-16 units (Empty is 0).
        if (llvm::cast<::eco::SpanLengthOp>(op).getFamily() != ::eco::SpanFamily::String) {
            return fail(op, "eco.span.length of a family other than string is not supported on the JVM");
        }
        push(op->getOperand(0));
        callRt("stringLength", "(Ljava/lang/Object;)J");
        pop(result());
        return true;
    }
    if (n == "eco.get_tag") {
        push(op->getOperand(0));
        callRt("getTag", "(Ljava/lang/Object;)I");
        pop(result());
        return true;
    }

    // ----- Equality, strings, lists -----
    struct RtCall {
        const char *name;
        const char *method;
        const char *desc;
    };
    static constexpr RtCall RtCalls[] = {
        {"eco.value.eq", "valueEq", "(Ljava/lang/Object;Ljava/lang/Object;)I"},
        {"eco.string.append", "stringAppend", "(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;"},
        {"eco.string.from_int", "stringFromInt", "(J)Ljava/lang/Object;"},
        {"eco.string.from_float", "stringFromFloat", "(D)Ljava/lang/Object;"},
        {"eco.string.cmp_order", "stringCmpOrder", "(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;"},
        {"eco.string.cmp3", "stringCmp3", "(Ljava/lang/Object;Ljava/lang/Object;)J"},
        {"eco.string.eq", "stringEq", "(Ljava/lang/Object;Ljava/lang/Object;)I"},
        {"eco.list.append", "listAppend", "(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;"},
    };
    for (const RtCall &c : RtCalls) {
        if (n == c.name) {
            for (mlir::Value v : op->getOperands()) {
                push(v);
            }
            callRt(c.method, c.desc);
            pop(result());
            return true;
        }
    }

    // ----- Debug and checks -----
    if (n == "eco.dbg") {
        auto ids = op->getAttrOfType<mlir::DenseI64ArrayAttr>("arg_type_ids");
        if (!ids || ids.size() != op->getNumOperands() || op->getNumOperands() == 0) {
            // Untyped (EcoToLLVMErrorDebug.cpp DbgOpLowering, also when the ids do not match the
            // operands): one "[eco.dbg] " line per operand, an i64 / f64 / i32 operand as
            // eco_dbg_print_int / _float / _char print it, anything else through the untyped printer
            // (eco_dbg_print, RuntimeExports.cpp:3798-3821). Rt.dbgUntyped prints a boxed Long,
            // Double or ElmChar the way those print the raw value.
            for (mlir::Value v : op->getOperands()) {
                pushBoxed(v);
                callRt("dbgUntyped", "(Ljava/lang/Object;)V");
            }
            return true;
        }
        if (ids.size() != op->getNumOperands()) {
            return fail(op, "eco.dbg with " + std::to_string(op->getNumOperands()) + " operands and " +
                                std::to_string(ids.size()) + " arg_type_ids");
        }
        if (op->getNumOperands() == 2) {
            // Debug.log's (label, value): Rt.dbg2 takes the value first (it may be forwarded).
            pushBoxed(op->getOperand(1));
            cb.lconst(ids[1]);
            pushBoxed(op->getOperand(0));
            cb.lconst(ids[0]);
            callRt("dbg2", "(Ljava/lang/Object;JLjava/lang/Object;J)V");
            return true;
        }
        pushObjectArray(op->getOperands());
        cb.iconst(static_cast<i32>(ids.size()));
        cb.newArray(ArrayElem::Long);
        for (auto [i, id] : llvm::enumerate(ids.asArrayRef())) {
            cb.dup();
            cb.iconst(static_cast<i32>(i));
            cb.lconst(id);
            cb.op(Op::LAStore);
        }
        callRt("dbg", "([Ljava/lang/Object;[J)V");
        return true;
    }
    if (n == "eco.expect") {
        Label ok = cb.newLabel();
        push(op->getOperand(0));
        cb.ifZero(Cond::Ne, ok);
        push(op->getOperand(1));
        callRt("crash", "(Ljava/lang/Object;)Ljava/lang/Error;");
        cb.athrow();
        cb.bind(ok);
        push(op->getOperand(2));
        pop(result());
        return true;
    }
    if (n == "eco.type_table") {
        return fail(op, "eco.type_table inside a function");
    }
    handled = false;
    return true;
}

} // namespace eco::jvm
