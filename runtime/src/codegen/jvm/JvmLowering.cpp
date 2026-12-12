//===- JvmLowering.cpp - eco dialect module -> JVM classes ------------------===//

#include "JvmLowering.h"

#include "CodeBuilder.h"
#include "JvmFunction.h"

#include "mlir/IR/BuiltinAttributes.h"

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

// Lowers every program class once with the partition in `syms`. Returns false on an error;
// `pool_overflow` is set when only a constant-pool overflow failed (the caller re-partitions).
bool lowerClasses(const SymbolMap &syms, JvmProgram &out, std::vector<std::string> &errors, bool &pool_overflow) {
    pool_overflow = false;
    bool ok = true;
    for (const std::string &cls : syms.classes) {
        ClassWriter cw(cls);
        cw.setSourceFile("eco-program");
        auto it = syms.members.find(cls);
        for (size_t idx : it->second) {
            const FuncSym &f = syms.funcs[idx];
            if (f.caf) {
                if (Status s = cw.addField(Acc::Private | Acc::Static, f.caf_field, rt::ObjDesc); !s) {
                    errors.push_back("@" + f.name + ": " + s.error().message);
                    ok = false;
                }
            }
            FunctionLowerer fl(syms, cw, f);
            std::string e = fl.run();
            if (!e.empty()) {
                if (e.find("constant pool overflow") != std::string::npos) {
                    pool_overflow = true;
                }
                errors.push_back(e);
                ok = false;
                continue;
            }
            out.methods.push_back(MethodSize{f.name, cls + "." + f.method, fl.codeLength()});
            if (f.needs_entry) {
                if (std::string ee = emitClosureEntry(cw, f); !ee.empty()) {
                    errors.push_back(ee);
                    ok = false;
                }
            }
        }
        Result<std::vector<u8>> bytes = cw.finish();
        if (!bytes) {
            if (bytes.error().message.find("constant pool overflow") != std::string::npos) {
                pool_overflow = true;
            }
            errors.push_back("class " + cls + ": " + bytes.error().message);
            ok = false;
            continue;
        }
        out.classes.emplace_back(cls, std::move(*bytes));
    }
    return ok;
}

} // namespace

bool lowerModule(mlir::ModuleOp module, const JvmLowerOptions &opts, JvmProgram &out,
                 std::vector<std::string> &errors) {
    out = JvmProgram();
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

    // Symbols and classes. A constant-pool overflow re-partitions with a smaller budget.
    JvmLowerOptions o = opts;
    SymbolMap syms;
    for (int attempt = 0;; ++attempt) {
        std::vector<std::string> errs;
        buildSymbolMap(module, o.partition, syms, errs);
        if (!errs.empty() || errors.size() != errors_before) {
            errors.insert(errors.end(), errs.begin(), errs.end());
            return false;
        }
        JvmProgram attempt_out;
        bool overflow = false;
        if (lowerClasses(syms, attempt_out, errs, overflow)) {
            out.classes = std::move(attempt_out.classes);
            out.methods = std::move(attempt_out.methods);
            break;
        }
        if (!overflow || attempt >= 6) {
            errors.insert(errors.end(), errs.begin(), errs.end());
            return false;
        }
        o.partition.pool_budget /= 2;
    }

    // Kernel closure entries.
    if (!syms.kernel_entries.empty()) {
        ClassWriter cw(syms.kernel_entry_class);
        cw.setSourceFile("eco-program");
        for (const std::string &k : syms.kernel_entries) {
            if (std::string e = emitClosureEntry(cw, *syms.lookup(k)); !e.empty()) {
                errors.push_back(e);
            }
        }
        Result<std::vector<u8>> bytes = cw.finish();
        if (!bytes) {
            errors.push_back("class " + syms.kernel_entry_class + ": " + bytes.error().message);
        } else {
            out.classes.emplace_back(syms.kernel_entry_class, std::move(*bytes));
        }
    }

    // Globals class (non-CAF eco.global).
    if (!syms.global_order.empty()) {
        ClassWriter cw(syms.globals_class);
        cw.setSourceFile("eco-program");
        for (const std::string &g : syms.global_order) {
            if (Status st = cw.addField(Acc::Public | Acc::Static, syms.globals.at(g), rt::ObjDesc); !st) {
                errors.push_back("global @" + g + ": " + st.error().message);
            }
        }
        Result<std::vector<u8>> bytes = cw.finish();
        if (!bytes) {
            errors.push_back("class " + syms.globals_class + ": " + bytes.error().message);
        } else {
            out.classes.emplace_back(syms.globals_class, std::move(*bytes));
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
        ClassWriter cw(opts.main_class);
        cw.setSourceFile("eco-program");
        // <clinit>: TypeTable.register(chunks), before any code can print (type-table-format.md).
        {
            CodeBuilder cb(cw, Acc::Static, "<clinit>", "()V");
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
            CodeBuilder cb(cw, Acc::Public | Acc::Static, "main", "([Ljava/lang/String;)V");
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
        Result<std::vector<u8>> bytes = cw.finish();
        if (!bytes) {
            errors.push_back("class " + opts.main_class + ": " + bytes.error().message);
            return false;
        }
        out.classes.emplace_back(opts.main_class, std::move(*bytes));
    }
    out.symbol_map = symbolMapText(syms);
    return errors.size() == errors_before;
}

} // namespace eco::jvm
