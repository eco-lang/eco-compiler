//===- EcoToJvmHeap.cpp - Heap objects, boxing, strings, lists, debug ---------===//
//
// Heap objects follow design_docs/jvm-backend/values-and-shapes.md §2 (EcoToJvmShapes.h): a
// narrow record or constructor is an instance of its layout's generated class
// (fields typed by slot kind, built with `new` + its constructor, read with
// `checkcast` + `getfield`); tuples and list cells are the runtime's fixed
// families; a wide layout (over 125 slots) is built through Rt.record/Rt.custom
// with boxed slots and read through the base accessors, and so is a projection
// without a `layout` attribute (hand-written fixtures: the accessor by result
// type is right for any class). SSA aggregates (eco.make.*, to_heap, from_heap)
// are the heap objects themselves. Empty is the one singleton for (), {}, [], Nothing and "";
// nullary constructors are NullCons.of(tag); Bool values are Boolean.TRUE /
// FALSE.
//
//===----------------------------------------------------------------------===//

#include "EcoToJvmFunction.h"
#include "EcoToJvmShapes.h"

#include "../dialect/EcoDialect.h"
#include "../dialect/EcoOps.h"

#include "mlir/Dialect/Arith/IR/Arith.h"
#include "mlir/IR/BuiltinAttributes.h"
#include "mlir/IR/BuiltinOps.h"

#include <cstdlib>
#include <iterator>
#include <optional>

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

namespace {

// Pushes the java.lang.String `text`: one ldc, or for a text over the 65,535-byte constant limit the
// pieces of splitUtf8 joined by String.concat. Returns the instruction bytes it takes.
size_t pushJavaString(MethodBuilder &cb, const std::string &text) {
    std::vector<std::string> pieces = splitUtf8(text, 65535);
    cb.ldcString(pieces[0]);
    for (size_t i = 1; i < pieces.size(); ++i) {
        cb.ldcString(pieces[i]);
        cb.invokeVirtual(rt::String, "concat", "(Ljava/lang/String;)Ljava/lang/String;");
    }
    return 3 + 6 * (pieces.size() - 1);
}

constexpr const char *EStrsC = "eco/runtime/EStrs";

} // namespace

void FunctionConverter::pushStringLiteral(const std::string &text) {
    if (text.empty()) {
        // D4/H2: no zero-length String exists beside Empty.
        cb.getStatic(rt::Empty, "INSTANCE", "Leco/runtime/Empty;");
    } else {
        // H6: the class's literal field, an EStr set once by the class initialiser.
        cb.getStatic(lits.cls, lits.fieldOf(text), rt::ObjDesc);
    }
}

std::string emitClassLiterals(ClassBuilder &cw, const ClassLiterals &lits, size_t split_bytes) {
    if (lits.texts.empty()) {
        return "";
    }
    // Initialiser code per literal: the String (ldc_w, or pieces and concats), EStrs.lit, putstatic.
    std::vector<size_t> cost;
    size_t total = 0;
    for (const std::string &t : lits.texts) {
        size_t pieces = splitUtf8(t, 65535).size();
        cost.push_back(3 + 6 * (pieces - 1) + 3 + 3);
        total += cost.back();
    }
    bool split = total > split_bytes;
    for (size_t k = 0; k < lits.texts.size(); ++k) {
        u16 acc = split ? Acc::Private | Acc::Static : Acc::Private | Acc::Static | Acc::Final;
        if (Status s = cw.addField(acc, "$s" + std::to_string(k), rt::ObjDesc); !s) {
            return "class " + lits.cls + ": " + s.error().message;
        }
    }
    auto finishMethod = [&](MethodBuilder &cb, const std::string &what) -> std::string {
        cb.returnValue();
        Result<MethodInfo> m = cb.finish();
        if (!m) {
            return lits.cls + "." + what + ": " + m.error().message;
        }
        if (Status s = cw.addMethod(std::move(*m)); !s) {
            return lits.cls + "." + what + ": " + s.error().message;
        }
        return "";
    };
    auto initOne = [&](MethodBuilder &cb, size_t k) {
        pushJavaString(cb, lits.texts[k]);
        cb.invokeStatic(EStrsC, "lit", "(Ljava/lang/String;)Ljava/lang/Object;");
        cb.putStatic(lits.cls, "$s" + std::to_string(k), rt::ObjDesc);
    };
    if (!split) {
        std::unique_ptr<MethodBuilder> cb_owner = cw.method(Acc::Static, "<clinit>", "()V");
        for (size_t k = 0; k < lits.texts.size(); ++k) {
            initOne(*cb_owner, k);
        }
        return finishMethod(*cb_owner, "<clinit>");
    }
    // $lits<j>: consecutive literals up to split_bytes of code each (at least one literal).
    size_t helpers = 0;
    for (size_t k = 0; k < lits.texts.size();) {
        std::string name = "$lits" + std::to_string(helpers++);
        std::unique_ptr<MethodBuilder> cb_owner = cw.method(Acc::Private | Acc::Static | Acc::Synthetic, name, "()V");
        size_t used = 0;
        do {
            initOne(*cb_owner, k);
            used += cost[k];
            ++k;
        } while (k < lits.texts.size() && used + cost[k] <= split_bytes);
        if (std::string e = finishMethod(*cb_owner, name); !e.empty()) {
            return e;
        }
    }
    std::unique_ptr<MethodBuilder> cb_owner = cw.method(Acc::Static, "<clinit>", "()V");
    for (size_t j = 0; j < helpers; ++j) {
        cb_owner->invokeStatic(lits.cls, "$lits" + std::to_string(j), "()V");
    }
    return finishMethod(*cb_owner, "<clinit>");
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

void FunctionConverter::emitConstant(mlir::Operation *op) {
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
        pushStringLiteral(stringLiteralText(op->getAttrOfType<mlir::StringAttr>("value").getValue()).value_or(""));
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

bool FunctionConverter::isProjection(mlir::Operation *op) {
    llvm::StringRef n = op->getName().getStringRef();
    return n == "eco.project.custom" || n == "eco.project.record" || n == "eco.project.tuple2" ||
           n == "eco.project.tuple3" || n == "eco.project.list_head" || n == "eco.project.list_tail";
}

// Pushes the projected field, unboxed to the op's result type (D4).
bool FunctionConverter::emitProjection(mlir::Operation *op) {
    llvm::StringRef n = op->getName().getStringRef();
    mlir::Value r = op->getResult(0);
    // A projection used once in its eco block is marked for jvm-stackify to evaluate at that use (an
    // immutable object's field).
    if (sinkable.contains(op)) {
        cb.mark("jvm.sink");
    }
    struct Unmark {
        MethodBuilder &cb;
        ~Unmark() { cb.mark(nullptr); }
    } unmark{cb};
    SsaKind rk = kindOf(r, op);
    // A slot of letter `l` read (on the stack) and converted to the result's kind.
    auto toResult = [&](char l) {
        if (l == 'O') {
            unbox(rk);
        } else if (rk == SsaKind::Ref) {
            box(shapes::kindOfLetter(l));
        }
    };
    // The base accessor for a slot read as `l` on a Shape (or Cons) on the stack, index pushed.
    auto accessor = [&](const char *owner, char l) {
        switch (l) {
        case 'J':
            cb.invokeVirtual(owner, "getLong", "(I)J");
            break;
        case 'D':
            cb.invokeVirtual(owner, "getDouble", "(I)D");
            break;
        case 'C':
            cb.invokeVirtual(owner, "getChar", "(I)I");
            break;
        default:
            cb.invokeVirtual(owner, "get", "(I)Ljava/lang/Object;");
            break;
        }
    };
    // The letter by which a projection without layout reads its slot: the result's kind.
    char by_result = rk == SsaKind::I1 ? 'O' : shapes::letterOf(rk);
    if (n == "eco.project.custom" || n == "eco.project.record") {
        auto idx = op->getAttrOfType<mlir::IntegerAttr>("field_index");
        if (!idx) {
            return fail(op, "projection without field_index");
        }
        bool record = n == "eco.project.record";
        int64_t i = idx.getInt();
        std::string letters = shapes::layoutLetters(op);
        push(op->getOperand(0));
        if (!letters.empty() && letters.size() <= shapes::MaxTypedArity) {
            if (i < 0 || static_cast<size_t>(i) >= letters.size()) {
                return fail(op, "projection index outside its layout");
            }
            std::string cls = shapes::shapeClass(record, letters);
            cb.checkcast(cls);
            cb.getField(cls, "f" + std::to_string(i), shapes::descOf(letters[i]));
            toResult(letters[i]);
        } else {
            // Wide (values-and-shapes.md §2.6), or no layout: the base accessor of the slot's kind.
            const char *base = record ? rt::Record : rt::Custom;
            char l = letters.empty() ? by_result : letters[i];
            cb.checkcast(base);
            cb.iconst(static_cast<i32>(i));
            accessor(base, l);
            toResult(l);
        }
    } else if (n == "eco.project.tuple2" || n == "eco.project.tuple3") {
        auto field = op->getAttrOfType<mlir::IntegerAttr>("field");
        int64_t f = field ? field.getInt() : -1;
        int64_t arity = n == "eco.project.tuple2" ? 2 : 3;
        if (f < 0 || f >= arity) {
            return fail(op, "tuple projection with a bad field");
        }
        static const char *names[] = {"a", "b", "c"};
        std::string letters = shapes::layoutLetters(op);
        push(op->getOperand(0));
        if (static_cast<int64_t>(letters.size()) == arity) {
            std::string cls = shapes::tupleClass(letters);
            cb.checkcast(cls);
            cb.getField(cls, names[f], shapes::descOf(letters[f]));
            toResult(letters[f]);
        } else {
            const char *base = arity == 2 ? rt::Tuple2 : rt::Tuple3;
            cb.checkcast(base);
            cb.iconst(static_cast<i32>(f));
            accessor(base, by_result);
            toResult(by_result);
        }
    } else if (n == "eco.project.list_head") {
        // The cell's class from the result type (values-and-shapes.md §3.1).
        std::string cls = shapes::consClass(by_result);
        push(op->getOperand(0));
        cb.checkcast(cls);
        cb.getField(cls, "head", shapes::descOf(by_result));
        toResult(by_result);
    } else {
        // Cons.tail(), never the field: in a chunk view whose run continues (plan 04, K7) the field
        // is null and tail() computes the next view (JVM_REP_004).
        push(op->getOperand(0));
        cb.checkcast(rt::Cons);
        cb.invokeVirtual(rt::Cons, "tail", "()Ljava/lang/Object;");
    }
    return true;
}

namespace {

// The kind type `id` of the module's eco.type_table names when it is the Primitive Int, Float or Char
// (lowering.md §5: `types` row `id kind prim`, kind 0 Primitive, prim 0 Int, 1 Float, 2 Char; a row
// of fewer than 3 integers reads as Primitive Int, as natively); otherwise none.
std::optional<SsaKind> primitiveTypeId(mlir::Operation *op, int64_t id) {
    auto module = op->getParentOfType<mlir::ModuleOp>();
    if (!module || id < 0) {
        return std::nullopt;
    }
    for (mlir::Operation &top : module.getBody()->getOperations()) {
        if (top.getName().getStringRef() != "eco.type_table") {
            continue;
        }
        auto types = top.getAttrOfType<mlir::ArrayAttr>("types");
        if (!types || id >= static_cast<int64_t>(types.size())) {
            return std::nullopt;
        }
        auto row = llvm::dyn_cast<mlir::ArrayAttr>(types[id]);
        if (!row) {
            return std::nullopt;
        }
        auto at = [&](size_t i) -> int64_t {
            auto a = llvm::dyn_cast<mlir::IntegerAttr>(row[i]);
            return a ? a.getInt() : -1;
        };
        if (row.size() < 3) {
            return SsaKind::I64;
        }
        if (at(1) != 0) {
            return std::nullopt;
        }
        switch (at(2)) {
        case 0:
            return SsaKind::I64;
        case 1:
            return SsaKind::F64;
        case 2:
            return SsaKind::I32;
        default:
            return std::nullopt;
        }
    }
    return std::nullopt;
}

} // namespace

bool FunctionConverter::lowerHeapOp(mlir::Operation *op, bool &handled) {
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
    // A slot operand pushed as its letter's field type (an i1 is a boxed Bool).
    auto pushSlot = [&](mlir::Value v) {
        if (kindOf(v, op) == SsaKind::I1) {
            pushBoxed(v);
        } else {
            push(v);
        }
    };
    if (n == "eco.construct.list") {
        char l = shapes::operandLetters(op)[0];
        std::string cls = shapes::consClass(l);
        pushSlot(op->getOperand(0));
        push(op->getOperand(1));
        cb.newInit(cls, std::string("(") + shapes::descOf(l) + "Ljava/lang/Object;)V");
        pop(result());
        return true;
    }
    if (n == "eco.construct.tuple2" || n == "eco.make.tuple2" || n == "eco.construct.tuple3" ||
        n == "eco.make.tuple3") {
        std::string letters = shapes::operandLetters(op);
        std::string desc = "(";
        for (auto [i, v] : llvm::enumerate(op->getOperands())) {
            pushSlot(v);
            desc += shapes::descOf(letters[i]);
        }
        cb.newInit(shapes::tupleClass(letters), desc + ")V");
        pop(result());
        return true;
    }
    if (n == "eco.construct.record" || n == "eco.construct.custom" || n == "eco.make.custom") {
        bool record = n == "eco.construct.record";
        mlir::IntegerAttr tag;
        if (!record) {
            tag = op->getAttrOfType<mlir::IntegerAttr>("tag");
            if (!tag) {
                return fail(op, "constructor without a tag");
            }
            if (op->getNumOperands() == 0) {
                return fail(op, "constructor with no fields (nullary constructors are constants)");
            }
        }
        std::string letters = shapes::operandLetters(op);
        if (letters.empty() || letters.size() > shapes::MaxTypedArity) {
            // Wide (values-and-shapes.md §2.6): boxed slots through the factory, as kernels build.
            if (!record) {
                cb.iconst(static_cast<i32>(tag.getInt()));
            }
            pushObjectArray(op->getOperands());
            if (record) {
                callRt("record", "([Ljava/lang/Object;)Ljava/lang/Object;");
            } else {
                callRt("custom", "(I[Ljava/lang/Object;)Ljava/lang/Object;");
            }
            pop(result());
            return true;
        }
        std::string desc = record ? "(" : "(I";
        if (!record) {
            cb.iconst(static_cast<i32>(tag.getInt()));
        }
        for (auto [i, v] : llvm::enumerate(op->getOperands())) {
            pushSlot(v);
            desc += shapes::descOf(letters[i]);
        }
        // A hash_slot constructor (HEAP_090) is the layout's hash-slotted subclass (EcoToJvmShapes.h),
        // its slot empty until the first top-level hash (eco.hashed.view fills it at once).
        bool slotted = !record && op->hasAttr("hash_slot");
        cb.newInit(slotted ? shapes::slottedClass(letters) : shapes::shapeClass(record, letters), desc + ")V");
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
    // A list_tail nobody reads (the front end projects both fields of `x :: _`, as in List.head) is
    // not emitted: on a chunk view whose run continues, Cons.tail() would make a view (plan 04 S5).
    if (n == "eco.project.list_tail" && result().use_empty()) {
        return true;
    }
    if (isProjection(op)) {
        if (!emitProjection(op)) {
            return false;
        }
        pop(result());
        return true;
    }
    if (n == "eco.span.length") {
        // The string family here: a String's length in UTF-16 units (Empty is 0). The bytes family is
        // EcoToJvmSpan.cpp's; no other family is compiler output under the JVM profile.
        if (llvm::cast<::eco::SpanLengthOp>(op).getFamily() != ::eco::SpanFamily::String) {
            return fail(op, "eco.span.length of a family other than string and bytes is not supported on the JVM "
                            "(JVM profile: spanIntrinsics=false)");
        }
        push(op->getOperand(0));
        callRt("stringLength", "(Ljava/lang/Object;)J");
        pop(result());
        return true;
    }
    if (n == "eco.get_tag") {
        if (elided_tags.contains(op)) {
            // Every use is a tag test lowerTagTest emits without the tag (JVM_CGEN_011).
            return true;
        }
        push(op->getOperand(0));
        callRt("getTag", "(Ljava/lang/Object;)I");
        pop(result());
        return true;
    }

    // ----- Equality, strings, lists -----
    if (n == "eco.value.eq" && eqs) {
        // valueEqTypes (H14 stage 2, EcoToJvmEquality.h): a String by Rt.stringEq, a specialised type
        // by its <pkg>Eq.eq$<id>, anything else (and a site without type_id) by Rt.valueEq below.
        if (auto id = op->getAttrOfType<mlir::IntegerAttr>("type_id")) {
            equality::SiteKind k = eqs->site(id.getInt());
            if (k != equality::SiteKind::Generic) {
                push(op->getOperand(0));
                push(op->getOperand(1));
                if (k == equality::SiteKind::String) {
                    callRt("stringEq", "(Ljava/lang/Object;Ljava/lang/Object;)I");
                } else {
                    cb.invokeStatic(eqs->className(), equality::EqPlan::methodName(id.getInt()),
                                    equality::EqPlan::Desc);
                }
                pop(result());
                return true;
            }
        }
    }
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
            // Debug.log's (label, value): Rt.dbg2 takes the value first (it may stay on the stack); an
            // Int, Float or Char value goes raw to dbg2J/dbg2D/dbg2C (no box; the same output).
            mlir::Value value = op->getOperand(1);
            std::optional<SsaKind> vk = ssaKind(value.getType());
            // A boxed value whose type id is the Primitive Int, Float or Char IS one (the type table is
            // the program's, kinds are canonical: D4): unboxed here, printed raw. A kernel call whose
            // result feeds it then takes its result twin (jvm-peephole, closures-and-calls.md §14.5).
            std::optional<SsaKind> by_id;
            if (vk == SsaKind::Ref) {
                by_id = primitiveTypeId(op, ids[1]);
            }
            const char *name = "dbg2";
            const char *desc = "(Ljava/lang/Object;JLjava/lang/Object;J)V";
            if (vk == SsaKind::I64) {
                name = "dbg2J";
                desc = "(JJLjava/lang/Object;J)V";
            } else if (vk == SsaKind::F64) {
                name = "dbg2D";
                desc = "(DJLjava/lang/Object;J)V";
            } else if (vk == SsaKind::I32) {
                name = "dbg2C";
                desc = "(IJLjava/lang/Object;J)V";
            }
            if (by_id) {
                vk = by_id;
                name = vk == SsaKind::I64 ? "dbg2J" : vk == SsaKind::F64 ? "dbg2D" : "dbg2C";
                desc = vk == SsaKind::I64 ? "(JJLjava/lang/Object;J)V"
                       : vk == SsaKind::F64 ? "(DJLjava/lang/Object;J)V" : "(IJLjava/lang/Object;J)V";
                push(value);
                unbox(*vk);
            } else if (vk == SsaKind::I64 || vk == SsaKind::F64 || vk == SsaKind::I32) {
                push(value);
            } else {
                pushBoxed(value);
            }
            cb.lconst(ids[1]);
            pushBoxed(op->getOperand(0));
            cb.lconst(ids[0]);
            callRt(name, desc);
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

// ========== List tag peepholes (JVM phase 6 K2, JVM_CGEN_011) ==========
//
// `eco.get_tag x` goes through Rt.getTag, a chain of up to six instanceof tests, because a
// `!eco.value` may be any heap form. Two of its uses need no tag:
//
//   * `tag == 0xFFFD` (or `!=`), the compiler's test for the empty list, Nothing, (), ...: Rt.getTag
//     reports 0xFFFD (Structural.CONSTANT_TAG) for Empty.INSTANCE and otherwise only for a Custom or
//     NullCons whose tag is 0xFFFD, and none has it: the compiler gives declared constructors their
//     declaration index, capped below CTOR_RESERVED_MIN 0xFFF0 (HeapLimits.maxCtorIndex), nullary ones
//     at most 1023, and reserved tags 0xFFFF (Dict) and 0xFFFB (SeqDict) only (CtorTag.elm); the JVM
//     kernels use 0xFFF0-0xFFF9 (elm/json), 0xFFFA (Dynamic) and 0xFFFB, never 0xFFFD (Heap.hpp
//     CONSTANT_TAG reserves it). A Boolean reports 0 or 1, a Cons 1. So it is `x == Empty.INSTANCE`.
//   * `tag == 1` (or `!=`) where x is proven a list: a list is a Cons (tag 1, Rt.getTag's last
//     instanceof: Cons is neither a Custom nor a NullCons nor a Boolean) or Empty (0xFFFD), so it is
//     `x instanceof Cons`, which also holds for every Cons subclass (plan 04's chunk views are Cons).
//     The proof is local, since eco.get_tag carries no type: x is the result of eco.project.list_tail,
//     or some use of x is eco.project.list_head / list_tail (a value of List type; projections are
//     only emitted on one). Without a proof the compare keeps Rt.getTag.
//
// A get_tag is elided only when every use is such a compare; otherwise it and all its compares stay
// as they were.

namespace {

// The i32 constant an operand is, if it is one.
std::optional<int64_t> constI32(mlir::Value v) {
    mlir::Operation *d = v.getDefiningOp();
    if (!d || d->getName().getStringRef() != "arith.constant" || !v.getType().isInteger(32)) {
        return std::nullopt;
    }
    auto ia = llvm::dyn_cast_or_null<mlir::IntegerAttr>(d->getAttr("value"));
    if (!ia) {
        return std::nullopt;
    }
    return ia.getValue().getSExtValue();
}

constexpr int64_t EmptyTag = 0xFFFD; // Structural.CONSTANT_TAG, Heap.hpp CONSTANT_TAG
constexpr int64_t ConsTag = 1;       // Rt.getTag of a Cons

// Whether `x` is proven a list (see above).
bool provenList(mlir::Value x) {
    if (mlir::Operation *d = x.getDefiningOp(); d && d->getName().getStringRef() == "eco.project.list_tail") {
        return true;
    }
    for (mlir::Operation *u : x.getUsers()) {
        llvm::StringRef un = u->getName().getStringRef();
        if (un == "eco.project.list_head" || un == "eco.project.list_tail") {
            return true;
        }
    }
    return false;
}

// For an `arith.cmpi eq|ne` with get_tag result `tag` as one operand: the tested constant, or nullopt.
std::optional<int64_t> testedConstant(mlir::Operation *cmp, mlir::Value tag) {
    if (cmp->getName().getStringRef() != "arith.cmpi" || cmp->getNumOperands() != 2) {
        return std::nullopt;
    }
    auto pred = cmp->getAttrOfType<mlir::IntegerAttr>("predicate");
    if (!pred || (pred.getInt() != static_cast<int64_t>(mlir::arith::CmpIPredicate::eq) &&
                  pred.getInt() != static_cast<int64_t>(mlir::arith::CmpIPredicate::ne))) {
        return std::nullopt;
    }
    mlir::Value a = cmp->getOperand(0), b = cmp->getOperand(1);
    if (a == tag && b != tag) {
        return constI32(b);
    }
    if (b == tag && a != tag) {
        return constI32(a);
    }
    return std::nullopt;
}

} // namespace

void FunctionConverter::analyseTagTests() {
    elided_tags.clear();
    if (std::getenv("ECO_JVM_TAG_PEEPHOLE") && std::string(std::getenv("ECO_JVM_TAG_PEEPHOLE")) == "0") {
        return;
    }
    fn.op->walk([&](mlir::Operation *op) {
        if (op->getName().getStringRef() != "eco.get_tag" || op->getNumOperands() != 1 || op->getNumResults() != 1) {
            return;
        }
        mlir::Value tag = op->getResult(0);
        if (tag.use_empty()) {
            return;
        }
        bool list = false, list_known = false;
        for (mlir::Operation *u : tag.getUsers()) {
            std::optional<int64_t> c = testedConstant(u, tag);
            if (!c) {
                return;
            }
            if (*c == EmptyTag) {
                continue;
            }
            if (*c != ConsTag) {
                return;
            }
            if (!list_known) {
                list = provenList(op->getOperand(0));
                list_known = true;
            }
            if (!list) {
                return;
            }
        }
        elided_tags.insert(op);
        // The operand is now read at each compare instead of at the get_tag: a projection marked
        // jvm.sink for its one use there stays a value of its own unless that is still one use in its
        // block.
        mlir::Operation *d = op->getOperand(0).getDefiningOp();
        if (d && sinkable.contains(d)) {
            bool one = !tag.getUsers().empty() && std::next(tag.getUsers().begin()) == tag.getUsers().end() &&
                       (*tag.getUsers().begin())->getBlock() == d->getBlock();
            if (!one) {
                sinkable.erase(d);
            }
        }
    });
}

bool FunctionConverter::lowerTagTest(mlir::Operation *op, bool &handled) {
    handled = false;
    if (elided_tags.empty() || op->getName().getStringRef() != "arith.cmpi" || op->getNumOperands() != 2) {
        return true;
    }
    mlir::Value tag;
    for (mlir::Value v : op->getOperands()) {
        if (mlir::Operation *d = v.getDefiningOp(); d && elided_tags.contains(d)) {
            tag = v;
        }
    }
    if (!tag) {
        return true;
    }
    handled = true;
    std::optional<int64_t> c = testedConstant(op, tag);
    if (!c) {
        return fail(op, "internal: an elided eco.get_tag feeds a compare that is not a tag test");
    }
    bool eq = op->getAttrOfType<mlir::IntegerAttr>("predicate").getInt() ==
              static_cast<int64_t>(mlir::arith::CmpIPredicate::eq);
    push(tag.getDefiningOp()->getOperand(0));
    if (*c == EmptyTag) {
        cb.getStatic(rt::Empty, "INSTANCE", "Leco/runtime/Empty;");
        condToBool(op->getResult(0), [&](Label t) { cb.ifACmp(eq ? Cond::Eq : Cond::Ne, t); });
    } else {
        cb.instanceOf(rt::Cons);
        condToBool(op->getResult(0), [&](Label t) { cb.ifZero(eq ? Cond::Ne : Cond::Eq, t); });
    }
    return true;
}

} // namespace eco::jvm
