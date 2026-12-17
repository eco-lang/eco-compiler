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

// Function attributes the lowering knows; any other is reported once as a warning.
bool knownFuncAttr(llvm::StringRef n) {
    static const char *known[] = {
        "sym_name", "function_type", "sym_visibility", "arg_attrs", "res_attrs", "is_kernel",
        "eco.logical_param_types", "eco.logical_result_types", "eco.caf_memo", "eco.shadow_roots",
        "eco.gc_leaf",
        "eco.list_chunks", // Lists are plain Cons on the JVM; the templates do not need it.
        "eco.flags_type", "eco.flags_schema",
    };
    for (const char *k : known) {
        if (n == k) {
            return true;
        }
    }
    return false;
}

// ----- Template outlining (JVM_CGEN_014) -----

// An upper bound of the bytecode bytes of an SSA-form method once in stack form (every op at its longest
// encoding with a wide load per operand, a wide store per result, a parallel copy per goto operand, a
// default-initialised local per value, branch relaxation): a method within the budget by this bound is
// not measured.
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

// The bytecode bytes of member `i` of `cw` (an SSA-form method) in stack form, at least its length in its
// class (methodCodeLength on a stackified copy, before jvm-peephole, which only removes code); SIZE_MAX
// when it cannot be measured.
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

// Converts every program class with the partition in `syms`. Returns false on an error.
bool convertClasses(const SymbolMap &syms, const closures::ClosurePlan &plan, const equality::EqPlan &eqs,
                    const ConvertOptions &opts, ModuleBuilder &builder, std::vector<std::string> &errors) {
    bool ok = true;
    for (const std::string &cls : syms.classes) {
        std::unique_ptr<ClassBuilder> cw_owner = builder.newClass(cls);
        ClassBuilder &cw = *cw_owner;
        cw.setSourceFile("eco-program");
        ClassLiterals lits;
        lits.cls = cls;
        FunctionConverter::OutlineState outline; // The class's template helpers (JVM_CGEN_014).
        auto it = syms.members.find(cls);
        for (size_t idx : it->second) {
            const FuncSym &f = syms.funcs[idx];
            if (f.caf) {
                // A scalar CAF's field has its result's type, with a boolean flag beside it.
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
            // Template outlining (JVM_CGEN_014): converted with its templates inline; when that method is
            // over the budget, converted again with its mapN and filter_map instances outlined, then with
            // every outlinable instance outlined, keeping the first form within the budget, else the inline
            // form (outlining cannot make it fit: it is left as it is).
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
                // The function's own method comes after its new helpers.
                last_size = measuredSize(cw, cw.memberCount() - 1, cls);
                fits = last_size <= budget;
                if (debug) {
                    llvm::errs() << "[outline] " << cls << "." << f.method << ": " << inline_size << " bytes inline, "
                                 << last_size << " with " << out2 << " of " << (inl2 + out2)
                                 << " templates outlined (level " << level << ")\n";
                }
                if (inl2 == 0) {
                    break; // Nothing left inline: level 2 would convert the same.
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

    // Top-level ops.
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
            // @__eco_register_ports (flags, effect managers) is lowered like any other function: its
            // kernel calls bind to eco.kernel.elm, and a kernel the JVM does not provide (a port
            // registration, say) is a link error naming the method when it runs.
        } else if (n == "eco.global") {
            // Checked by buildSymbolMap.
        } else if (n == "eco.type_table") {
            if (type_table) {
                errors.push_back("more than one eco.type_table in the module");
            }
            type_table = &op;
        } else {
            errors.push_back("unsupported top-level op '" + n.str() + "'");
        }
    }

    // Symbols and classes.
    SymbolMap syms;
    closures::ClosurePlan plan;
    // The module's layout classes (values-and-shapes.md §2.4), needed by the equality plan and emitted below.
    std::vector<std::string> shape_keys = shapes::collectLayoutKeys(module);
    // Typed equality (H14 stage 2): the eq$ methods the module's typed eco.value.eq sites call.
    equality::EqPlan eqs;
    eqs.build(module, opts.partition.package, shape_keys);
    {
        std::vector<std::string> errs;
        buildSymbolMap(module, opts.partition, syms, errs);
        if (!errs.empty() || errors.size() != errors_before) {
            errors.insert(errors.end(), errs.begin(), errs.end());
            return false;
        }
        // The closure classes and every closure site's form (closures-and-calls.md), before any function.
        if (!plan.build(module, syms, opts.partition.package, errs)) {
            errors.insert(errors.end(), errs.begin(), errs.end());
            return false;
        }
        if (!convertClasses(syms, plan, eqs, opts, builder, errs)) {
            errors.insert(errors.end(), errs.begin(), errs.end());
            return false;
        }
    }

    // Closure classes (closures-and-calls.md §5, §7): eco/program/Fn, one class per closure key, typed PAPs.
    if (std::string e = plan.emitClasses(builder); !e.empty()) {
        errors.push_back(e);
        return false;
    }

    // Shape classes (values-and-shapes.md §2.4): one per narrow record/constructor layout of the module, in key
    // order.
    // A layout built with hash_slot also gets its hash-slotted subclass <Layout>$H, and its own
    // class (when the program makes it) is then not final.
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

    // The typed equality class <pkg>Eq (none when no eco.value.eq carries a type_id).
    if (std::string e = eqs.emitClass(builder); !e.empty()) {
        errors.push_back(e);
        return false;
    }

    // Globals class (non-CAF eco.global).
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

    // Main class. Compiler output's @main returns !eco.value; a hand-written fixture's may return a
    // primitive or nothing, which, as natively, is ignored (EcoMain.run adapts the handle to
    // ()Object: a primitive is boxed, void gives null).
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
        // <clinit>: the shape classes' registration (values-and-shapes.md §3.2), before anything can build a
        // shape; then TypeTable.register(chunks), before any code can print (lowering.md §5).
        {
            std::unique_ptr<MethodBuilder> cb_owner = cw.method(Acc::Static, "<clinit>", "()V");
            MethodBuilder &cb = *cb_owner;
            shapes::emitRegistrations(cb, shape_keys);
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
        // main(String[]): EcoMain.run(handle to @main, args).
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
