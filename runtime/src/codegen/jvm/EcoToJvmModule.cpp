//===- EcoToJvmModule.cpp - eco dialect module -> JVM classes ------------------===//

#include "EcoToJvmModule.h"

#include "CodeBuilder.h"
#include "JvmSsaBuilder.h"
#include "EcoToJvmClosures.h"
#include "EcoToJvmEquality.h"
#include "EcoToJvmFunction.h"
#include "EcoToJvmShapes.h"

#include "mlir/IR/BuiltinAttributes.h"

#include <algorithm>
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
        auto it = syms.members.find(cls);
        for (size_t idx : it->second) {
            const FuncSym &f = syms.funcs[idx];
            if (f.caf) {
                if (Status s = cw.addField(Acc::Private | Acc::Static, f.caf_field, rt::ObjDesc); !s) {
                    errors.push_back("@" + f.name + ": " + s.error().message);
                    ok = false;
                }
            }
            FunctionConverter fc(syms, plan, cw, f, lits, &eqs);
            if (std::string e = fc.run(); !e.empty()) {
                errors.push_back(e);
                ok = false;
                continue;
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
    // The module's layout classes (shapes.md §5), needed by the equality plan and emitted below.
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
        // The closure classes and every closure site's form (closures.md), before any function.
        if (!plan.build(module, syms, opts.partition.package, errs)) {
            errors.insert(errors.end(), errs.begin(), errs.end());
            return false;
        }
        if (!convertClasses(syms, plan, eqs, opts, builder, errs)) {
            errors.insert(errors.end(), errs.begin(), errs.end());
            return false;
        }
    }

    // Closure classes (closures.md §3-§5): eco/program/Fn, one class per closure key, typed PAPs.
    if (std::string e = plan.emitClasses(builder); !e.empty()) {
        errors.push_back(e);
        return false;
    }

    // Shape classes (shapes.md §5): one per narrow record/constructor layout of the module, in key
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
        // <clinit>: the shape classes' registration (shapes.md §5.3), before anything can build a
        // shape; then TypeTable.register(chunks), before any code can print (type-table-format.md).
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
