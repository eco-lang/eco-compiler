//===- EcoToJvmHeap.cpp - constants and heap objects in JVM code --------------===//
//
// This file defines the parts of `FunctionConverter` that make Elm values and look
// inside them: constants and String literals, boxing, the construction of objects
// and the reading of their fields, tags, and debug output. The comparison of two
// values and a few ops on Strings and lists are here too, most of them as calls of
// the Java class `eco.runtime.Rt`.
//
// EcoToJvmShapes.h says which class an object belongs to. What this file adds is how
// objects are built and read:
//
//   * If the class is known from the op, an object is built with `new` and the
//     class's constructor, and a field is read by a cast to the class and a
//     `getfield`. The exception is the tail of a list, which is read with the method
//     `Cons.tail()`.
//   * A record or constructor with a wide layout, which has no class of its own, is
//     built by `Rt.record` or `Rt.custom` from an array of boxed fields. Its fields
//     are read through the accessors of the base class, such as `getLong`.
//   * The same accessors serve a projection from a record, constructor or tuple
//     that has no `layout` attribute. The kind of its result then selects the
//     accessor. Every subclass has the accessors, so the object's class need not
//     be known, but a result that is an Int, Float or Char must be read from a
//     slot that holds a value of that same kind, raw or boxed, or the accessor
//     throws `ClassCastException`. The compiler's JVM profile writes the
//     attribute on all of these projections, so only other input, such as
//     hand-written MLIR, lacks it.
//
// The eco dialect also has aggregates that are not on the heap. Natively they are SSA
// structs. Here such a tuple or constructor is the heap object itself, so
// `eco.make.tuple2`, `eco.make.tuple3` and `eco.make.custom` are lowered as the
// `eco.construct` op of the same name, and `eco.to_heap` and `eco.from_heap` only
// pass the reference on. `eco.make.record` and `eco.make.cons` are not lowered.
//
// Some values are shared objects. `Empty.INSTANCE` stands for `()`, `{}`, `[]`,
// `Nothing` and `""`, and there must be no other object for any of these. A Bool
// held as an object is `Boolean.TRUE` or `Boolean.FALSE`. One of type `i1` is an
// int, 0 or 1, and is boxed as one of these two when it is stored in a list cell,
// tuple, record or constructor. Any other constructor without fields is the
// object that `NullCons.of` returns for its tag.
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

std::vector<std::string> splitUtf8(llvm::StringRef s, size_t max) {
    std::vector<std::string> out;
    std::string cur;
    size_t cur_len = 0;
    size_t i = 0;
    while (i < s.size()) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        size_t len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : 4;
        len = std::min(len, s.size() - i);
        // In modified UTF-8, U+0000 takes 2 bytes and a character above U+FFFF takes 6.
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

/// Pushes a `java.lang.String` with the contents `text`, which must be as `stringLiteralText` returns it. Returns the
/// size in bytes of the bytecode for it, if each constant is loaded by the 3-byte `ldc_w`.
///
/// A text too long for one constant of the class file is pushed in pieces, which the code joins with `String.concat`.
size_t pushJavaString(MethodBuilder &cb, const std::string &text) {
    std::vector<std::string> pieces = splitUtf8(text, 65535);
    cb.ldcString(pieces[0]);
    for (size_t i = 1; i < pieces.size(); ++i) {
        cb.ldcString(pieces[i]);
        cb.invokeVirtual(rt::String, "concat", "(Ljava/lang/String;)Ljava/lang/String;");
    }
    return 3 + 6 * (pieces.size() - 1);
}

/// The internal name of the Java class whose method `lit` makes the Elm String of a literal from a `java.lang.String`.
constexpr const char *EStrsC = "eco/runtime/EStrs";

} // namespace

void FunctionConverter::pushStringLiteral(const std::string &text) {
    if (text.empty()) {
        cb.getStatic(rt::Empty, "INSTANCE", "Leco/runtime/Empty;");
    } else {
        cb.getStatic(lits.cls, lits.fieldOf(text), rt::ObjDesc);
    }
}

std::string emitClassLiterals(ClassBuilder &cw, const ClassLiterals &lits, size_t split_bytes) {
    if (lits.texts.empty()) {
        return "";
    }
    // The size of the code that sets each field: what `pushJavaString` returns, then 3 bytes each for the call of
    // `EStrs.lit` and the `putstatic`.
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
    // Decode the bytes as `eco::detail::utf8ToUtf16` does, which the native compiler uses. The two must agree, or a
    // program would have different Strings on the two back ends.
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
    // The decoder can give surrogates, and values above 0x10FFFF. The native compiler turns the values into UTF-16
    // units, where two surrogates from separate values can form a pair. Going through units here gives the same
    // characters.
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

bool FunctionConverter::emitProjection(mlir::Operation *op) {
    llvm::StringRef n = op->getName().getStringRef();
    mlir::Value r = op->getResult(0);
    if (sinkable.contains(op)) {
        cb.mark("jvm.sink");
    }
    // Every return, those of errors included, must end the mark.
    struct Unmark {
        MethodBuilder &cb;
        ~Unmark() { cb.mark(nullptr); }
    } unmark{cb};
    SsaKind rk = kindOf(r, op);
    // Converts the slot value on top of the stack, of letter `l`, to the kind of the result.
    auto toResult = [&](char l) {
        if (l == 'O') {
            unbox(rk);
        } else if (rk == SsaKind::Ref) {
            box(shapes::kindOfLetter(l));
        }
    };
    // Emits a call of the accessor of the base class `owner` that reads a slot as the letter `l`. The object and the
    // slot's index must be on the stack.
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
    // The letter that the kind of the result calls for, used where the op does not give the slot's own.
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
            // A wide layout, or none given.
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
        // The op does not state the head's letter, so the kind of its result has to match how the head is stored.
        std::string cls = shapes::consClass(by_result);
        push(op->getOperand(0));
        cb.checkcast(cls);
        cb.getField(cls, "head", shapes::descOf(by_result));
        toResult(by_result);
    } else {
        // The field `tail` is null in a chunk view whose run goes on after its head. `tail()` then makes the view of
        // the rest.
        push(op->getOperand(0));
        cb.checkcast(rt::Cons);
        cb.invokeVirtual(rt::Cons, "tail", "()Ljava/lang/Object;");
    }
    return true;
}

namespace {

/// Returns the kind of the values of type `id` if that is Int, Float or Char, and otherwise `std::nullopt`. `id` is a
/// position in `types` of the `eco.type_table` of the module that contains `op`.
///
/// A row of `types` is the id, the type's kind (0 for a primitive type) and, for a primitive type, which one it is: 0
/// for Int, 1 for Float, 2 for Char. A row of fewer than three numbers counts as Int, as the native compiler has it.
/// There is no kind either if the module has no table or the table has no such row.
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
    // Pushes `v` as the type of the field it goes into. A Bool is the one raw value that is boxed for that.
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
            // A wide layout, or the record without fields, for which `Rt.record` returns `Empty`.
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
        // The object can keep its own hash if it is of the slotted class. A wide layout has none, and has been dealt
        // with above whether or not the op has `hash_slot`.
        bool slotted = !record && op->hasAttr("hash_slot");
        cb.newInit(slotted ? shapes::slottedClass(letters) : shapes::shapeClass(record, letters), desc + ")V");
        pop(result());
        return true;
    }
    if (n == "eco.to_heap" || n == "eco.from_heap") {
        push(op->getOperand(0));
        pop(result());
        return true;
    }

    // ----- Projection -----
    // An unused tail is not computed, because on a chunk view whose run goes on after its head that would create a
    // view.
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
        // This is the length of a String in UTF-16 units. `lowerSpanOp`, which `lowerOp` asks before this function,
        // takes the lengths of Bytes.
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
            // `lowerTagTest` lowers every use of the tag, without needing it.
            return true;
        }
        push(op->getOperand(0));
        callRt("getTag", "(Ljava/lang/Object;)I");
        pop(result());
        return true;
    }

    // ----- Equality, strings, lists -----
    if (n == "eco.value.eq" && eqs) {
        // An op without a `type_id`, or whose type the plan leaves to the general comparison, is lowered by the table
        // below.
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
    // An op that is lowered as a call of the static method `method` of `eco.runtime.Rt`, with the op's operands as the
    // arguments.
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
            // Without exactly one type for each operand, each operand is printed on a line of its own, as the native
            // lowering does. `Rt.dbgUntyped` prints the box of an Int, Float or Char as the native runtime prints the
            // raw value.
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
            // A label and a value, as `Debug.log` has. `Rt.dbg2` and its variants take the value before the label, so
            // that the value can stay on the JVM's stack from the op that computes it. `dbg2J`, `dbg2D` and `dbg2C`
            // take an Int, Float or Char raw, and print what `dbg2` would print for its box.
            mlir::Value value = op->getOperand(1);
            std::optional<SsaKind> vk = ssaKind(value.getType());
            // An object whose type is Int, Float or Char is a box, so it can be unboxed and printed raw. If a kernel
            // call returned it, the pass `jvm-peephole` may then change that call to a variant that returns the raw
            // value.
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
        // `Rt.crash` does not return. The `athrow` is there so that the code does not run on into the label.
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

// ========== Tag tests ==========
//
// `eco.get_tag x` is a call of `Rt.getTag`, which finds the class of `x` by up to
// six tests, because an `!eco.value` may be any object. Two common uses of a tag can
// be answered by one test of `x` itself. In both, the tag is compared with a constant
// for being equal or not equal.
//
//   * A comparison with 0xFFFD, the tag of `Empty`, is `x == Empty.INSTANCE`. That is
//     right for an `x` of any type, because no other object has this tag. The
//     compiler rejects a constructor whose declaration index is 0xFFF0 or more, and
//     the tags from there up are reserved, this one for `Empty` (`CONSTANT_TAG` in
//     Heap.hpp).
//   * A comparison with 1, the tag of a list cell, is `x instanceof Cons`, which
//     also holds for a chunk view. That is right only if `x` is a list, since
//     other values can have the tag 1 too, such as `True` and most constructors
//     whose declaration index is 1. `eco.get_tag` does not say what type `x` has,
//     so `provenList` looks for proof in the ops around it.
//
// An `eco.get_tag` is left out only if all its uses are such comparisons. Otherwise it
// and all of them are lowered in the ordinary way.

namespace {

/// Returns the value of `v`, sign-extended, if it is the result of an `arith.constant` of type `i32`, and otherwise
/// `std::nullopt`.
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

/// The tag that `Rt.getTag` gives for `Empty`. It must equal `CONSTANT_TAG` of the Java class `eco.runtime.Structural`,
/// which is not checked here.
constexpr int64_t EmptyTag = 0xFFFD;
/// The tag that `Rt.getTag` gives for a list cell. Other values have it too, such as `True`.
constexpr int64_t ConsTag = 1;

/// Returns whether `x` is certain to be a list, because it is the result of an `eco.project.list_tail` or because some
/// op reads its head or tail. False means only that there is no such op.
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

/// Returns the constant that `cmp` compares `tag` with, if `cmp` is an `arith.cmpi` that tests whether the two are
/// equal or whether they are not. Returns `std::nullopt` for any other op, and if what `tag` is compared with is not a
/// constant that `constI32` accepts.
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
        // The object is now read by each comparison instead of by the `eco.get_tag`. A projection that gives it can be
        // evaluated at its use only if there is one comparison, in the projection's own block.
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
