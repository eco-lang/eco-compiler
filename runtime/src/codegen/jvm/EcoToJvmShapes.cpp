//===- EcoToJvmShapes.cpp - per-layout shape classes ---------------------------===//
//
//===----------------------------------------------------------------------===//

#include "EcoToJvmShapes.h"

#include "mlir/IR/BuiltinAttributes.h"

#include <map>
#include <set>

namespace eco::jvm::shapes {

namespace {

/// The internal name of the superclass of the generated record classes.
constexpr const char *RecordBase = "eco/runtime/Record";
/// The internal name of the superclass of the generated constructor classes, apart from slotted ones. It holds the tag.
constexpr const char *CustomBase = "eco/runtime/Custom";
/// The internal name of the class of a boxed Char.
constexpr const char *ElmCharC = "eco/runtime/ElmChar";

/// Returns `letters` with each run of two or more equal letters replaced by the letter and the length of the run, so
/// that `JJDO` gives `J2DO`.
std::string rle(const std::string &letters) {
    std::string out;
    for (size_t i = 0; i < letters.size();) {
        size_t j = i;
        while (j < letters.size() && letters[j] == letters[i]) {
            ++j;
        }
        out += letters[i];
        if (j - i >= 2) {
            out += std::to_string(j - i);
        }
        i = j;
    }
    return out;
}

/// Emits code that throws an `IndexOutOfBoundsException` for the index in the int local `index`.
void throwIndex(MethodBuilder &cb, Local index) {
    cb.load(index);
    cb.newInit("java/lang/IndexOutOfBoundsException", "(I)V");
    cb.athrow();
}

/// Emits code that replaces the value on top of the stack, read from a slot with letter `l`, by its box: a `Long`, a
/// `Double` or an `ElmChar`. For `O` it emits nothing, because the value is an object already.
void boxSlot(MethodBuilder &cb, char l) {
    switch (l) {
    case 'J':
        cb.invokeStatic("java/lang/Long", "valueOf", "(J)Ljava/lang/Long;");
        break;
    case 'D':
        cb.invokeStatic("java/lang/Double", "valueOf", "(D)Ljava/lang/Double;");
        break;
    case 'C':
        cb.invokeStatic(ElmCharC, "of", "(I)Leco/runtime/ElmChar;");
        break;
    default:
        break;
    }
}

/// Emits code that replaces the object on top of the stack by the value to store in a slot with letter `l`. The code
/// throws `ClassCastException` if the object is a box of another kind. For `O` it emits nothing.
void unboxSlot(MethodBuilder &cb, char l) {
    switch (l) {
    case 'J':
        cb.checkcast("java/lang/Long");
        cb.invokeVirtual("java/lang/Long", "longValue", "()J");
        break;
    case 'D':
        cb.checkcast("java/lang/Double");
        cb.invokeVirtual("java/lang/Double", "doubleValue", "()D");
        break;
    case 'C':
        cb.checkcast(ElmCharC);
        cb.getField(ElmCharC, "code", "I");
        break;
    default:
        break;
    }
}

/// Returns the descriptor of the constructor of a class with the slots `letters`. Unless `record` is true, the tag
/// comes before the slots.
std::string ctorDesc(bool record, const std::string &letters) {
    std::string d = record ? "(" : "(I";
    for (char l : letters) {
        d += descOf(l);
    }
    return d + ")V";
}

/// Finishes the method `cb` and adds it to the class `cw`. Returns an empty string, or a message that starts with
/// `what` if either step fails.
std::string addMethod(ClassBuilder &cw, MethodBuilder &cb, const std::string &what) {
    Result<MethodInfo> m = cb.finish();
    if (!m) {
        return what + ": " + m.error().message;
    }
    if (Status s = cw.addMethod(std::move(*m)); !s) {
        return what + ": " + s.error().message;
    }
    return "";
}

} // namespace

char letterOf(SsaKind k) {
    switch (k) {
    case SsaKind::I64:
        return 'J';
    case SsaKind::F64:
        return 'D';
    case SsaKind::I32:
        return 'C';
    default:
        return 'O';
    }
}

char letterOfKind(int k) {
    switch (k) {
    case 1:
        return 'J';
    case 2:
        return 'D';
    case 3:
        return 'C';
    default:
        return 'O';
    }
}

const char *descOf(char l) {
    switch (l) {
    case 'J':
        return "J";
    case 'D':
        return "D";
    case 'C':
        return "I";
    default:
        return rt::ObjDesc;
    }
}

SsaKind kindOfLetter(char l) {
    switch (l) {
    case 'J':
        return SsaKind::I64;
    case 'D':
        return SsaKind::F64;
    case 'C':
        return SsaKind::I32;
    default:
        return SsaKind::Ref;
    }
}

std::string shapeClass(bool record, const std::string &letters) {
    const char *pkg = letters.size() <= SmallFixedSlots ? "eco/runtime/shape/" : "eco/program/shapes/";
    return std::string(pkg) + (record ? "Record" : "Custom") + rle(letters);
}

std::string layoutKey(bool record, const std::string &letters) { return (record ? "R:" : "C:") + letters; }

std::string tupleClass(const std::string &letters) {
    return "eco/runtime/shape/Tuple" + std::to_string(letters.size()) + letters;
}

std::string consClass(char letter) { return std::string("eco/runtime/shape/Cons") + letter; }

std::string chunkClass(char letter) { return std::string("eco/runtime/shape/Chunk") + letter; }

const char *chunkArrayDesc(char letter) {
    switch (letter) {
    case 'J':
        return "[J";
    case 'D':
        return "[D";
    case 'C':
        return "[I";
    default:
        return "[Ljava/lang/Object;";
    }
}

Op chunkArrayLoad(char letter) {
    switch (letter) {
    case 'J':
        return Op::LALoad;
    case 'D':
        return Op::DALoad;
    case 'C':
        return Op::IALoad;
    default:
        return Op::AALoad;
    }
}

std::string operandLetters(mlir::Operation *op) {
    std::string s;
    for (mlir::Value v : op->getOperands()) {
        std::optional<SsaKind> k = ssaKind(v.getType());
        s += letterOf(k ? *k : SsaKind::Ref);
    }
    return s;
}

std::string layoutLetters(mlir::Operation *op) {
    auto l = op->getAttrOfType<mlir::DenseI8ArrayAttr>("layout");
    if (!l) {
        return "";
    }
    std::string s;
    for (int8_t k : l.asArrayRef()) {
        s += letterOfKind(k);
    }
    return s;
}

std::vector<std::string> collectLayoutKeys(mlir::ModuleOp module) {
    std::set<std::string> keys;
    auto add = [&](bool record, const std::string &letters) {
        if (letters.size() > SmallFixedSlots && letters.size() <= MaxTypedArity) {
            keys.insert(layoutKey(record, letters));
        }
    };
    // The type table is made of rows of numbers:
    //
    //   types    [type id, type kind, ...], where the rest depends on the kind. For a record (3) it is the first field
    //            and the number of fields. For a custom type (4), an erased wrapper (7) and a tagged union (9) it is
    //            the first constructor and the number of constructors. For a primitive (0) it says which one.
    //   ctors    [constructor id, name, first field, number of fields]
    //   fields   [name, type id]
    //
    // A name is an index into the table's strings, which are not read here. The first field and the first constructor
    // are positions of rows in `fields` and `ctors`, and a type id is used as the position of a row in `types`.
    //
    // A number that is missing is read as 0. A constructor's number of fields is used as it stands. Bit 31, with which
    // the table marks a bare constructor of a tagged union, is not masked, so `fieldLetters` would build a string of
    // more than 2^31 letters for one.
    for (mlir::Operation &top : module.getBody()->getOperations()) {
        if (top.getName().getStringRef() != "eco.type_table") {
            continue;
        }
        auto rows = [&](llvm::StringRef name) {
            std::vector<std::vector<int64_t>> out;
            if (auto arr = top.getAttrOfType<mlir::ArrayAttr>(name)) {
                for (mlir::Attribute row : arr) {
                    std::vector<int64_t> r;
                    if (auto inner = llvm::dyn_cast<mlir::ArrayAttr>(row)) {
                        for (mlir::Attribute e : inner) {
                            auto i = llvm::dyn_cast<mlir::IntegerAttr>(e);
                            r.push_back(i ? i.getInt() : 0);
                        }
                    }
                    out.push_back(std::move(r));
                }
            }
            return out;
        };
        std::vector<std::vector<int64_t>> types = rows("types"), fields = rows("fields"), ctors = rows("ctors");
        auto at = [](const std::vector<int64_t> &r, size_t i) { return i < r.size() ? r[i] : 0; };
        auto letterOfType = [&](int64_t id) {
            if (id < 0 || static_cast<size_t>(id) >= types.size()) {
                return 'O';
            }
            const std::vector<int64_t> &t = types[id];
            if (t.size() < 3) {
                return 'J'; // The runtime's reader of the table takes so short a row for the type Int.
            }
            if (t[1] != 0) {
                return 'O';
            }
            return t[2] == 0 ? 'J' : t[2] == 1 ? 'D' : t[2] == 2 ? 'C' : 'O';
        };
        auto fieldLetters = [&](int64_t first, int64_t count) {
            std::string l;
            for (int64_t f = first; f < first + count; ++f) {
                l += (f >= 0 && static_cast<size_t>(f) < fields.size()) ? letterOfType(at(fields[f], 1)) : 'O';
            }
            return l;
        };
        for (const std::vector<int64_t> &t : types) {
            int64_t kind = at(t, 1);
            if (kind == 3) {
                add(true, fieldLetters(at(t, 2), at(t, 3)));
            } else if (kind == 4 || kind == 7 || kind == 9) {
                for (int64_t c = at(t, 2); c < at(t, 2) + at(t, 3); ++c) {
                    if (c >= 0 && static_cast<size_t>(c) < ctors.size()) {
                        add(false, fieldLetters(at(ctors[c], 2), at(ctors[c], 3)));
                    }
                }
            }
        }
    }
    module.walk([&](mlir::Operation *op) {
        llvm::StringRef n = op->getName().getStringRef();
        if (n == "eco.construct.record") {
            add(true, operandLetters(op));
        } else if (n == "eco.construct.custom" || n == "eco.make.custom") {
            add(false, operandLetters(op));
        } else if (n == "eco.project.record") {
            add(true, layoutLetters(op));
        } else if (n == "eco.project.custom") {
            add(false, layoutLetters(op));
        }
    });
    return {keys.begin(), keys.end()};
}

std::string emitShapeClass(ModuleBuilder &builder, const std::string &key, bool open) {
    bool record = key[0] == 'R';
    std::string letters = key.substr(2);
    std::string cls = shapeClass(record, letters);
    const char *base = record ? RecordBase : CustomBase;
    std::unique_ptr<ClassBuilder> cw_owner = builder.newClass(cls);
    ClassBuilder &cw = *cw_owner;
    cw.setSuperName(base);
    if (open) {
        cw.setAccess(Acc::Public | Acc::Super);
    }
    cw.setSourceFile("eco-shapes");
    size_t n = letters.size();
    for (size_t i = 0; i < n; ++i) {
        if (Status s = cw.addField(Acc::Public | Acc::Final, "f" + std::to_string(i), descOf(letters[i])); !s) {
            return "class " + cls + ": " + s.error().message;
        }
    }
    std::string desc = ctorDesc(record, letters);
    size_t first = record ? 0 : 1; // The parameter that is slot 0. A constructor's tag comes before it.

    {
        std::unique_ptr<MethodBuilder> cb_owner = cw.method(Acc::Public, "<init>", desc);
        MethodBuilder &cb = *cb_owner;
        cb.load(cb.self());
        if (!record) {
            cb.load(cb.param(0));
        }
        cb.superInit(base, record ? "()V" : "(I)V");
        cb.store(cb.self());
        for (size_t i = 0; i < n; ++i) {
            cb.load(cb.self());
            cb.load(cb.param(first + i));
            cb.putField(cls, "f" + std::to_string(i), descOf(letters[i]));
        }
        cb.returnValue();
        if (std::string e = addMethod(cw, cb, cls + ".<init>"); !e.empty()) {
            return e;
        }
    }
    {
        std::unique_ptr<MethodBuilder> cb_owner =
            cw.method(Acc::Public | Acc::Static, "create",
                      record ? "([Ljava/lang/Object;)Ljava/lang/Object;" : "(I[Ljava/lang/Object;)Ljava/lang/Object;");
        MethodBuilder &cb = *cb_owner;
        Local arr = cb.param(record ? 0 : 1);
        if (!record) {
            cb.load(cb.param(0));
        }
        for (size_t i = 0; i < n; ++i) {
            cb.load(arr);
            cb.iconst(static_cast<i32>(i));
            cb.op(Op::AALoad);
            unboxSlot(cb, letters[i]);
        }
        cb.newInit(cls, desc);
        cb.returnValue();
        if (std::string e = addMethod(cw, cb, cls + ".create"); !e.empty()) {
            return e;
        }
    }
    {
        std::unique_ptr<MethodBuilder> cb_owner = cw.method(Acc::Public, "arity", "()I");
        MethodBuilder &cb = *cb_owner;
        cb.iconst(static_cast<i32>(n));
        cb.returnValue();
        if (std::string e = addMethod(cw, cb, cls + ".arity"); !e.empty()) {
            return e;
        }
    }
    {
        std::unique_ptr<MethodBuilder> cb_owner = cw.method(Acc::Public, "kind", "(I)I");
        MethodBuilder &cb = *cb_owner;
        std::map<char, Label> by_kind;
        std::vector<std::pair<i32, Label>> cases;
        for (size_t i = 0; i < n; ++i) {
            auto it = by_kind.find(letters[i]);
            if (it == by_kind.end()) {
                it = by_kind.emplace(letters[i], cb.newLabel()).first;
            }
            cases.emplace_back(static_cast<i32>(i), it->second);
        }
        Label dflt = cb.newLabel();
        cb.load(cb.param(0));
        cb.intSwitch(cases, dflt);
        for (auto &[l, label] : by_kind) {
            cb.bind(label);
            cb.iconst(static_cast<i32>(kindOfLetter(l) == SsaKind::I64   ? 1
                                       : kindOfLetter(l) == SsaKind::F64 ? 2
                                       : kindOfLetter(l) == SsaKind::I32 ? 3
                                                                         : 0));
            cb.returnValue();
        }
        cb.bind(dflt);
        throwIndex(cb, cb.param(0));
        if (std::string e = addMethod(cw, cb, cls + ".kind"); !e.empty()) {
            return e;
        }
    }
    {
        std::unique_ptr<MethodBuilder> cb_owner = cw.method(Acc::Public, "get", "(I)Ljava/lang/Object;");
        MethodBuilder &cb = *cb_owner;
        std::vector<std::pair<i32, Label>> cases;
        for (size_t i = 0; i < n; ++i) {
            cases.emplace_back(static_cast<i32>(i), cb.newLabel());
        }
        Label dflt = cb.newLabel();
        cb.load(cb.param(0));
        cb.intSwitch(cases, dflt);
        for (size_t i = 0; i < n; ++i) {
            cb.bind(cases[i].second);
            cb.load(cb.self());
            cb.getField(cls, "f" + std::to_string(i), descOf(letters[i]));
            boxSlot(cb, letters[i]);
            cb.returnValue();
        }
        cb.bind(dflt);
        throwIndex(cb, cb.param(0));
        if (std::string e = addMethod(cw, cb, cls + ".get"); !e.empty()) {
            return e;
        }
    }
    // A getter that reads slots of one kind without boxing.
    struct Typed {
        char letter;
        const char *name;
        const char *desc;
    };
    for (const Typed &t : {Typed{'J', "getLong", "(I)J"}, Typed{'D', "getDouble", "(I)D"}, Typed{'C', "getChar", "(I)I"}}) {
        if (letters.find(t.letter) == std::string::npos) {
            continue;
        }
        std::unique_ptr<MethodBuilder> cb_owner = cw.method(Acc::Public, t.name, t.desc);
        MethodBuilder &cb = *cb_owner;
        std::vector<std::pair<i32, Label>> cases;
        std::vector<size_t> slots;
        for (size_t i = 0; i < n; ++i) {
            if (letters[i] == t.letter) {
                cases.emplace_back(static_cast<i32>(i), cb.newLabel());
                slots.push_back(i);
            }
        }
        Label dflt = cb.newLabel();
        cb.load(cb.param(0));
        cb.intSwitch(cases, dflt);
        for (size_t k = 0; k < slots.size(); ++k) {
            cb.bind(cases[k].second);
            cb.load(cb.self());
            cb.getField(cls, "f" + std::to_string(slots[k]), descOf(t.letter));
            cb.returnValue();
        }
        cb.bind(dflt);
        cb.load(cb.self());
        cb.load(cb.param(0));
        cb.invokeSpecial(base, t.name, t.desc);
        cb.returnValue();
        if (std::string e = addMethod(cw, cb, cls + "." + t.name); !e.empty()) {
            return e;
        }
    }
    if (Status s = cw.finish(); !s) {
        return "class " + cls + ": " + s.error().message;
    }
    return "";
}

std::string slottedClass(const std::string &letters) { return "eco/program/shapes/Custom" + rle(letters) + "$H"; }

std::vector<std::string> collectSlottedLayouts(mlir::ModuleOp module) {
    std::set<std::string> out;
    module.walk([&](mlir::Operation *op) {
        if (op->getName().getStringRef() == "eco.construct.custom" && op->hasAttr("hash_slot")) {
            std::string letters = operandLetters(op);
            if (!letters.empty() && letters.size() <= MaxTypedArity) {
                out.insert(letters);
            }
        }
    });
    return {out.begin(), out.end()};
}

std::string emitSlottedClass(ModuleBuilder &builder, const std::string &letters) {
    // The interface through which the runtime reads and fills the hash slot.
    constexpr const char *HashSlotI = "eco/runtime/HashSlot";
    std::string cls = slottedClass(letters);
    std::string base = shapeClass(false, letters);
    std::unique_ptr<ClassBuilder> cw_owner = builder.newClass(cls);
    ClassBuilder &cw = *cw_owner;
    cw.setSuperName(base);
    cw.addInterface(HashSlotI);
    cw.setSourceFile("eco-shapes");
    if (Status s = cw.addField(Acc::Public, "hashSlot", "I"); !s) {
        return "class " + cls + ": " + s.error().message;
    }
    std::string desc = ctorDesc(false, letters);
    // The constructor stores nothing in `hashSlot`, because the JVM sets a new object's fields to 0.
    {
        std::unique_ptr<MethodBuilder> cb_owner = cw.method(Acc::Public, "<init>", desc);
        MethodBuilder &cb = *cb_owner;
        cb.load(cb.self());
        for (size_t i = 0; i <= letters.size(); ++i) { // One more than the slots, for the tag.
            cb.load(cb.param(i));
        }
        cb.superInit(base, desc);
        cb.store(cb.self());
        cb.returnValue();
        if (std::string e = addMethod(cw, cb, cls + ".<init>"); !e.empty()) {
            return e;
        }
    }
    {
        std::unique_ptr<MethodBuilder> cb_owner = cw.method(Acc::Public, "getHashSlot", "()I");
        MethodBuilder &cb = *cb_owner;
        cb.load(cb.self());
        cb.getField(cls, "hashSlot", "I");
        cb.returnValue();
        if (std::string e = addMethod(cw, cb, cls + ".getHashSlot"); !e.empty()) {
            return e;
        }
    }
    {
        std::unique_ptr<MethodBuilder> cb_owner = cw.method(Acc::Public, "setHashSlot", "(I)V");
        MethodBuilder &cb = *cb_owner;
        cb.load(cb.self());
        cb.load(cb.param(0));
        cb.putField(cls, "hashSlot", "I");
        cb.returnValue();
        if (std::string e = addMethod(cw, cb, cls + ".setHashSlot"); !e.empty()) {
            return e;
        }
    }
    if (Status s = cw.finish(); !s) {
        return "class " + cls + ": " + s.error().message;
    }
    return "";
}

void emitRegistrations(MethodBuilder &cb, const std::vector<std::string> &keys) {
    for (const std::string &key : keys) {
        bool record = key[0] == 'R';
        cb.ldcString(key);
        cb.ldcMethodHandle(RefKind::InvokeStatic, shapeClass(record, key.substr(2)), "create",
                           record ? "([Ljava/lang/Object;)Ljava/lang/Object;"
                                  : "(I[Ljava/lang/Object;)Ljava/lang/Object;");
        cb.invokeStatic(ShapesC, "register", "(Ljava/lang/String;Ljava/lang/invoke/MethodHandle;)V");
    }
}

} // namespace eco::jvm::shapes
