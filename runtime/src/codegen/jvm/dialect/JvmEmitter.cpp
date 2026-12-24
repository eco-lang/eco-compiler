//===- JvmEmitter.cpp - stack-form `jvm` classes to class files -------------===//
//
// `MethodEmitter` writes a method body, and its `emit` holds the table that says
// which `CodeBuilder` call each op becomes. `emitClass` writes the class around the
// methods.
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

/// Returns `s` as the string type that the class-file library takes. The view refers to the characters of `s` and is
/// valid as long as they are.
std::string_view sv(llvm::StringRef s) { return std::string_view(s.data(), s.size()); }

/// Returns the condition of the class-file library that means the same as the dialect's `c`. A number that is no
/// condition gives `Eq`.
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

/// Returns the element type for a newarray instruction that makes an array of `e`, which must be a primitive array
/// element type of the dialect. Any type not listed here, not only `i64`, gives `Long`.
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

/// Returns whether a value of type `t` takes two slots of the operand stack, as a long or a double does.
bool isCategory2(Type t) { return t.isSignlessInteger(64) || t.isF64(); }

/// Returns the location of `op` for an error message: `file:line:col` of the first file position found in the op's
/// location, or, if there is none, the location as MLIR prints it.
std::string where(Operation *op) {
    if (auto flc = op->getLoc()->findInstanceOf<FileLineColLoc>()) {
        return flc.getFilename().str() + ":" + std::to_string(flc.getLine()) + ":" + std::to_string(flc.getColumn());
    }
    std::string s;
    llvm::raw_string_ostream os(s);
    op->getLoc().print(os);
    return s;
}

/// The translation of one method body into bytecode, used for a single call of `run`.
///
/// It refers to the method op and to the `ClassWriter` it was made with, and both must outlive it.
class MethodEmitter {
public:
    /// Prepares to emit `m`, whose constants go into the pool of `cw`. `m` must be verified, in stack form and have a
    /// body.
    MethodEmitter(ClassWriter &cw, MethodOp m)
        : method(m), cb(cw, static_cast<u16>(m.getAccess()), sv(m.getSymName()), sv(m.getDescriptor())) {}

    /// Emits the body and returns the finished method, ready to be added to the `ClassWriter`. May be called once.
    ///
    /// An error that the builder has recorded by the end of an op is returned with that op's location after it. It need
    /// not be the op's fault: too many parameters or locals, for example, are noticed at the first op. An error that
    /// `CodeBuilder::finish` finds, such as too much code, has no location. An op that `emit` does not know is
    /// an error too, with the op's location.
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
                    auto r = cb.finish(); // Returns the error already recorded.
                    return Error{r.error().message + " [at " + where(&op) + "]"};
                }
            }
        }
        return cb.finish();
    }

private:
    /// Fills `locals` with one handle for each entry of the method's `locals` table. The table starts with the
    /// receiver, if there is one, and the parameters, which the builder has already. The rest are declared here in
    /// table order, which decides their slots.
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

    /// Returns the handle for entry `index` of the `locals` table, or, if there is none, an invalid handle, which the
    /// builder reports as an error when it is used.
    Local local(uint32_t index) { return index < locals.size() ? locals[index] : Local{}; }

    /// Splits a reference to a field or method into the internal name of its class and its own name. The views refer to
    /// strings held by the MLIR context and are valid as long as it is.
    static std::pair<std::string_view, std::string_view> member(SymbolRefAttr r) {
        return {sv(r.getRootReference().getValue()), sv(r.getLeafReference().getValue())};
    }

    /// Makes the one builder call that `op` stands for, or none for `jvm.fallthrough`. If `op` is not an instruction
    /// this function knows, sets `unsupported` instead.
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
            .Case([&](FallthroughOp) {}) // The target is the next block, so no code is needed.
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

    MethodOp method;
    CodeBuilder cb;
    std::vector<Local> locals;              ///< By index in the `locals` table.
    llvm::DenseMap<Block *, Label> labels;  ///< For every block but the entry block, which no op may branch to.
    std::string unsupported;                ///< The name of an op that `emit` did not know. Empty if there was none.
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
    // The entries only use up the indices that a short ldc can name. No ldc refers to a Utf8 entry itself.
    for (int i = 0; i < 256; ++i) {
        cw.pool().utf8("\x01pad" + std::to_string(i));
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
