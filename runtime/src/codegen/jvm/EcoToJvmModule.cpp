//===- EcoToJvmModule.cpp - eco dialect module -> JVM classes ------------------===//

#include "EcoToJvmModule.h"

#include "CodeBuilder.h"
#include "JvmSsaBuilder.h"
#include "EcoToJvmClosures.h"
#include "EcoToJvmEquality.h"
#include "EcoToJvmFunction.h"
#include "EcoToJvmShapes.h"

#include "dialect/JvmEmitter.h"
#include "dialect/JvmStackify.h"

#include "mlir/IR/BuiltinAttributes.h"
#include "mlir/IR/OwningOpRef.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <cstdlib>
#include <set>

namespace eco::jvm {

namespace {

/// Returns whether `n` is a function attribute that the JVM lowering expects. It uses some of these and has no need of
/// the others.
bool knownFuncAttr(llvm::StringRef n) {
    static const char *known[] = {
        "sym_name", "function_type", "sym_visibility", "arg_attrs", "res_attrs", "is_kernel",
        "eco.logical_param_types", "eco.logical_result_types", "eco.caf_memo", "eco.shadow_roots",
        "eco.gc_leaf",
        "eco.list_chunks", // Not used: it turns on chunked lists in the native lowering.
        "eco.flags_type", "eco.flags_schema",
        "eco.ordinary_maybes", // Not used: every `Maybe` in the ordinary form is what the JVM's kernels take.
    };
    for (const char *k : known) {
        if (n == k) {
            return true;
        }
    }
    return false;
}

// ----- Template outlining -----

/// Returns a generous estimate of how many bytes of bytecode the SSA-form method `m` will take.
///
/// It is much cheaper than `measuredSize`, and serves to leave alone the many methods that are clearly small enough.
/// Each op is charged for a long encoding, a load of each operand, a store of each result with an initial value for
/// its local, and a long branch to each successor. It is meant to be no less than the real size. If it were less, a
/// method over the budget could be left with its templates in place, which would make the program slower but not
/// wrong.
size_t sizeBound(ir::MethodOp m) {
    size_t b = 16;
    m.walk([&](mlir::Operation *op) {
        b += 13 + 12 * op->getNumOperands() + 9 * op->getNumResults() + 8 * op->getNumSuccessors();
        if (auto g = mlir::dyn_cast<ir::GotoOp>(op)) {
            b += 8 * g.getDestOperands().size();
        }
    });
    for (mlir::Block &blk : m.getBody()) {
        b += 9 * blk.getNumArguments();
    }
    return b;
}

/// Returns an estimate of how many bytes of bytecode member `i` of `cw`, a method in SSA form, takes, or `SIZE_MAX`
/// if that cannot be measured, for example because it is more than the 65,535 bytes that a JVM method may have. `cls`
/// is the internal name of the class. The method is not changed.
///
/// A copy is brought into stack form and measured by `ir::methodCodeLength`, whose result is a close estimate. The copy
/// has not been through `jvm-peephole`, which normally shortens a method but can lengthen one. If the copy cannot be
/// brought into stack form, that is also reported as an MLIR error on it.
size_t measuredSize(ClassBuilder &cw, size_t i, llvm::StringRef cls) {
    auto m = mlir::dyn_cast_or_null<ir::MethodOp>(cw.member(i));
    if (!m) {
        return SIZE_MAX;
    }
    mlir::OwningOpRef<ir::MethodOp> copy(mlir::cast<ir::MethodOp>(m->clone()));
    if (mlir::failed(ir::stackifyMethod(*copy))) {
        return SIZE_MAX;
    }
    Result<u32> len = ir::methodCodeLength(*copy, cls);
    return len ? *len : SIZE_MAX;
}

/// Makes the program classes of `syms`, with their methods, the fields of CAFs (JvmSymbols.h) and the String literals.
///
/// A function is converted with its list templates expanded in place. If that expands at least one template and the
/// method is over `opts.arm_budget`, the function is converted again at outlining level 1
/// (`FunctionConverter::setOutline`), and at level 2 if the method is still over the budget and still has a template
/// expanded in it. A budget of 0 turns this off. The first form whose own method is within the budget is kept. Its
/// helpers are not measured. If there is none, and there has been no error so far, the function is converted once
/// more with the templates in place.
///
/// Returns whether it succeeded, and adds a message to `errors` for each error. An error in one function does not stop
/// the conversion of the others.
bool convertClasses(const SymbolMap &syms, const closures::ClosurePlan &plan, const equality::EqPlan &eqs,
                    const ConvertOptions &opts, ModuleBuilder &builder, std::vector<std::string> &errors) {
    bool ok = true;
    for (const std::string &cls : syms.classes) {
        std::unique_ptr<ClassBuilder> cw_owner = builder.newClass(cls);
        ClassBuilder &cw = *cw_owner;
        cw.setSourceFile("eco-program");
        ClassLiterals lits;
        lits.cls = cls;
        FunctionConverter::OutlineState outline; // Shared by the class's functions, which can share helpers.
        auto it = syms.members.find(cls);
        for (size_t idx : it->second) {
            const FuncSym &f = syms.funcs[idx];
            if (f.caf) {
                const char *desc = f.caf_scalar ? descOf(f.results[0]) : rt::ObjDesc;
                if (Status s = cw.addField(Acc::Private | Acc::Static, f.caf_field, desc); !s) {
                    errors.push_back("@" + f.name + ": " + s.error().message);
                    ok = false;
                }
                if (f.caf_scalar) {
                    if (Status s = cw.addField(Acc::Private | Acc::Static, f.caf_flag, "Z"); !s) {
                        errors.push_back("@" + f.name + ": " + s.error().message);
                        ok = false;
                    }
                }
            }
            // Everything that converting the function adds comes after the first `before` members, so an attempt is
            // undone by cutting the class back to them and restoring `outline`, which must describe only helpers that
            // are in the class. Literals that an attempt added to `lits` stay.
            size_t before = cw.memberCount();
            FunctionConverter::OutlineState saved = outline;
            auto convert = [&](int level) {
                FunctionConverter fc(syms, plan, cw, f, lits, &eqs);
                fc.setOutline(level, &outline);
                std::string e = fc.run();
                return std::make_tuple(e, fc.inlineTemplates(), fc.outlinedTemplates());
            };
            auto [e, inlined, outlined] = convert(0);
            if (!e.empty()) {
                errors.push_back(e);
                ok = false;
                continue;
            }
            (void)outlined;
            size_t budget = opts.arm_budget;
            if (budget == 0 || inlined == 0 || cw.memberCount() != before + 1) {
                continue;
            }
            auto self = mlir::dyn_cast_or_null<ir::MethodOp>(cw.member(before));
            if (!self || sizeBound(self) <= budget) {
                continue;
            }
            size_t inline_size = measuredSize(cw, before, cls);
            if (inline_size <= budget) {
                continue;
            }
            static const bool debug = std::getenv("ECO_JVM_OUTLINE_DEBUG") != nullptr;
            bool fits = false;
            size_t last_size = inline_size;
            for (int level = 1; level <= 2 && !fits; ++level) {
                cw.truncateMembers(before);
                outline = saved;
                auto [e2, inl2, out2] = convert(level);
                if (!e2.empty()) {
                    errors.push_back(e2);
                    ok = false;
                    break;
                }
                if (out2 == 0) {
                    continue;
                }
                // The function's own method is added last, after any new helpers.
                last_size = measuredSize(cw, cw.memberCount() - 1, cls);
                fits = last_size <= budget;
                if (debug) {
                    llvm::errs() << "[outline] " << cls << "." << f.method << ": " << inline_size << " bytes inline, "
                                 << last_size << " with " << out2 << " of " << (inl2 + out2)
                                 << " templates outlined (level " << level << ")\n";
                }
                if (inl2 == 0) {
                    break; // No template is expanded in the method now, so level 2 would give the same.
                }
            }
            if (!fits && debug) {
                llvm::errs() << "[outline] " << cls << "." << f.method << ": " << inline_size
                             << " bytes inline, left as it is (outlined: " << last_size << ")\n";
            }
            if (!fits && ok) {
                cw.truncateMembers(before);
                outline = saved;
                auto [e3, inl3, out3] = convert(0);
                if (!e3.empty()) {
                    errors.push_back(e3);
                    ok = false;
                }
            }
        }
        if (std::string e = emitClassLiterals(cw, lits, opts.literal_split_bytes); !e.empty()) {
            errors.push_back(e);
            ok = false;
        }
        if (Status s = cw.finish(); !s) {
            errors.push_back("class " + cls + ": " + s.error().message);
            ok = false;
        }
    }
    return ok;
}

} // namespace

bool convertModule(mlir::ModuleOp module, const ConvertOptions &opts, ModuleBuilder &builder, ConvertedProgram &out,
                   std::vector<std::string> &errors) {
    out = ConvertedProgram();
    size_t errors_before = errors.size();

    mlir::Operation *type_table = nullptr;
    std::set<std::string> warned;
    for (mlir::Operation &op : module.getBody()->getOperations()) {
        llvm::StringRef n = op.getName().getStringRef();
        if (n == "func.func") {
            for (mlir::NamedAttribute a : op.getAttrs()) {
                llvm::StringRef an = a.getName().getValue();
                if (!knownFuncAttr(an) && warned.insert(an.str()).second) {
                    out.warnings.push_back("ignoring unknown function attribute '" + an.str() + "'");
                }
            }
            // No function is special here, not even @__eco_register_ports, which sets up ports and effect managers.
            // Whether the Java method of a kernel function exists is not checked in the conversion. If it does not,
            // the JVM throws a link error, which names the method or its missing class, when a call of it is
            // executed.
        } else if (n == "eco.global") {
            // `buildSymbolMap` checks these.
        } else if (n == "eco.type_table") {
            if (type_table) {
                errors.push_back("more than one eco.type_table in the module");
            }
            type_table = &op;
        } else {
            errors.push_back("unsupported top-level op '" + n.str() + "'");
        }
    }

    SymbolMap syms;
    closures::ClosurePlan plan;
    std::vector<std::string> shape_keys = shapes::collectLayoutKeys(module);
    equality::EqPlan eqs;
    eqs.build(module, opts.partition.package, shape_keys);
    {
        std::vector<std::string> errs;
        buildSymbolMap(module, opts.partition, syms, errs);
        if (!errs.empty() || errors.size() != errors_before) {
            errors.insert(errors.end(), errs.begin(), errs.end());
            return false;
        }
        if (!plan.build(module, syms, opts.partition.package, errs)) {
            errors.insert(errors.end(), errs.begin(), errs.end());
            return false;
        }
        if (!convertClasses(syms, plan, eqs, opts, builder, errs)) {
            errors.insert(errors.end(), errs.begin(), errs.end());
            return false;
        }
    }

    if (std::string e = plan.emitClasses(builder); !e.empty()) {
        errors.push_back(e);
        return false;
    }

    // A constructor layout with a slotted class, the subclass whose objects keep their own hash, has a class that is
    // not final.
    std::vector<std::string> slotted = shapes::collectSlottedLayouts(module);
    for (const std::string &key : shape_keys) {
        bool open = key[0] == 'C' && std::binary_search(slotted.begin(), slotted.end(), key.substr(2));
        if (std::string e = shapes::emitShapeClass(builder, key, open); !e.empty()) {
            errors.push_back(e);
        }
    }
    for (const std::string &letters : slotted) {
        if (std::string e = shapes::emitSlottedClass(builder, letters); !e.empty()) {
            errors.push_back(e);
        }
    }

    if (std::string e = eqs.emitClass(builder); !e.empty()) {
        errors.push_back(e);
        return false;
    }

    if (!syms.global_order.empty()) {
        std::unique_ptr<ClassBuilder> cw_owner = builder.newClass(syms.globals_class);
        ClassBuilder &cw = *cw_owner;
        cw.setSourceFile("eco-program");
        for (const std::string &g : syms.global_order) {
            if (Status st = cw.addField(Acc::Public | Acc::Static, syms.globals.at(g), rt::ObjDesc); !st) {
                errors.push_back("global @" + g + ": " + st.error().message);
            }
        }
        if (Status st = cw.finish(); !st) {
            errors.push_back("class " + syms.globals_class + ": " + st.error().message);
        }
    }

    // The result of @main may be an object, a primitive or absent: `EcoMain.run` adapts the handle, boxing a primitive
    // and taking null for no result.
    const FuncSym *main_fn = syms.lookup("main");
    if (!main_fn || main_fn->kernel || !main_fn->params.empty() || main_fn->results.size() > 1 || main_fn->wide) {
        errors.push_back("the module has no @main() taking no arguments");
        return false;
    }
    std::string payload, err;
    if (!typeTablePayload(type_table, payload, err)) {
        errors.push_back(err);
        return false;
    }
    {
        std::unique_ptr<ClassBuilder> cw_owner = builder.newClass(opts.main_class);
        ClassBuilder &cw = *cw_owner;
        cw.setSourceFile("eco-program");
        // The JVM runs the static initialiser before `main`, and so before any Elm code.
        {
            std::unique_ptr<MethodBuilder> cb_owner = cw.method(Acc::Static, "<clinit>", "()V");
            MethodBuilder &cb = *cb_owner;
            shapes::emitRegistrations(cb, shape_keys);
            // A string constant of a class file can hold no more than 65,535 bytes.
            std::vector<std::string> chunks = splitUtf8(payload, 65535);
            cb.iconst(static_cast<i32>(chunks.size()));
            cb.anewarray(rt::String);
            for (size_t i = 0; i < chunks.size(); ++i) {
                cb.dup();
                cb.iconst(static_cast<i32>(i));
                cb.ldcString(chunks[i]);
                cb.op(Op::AAStore);
            }
            cb.invokeStatic(rt::TypeTable, "register", "([Ljava/lang/String;)V");
            cb.returnValue();
            Result<MethodInfo> m = cb.finish();
            if (!m) {
                errors.push_back("main class <clinit>: " + m.error().message);
                return false;
            }
            (void)cw.addMethod(std::move(*m));
        }
        {
            std::unique_ptr<MethodBuilder> cb_owner = cw.method(Acc::Public | Acc::Static, "main", "([Ljava/lang/String;)V");
            MethodBuilder &cb = *cb_owner;
            cb.ldcMethodHandle(RefKind::InvokeStatic, main_fn->owner, main_fn->method, main_fn->desc);
            cb.load(cb.param(0));
            cb.invokeStatic(rt::EcoMain, "run", "(Ljava/lang/invoke/MethodHandle;[Ljava/lang/String;)V");
            cb.returnValue();
            Result<MethodInfo> m = cb.finish();
            if (!m) {
                errors.push_back("main class main: " + m.error().message);
                return false;
            }
            (void)cw.addMethod(std::move(*m));
        }
        if (Status st = cw.finish(); !st) {
            errors.push_back("class " + opts.main_class + ": " + st.error().message);
            return false;
        }
    }
    out.symbol_map = symbolMapText(syms) + plan.mapText();
    out.closure_stats = plan.statsText() + eqs.statsText();
    return errors.size() == errors_before;
}

} // namespace eco::jvm
