//===- JvmEmitter.cpp - stack-form `jvm` classes to class files -------------===//
//
// See JvmEmitter.h. Each op maps to exactly one CodeBuilder call (the table in
// README.md, "Emitter contract"); jvm.fallthrough maps to none.
//
//===----------------------------------------------------------------------===//

#include "JvmEmitter.h"

#include "CodeBuilder.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/TypeSwitch.h"
#include "llvm/Support/raw_ostream.h"

using namespace mlir;

namespace eco::jvm::ir {

namespace {

std::string_view sv(llvm::StringRef s) { return std::string_view(s.data(), s.size()); }

jvm::Cond toCond(Cond c) {
    switch (c) {
    case Cond::eq:
        return jvm::Cond::Eq;
    case Cond::ne:
        return jvm::Cond::Ne;
    case Cond::lt:
        return jvm::Cond::Lt;
    case Cond::ge:
        return jvm::Cond::Ge;
    case Cond::gt:
        return jvm::Cond::Gt;
    case Cond::le:
        return jvm::Cond::Le;
    }
    return jvm::Cond::Eq;
}

// The CodeBuilder element of a primitive array type.
ArrayElem arrayElem(Type e) {
    if (e.isSignlessInteger(1)) {
        return ArrayElem::Boolean;
    }
    if (e.isUnsignedInteger(16)) {
        return ArrayElem::Char;
    }
    if (e.isF32()) {
        return ArrayElem::Float;
    }
    if (e.isF64()) {
        return ArrayElem::Double;
    }
    if (e.isSignlessInteger(8)) {
        return ArrayElem::Byte;
    }
    if (e.isSignlessInteger(16)) {
        return ArrayElem::Short;
    }
    if (e.isSignlessInteger(32)) {
        return ArrayElem::Int;
    }
    return ArrayElem::Long;
}

bool isCategory2(Type t) { return t.isSignlessInteger(64) || t.isF64(); }

// "file:line:col" of an op, for error messages.
std::string where(Operation *op) {
    if (auto flc = op->getLoc()->findInstanceOf<FileLineColLoc>()) {
        return flc.getFilename().str() + ":" + std::to_string(flc.getLine()) + ":" + std::to_string(flc.getColumn());
    }
    std::string s;
    llvm::raw_string_ostream os(s);
    op->getLoc().print(os);
    return s;
}

/**
 * Emits one stack-form method body through a CodeBuilder.
 */
class MethodEmitter {
public:
    MethodEmitter(ClassWriter &cw, MethodOp m)
        : method(m), cb(cw, static_cast<u16>(m.getAccess()), sv(m.getSymName()), sv(m.getDescriptor())) {}

    // Emits the body; returns the method or CodeBuilder's error (with the failing op's location).
    Result<MethodInfo> run() {
        declareLocals();
        Region &body = method.getBody();
        for (Block &b : body) {
            if (!b.isEntryBlock()) {
                labels[&b] = cb.newLabel();
            }
        }
        for (Block &b : body) {
            if (!b.isEntryBlock()) {
                cb.bind(labels[&b]);
            }
            for (Operation &op : b) {
                emit(op);
                if (!unsupported.empty()) {
                    return Error{"method " + cb.methodLabel() + ": op '" + unsupported + "' has no encoding [at " +
                                 where(&op) + "]"};
                }
                if (cb.hasError()) {
                    auto r = cb.finish(); // Returns the sticky error.
                    return Error{r.error().message + " [at " + where(&op) + "]"};
                }
            }
        }
        return cb.finish();
    }

private:
    // One Local handle per entry of the `locals` table: the receiver and parameters are the
    // builder's own, the rest are declared in table order (which fixes their slots).
    void declareLocals() {
        ArrayAttr table = *method.getLocals();
        size_t fixed = 0;
        if (!method.isStatic()) {
            locals.push_back(cb.thisLocal());
            fixed = 1;
        }
        for (size_t i = 0; i < cb.paramCount(); ++i) {
            locals.push_back(cb.param(i));
        }
        fixed += cb.paramCount();
        for (size_t i = fixed; i < table.size(); ++i) {
            Type t = cast<TypeAttr>(table[i]).getValue();
            JType jt = *computationalType(t);
            locals.push_back(jt == JType::Ref ? cb.newLocal(jt, classConstantOf(t)) : cb.newLocal(jt));
        }
    }

    Local local(uint32_t index) { return index < locals.size() ? locals[index] : Local{}; }

    static std::pair<std::string_view, std::string_view> member(SymbolRefAttr r) {
        return {sv(r.getRootReference().getValue()), sv(r.getLeafReference().getValue())};
    }

    // The one CodeBuilder call of `op`.
    void emit(Operation &op) {
        if (auto s = dyn_cast<SimpleInsn>(op)) {
            cb.op(s.cbOp());
            return;
        }
        llvm::TypeSwitch<Operation *>(&op)
            // Constants.
            .Case([&](IConstOp c) { cb.iconst(static_cast<i32>(c.getValue())); })
            .Case([&](LConstOp c) { cb.lconst(static_cast<i64>(c.getValue())); })
            .Case([&](FConstOp c) { cb.fconst(c.getValue().convertToFloat()); })
            .Case([&](DConstOp c) { cb.dconst(c.getValue().convertToDouble()); })
            .Case([&](AConstNullOp) { cb.aconstNull(); })
            .Case([&](LdcStringOp c) { cb.ldcString(sv(c.getValue())); })
            .Case([&](LdcClassOp c) { cb.ldcClass(classConstantOf(c.getTarget())); })
            .Case([&](LdcMethodHandleOp c) {
                auto [o, n] = member(c.getTarget());
                cb.ldcMethodHandle(static_cast<jvm::RefKind>(static_cast<int>(c.getKind())), o, n, sv(c.getDescriptor()), c.getItf());
            })
            .Case([&](LdcMethodTypeOp c) { cb.ldcMethodType(sv(c.getDescriptor())); })
            // Locals and the operand stack.
            .Case([&](LoadOp l) { cb.load(local(l.getLocal())); })
            .Case([&](StoreOp s) { cb.store(local(s.getLocal())); })
            .Case([&](IIncOp i) { cb.iinc(local(i.getLocal()), static_cast<i32>(i.getDelta())); })
            .Case([&](DupOp d) { isCategory2(d.getX().getType()) ? cb.dup2() : cb.dup(); })
            .Case([&](Dup2Op) { cb.dup2(); })
            .Case([&](DupX1Op) { cb.dupX1(); })
            .Case([&](SwapOp) { cb.swap(); })
            .Case([&](PopOp p) { isCategory2(p.getX().getType()) ? cb.pop2() : cb.pop(); })
            .Case([&](Pop2Op) { cb.pop2(); })
            // Fields and methods.
            .Case([&](GetStaticOp g) {
                auto [o, n] = member(g.getField());
                cb.getStatic(o, n, sv(g.getDescriptor()));
            })
            .Case([&](PutStaticOp g) {
                auto [o, n] = member(g.getField());
                cb.putStatic(o, n, sv(g.getDescriptor()));
            })
            .Case([&](GetFieldOp g) {
                auto [o, n] = member(g.getField());
                cb.getField(o, n, sv(g.getDescriptor()));
            })
            .Case([&](PutFieldOp g) {
                auto [o, n] = member(g.getField());
                cb.putField(o, n, sv(g.getDescriptor()));
            })
            .Case([&](InvokeStaticOp c) {
                auto [o, n] = member(c.getCallee());
                cb.invokeStatic(o, n, sv(c.getDescriptor()), c.getItf());
            })
            .Case([&](InvokeVirtualOp c) {
                auto [o, n] = member(c.getCallee());
                cb.invokeVirtual(o, n, sv(c.getDescriptor()));
            })
            .Case([&](InvokeSpecialOp c) {
                auto [o, n] = member(c.getCallee());
                cb.invokeSpecial(o, n, sv(c.getDescriptor()), c.getItf());
            })
            .Case([&](InvokeInterfaceOp c) {
                auto [o, n] = member(c.getCallee());
                cb.invokeInterface(o, n, sv(c.getDescriptor()));
            })
            .Case([&](InvokeSpecialInitOp c) {
                auto [o, n] = member(c.getCtor());
                cb.invokeSpecial(o, n, sv(c.getDescriptor()));
            })
            // Objects and arrays.
            .Case([&](NewOp n) { cb.newObject(sv(n.getType().getClassName())); })
            .Case([&](CheckCastOp c) { cb.checkcast(classConstantOf(c.getType())); })
            .Case([&](InstanceOfOp i) { cb.instanceOf(classConstantOf(i.getTarget())); })
            .Case([&](ANewArrayOp a) { cb.anewarray(classConstantOf(cast<ArrayType>(a.getType()).getElementType())); })
            .Case([&](NewArrayOp a) { cb.newArray(arrayElem(cast<ArrayType>(a.getType()).getElementType())); })
            // Control flow.
            .Case([&](GotoOp g) { cb.goTo(labels[g.getDest()]); })
            .Case([&](FallthroughOp) {}) // Encodes to nothing: the next block follows.
            .Case([&](IfOp c) { cb.ifZero(toCond(c.getCond()), labels[c.getTaken()]); })
            .Case([&](IfICmpOp c) { cb.ifICmp(toCond(c.getCond()), labels[c.getTaken()]); })
            .Case([&](IfACmpOp c) { cb.ifACmp(toCond(c.getCond()), labels[c.getTaken()]); })
            .Case([&](IfNullOp c) { cb.ifNull(labels[c.getTaken()]); })
            .Case([&](IfNonNullOp c) { cb.ifNonNull(labels[c.getTaken()]); })
            .Case([&](TableSwitchOp s) {
                std::vector<Label> targets;
                targets.reserve(s.getTargets().size());
                for (Block *t : s.getTargets()) {
                    targets.push_back(labels[t]);
                }
                cb.tableSwitch(static_cast<i32>(s.getLow()), targets, labels[s.getDefaultDest()]);
            })
            .Case([&](LookupSwitchOp s) {
                std::vector<std::pair<i32, Label>> cases;
                cases.reserve(s.getTargets().size());
                for (auto [k, t] : llvm::zip(s.getKeys(), s.getTargets())) {
                    cases.emplace_back(k, labels[t]);
                }
                cb.lookupSwitch(std::move(cases), labels[s.getDefaultDest()]);
            })
            .Case([&](ReturnOp) { cb.returnValue(); })
            .Case([&](AThrowOp) { cb.athrow(); })
            .Default([&](Operation *o) { unsupported = o->getName().getStringRef().str(); });
    }

    MethodOp method;                        // The method being emitted.
    CodeBuilder cb;                         // Its builder.
    std::vector<Local> locals;              // Handles by `locals` table index.
    llvm::DenseMap<Block *, Label> labels;  // A label per non-entry block.
    std::string unsupported;                // Name of an op without an encoding, if any.
};

} // namespace

Result<EmittedClass> emitClass(ClassOp cls) {
    EmittedClass out;
    out.name = cls.getSymName().str();
    ClassWriter cw(sv(cls.getSymName()), sv(cls.getSuperName()), static_cast<u16>(cls.getAccess()));
    for (Attribute i : cls.getInterfaces()) {
        cw.addInterface(sv(cast<StringAttr>(i).getValue()));
    }
    if (auto sf = cls.getSourceFile()) {
        cw.setSourceFile(sv(*sf));
    }
    for (Operation &member : cls.getMembers()) {
        if (auto f = dyn_cast<FieldOp>(member)) {
            if (Status s = cw.addField(static_cast<u16>(f.getAccess()), sv(f.getSymName()), sv(f.getDescriptor())); !s) {
                return Error{"class " + out.name + ": " + s.error().message};
            }
            continue;
        }
        auto m = cast<MethodOp>(member);
        u16 access = static_cast<u16>(m.getAccess());
        if (m.getBody().empty()) {
            if (Status s = cw.addAbstractMethod(access, sv(m.getSymName()), sv(m.getDescriptor())); !s) {
                return Error{"class " + out.name + ": " + s.error().message};
            }
            out.methods.push_back(EmittedMethod{m.getSymName().str(), m.getDescriptor().str(), 0});
            continue;
        }
        if (!m.isStackForm()) {
            return Error{"method " + out.name + "." + m.getSymName().str() + m.getDescriptor().str() +
                         ": the emitter takes stack form only (this method is in SSA form; run jvm-stackify)"};
        }
        MethodEmitter me(cw, m);
        Result<MethodInfo> info = me.run();
        if (!info) {
            return info.error();
        }
        out.methods.push_back(EmittedMethod{m.getSymName().str(), m.getDescriptor().str(), info->code_length});
        if (Status s = cw.addMethod(std::move(*info)); !s) {
            return Error{"class " + out.name + ": " + s.error().message};
        }
    }
    Result<std::vector<u8>> bytes = cw.finish();
    if (!bytes) {
        return Error{"class " + out.name + ": " + bytes.error().message};
    }
    out.bytes = std::move(*bytes);
    return out;
}

Result<u32> methodCodeLength(MethodOp m, llvm::StringRef class_name) {
    ClassWriter cw(sv(class_name));
    for (int i = 0; i < 256; ++i) {
        cw.pool().utf8("\x01pad" + std::to_string(i)); // Utf8 entries: no ldc can name them.
    }
    MethodEmitter me(cw, m);
    Result<MethodInfo> info = me.run();
    if (!info) {
        return info.error();
    }
    return info->code_length;
}

bool emitModule(ModuleOp module, llvm::function_ref<bool(EmittedClass &&)> sink, std::vector<std::string> &errors,
                bool erase_emitted) {
    bool ok = true;
    for (auto cls : llvm::make_early_inc_range(module.getOps<ClassOp>())) {
        Result<EmittedClass> c = emitClass(cls);
        if (erase_emitted) {
            cls.erase();
        }
        if (!c) {
            errors.push_back(c.error().message);
            ok = false;
            continue;
        }
        if (!sink(std::move(*c))) {
            return false;
        }
    }
    return ok;
}

} // namespace eco::jvm::ir
