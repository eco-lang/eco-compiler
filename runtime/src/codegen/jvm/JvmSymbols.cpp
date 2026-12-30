//===- JvmSymbols.cpp - Symbol map of the JVM lowering ----------------------===//

#include "JvmSymbols.h"

#include "../dialect/EcoDialect.h"
#include "../dialect/EcoOps.h"

#include "llvm/ADT/StringSet.h"

#include <algorithm>
#include <set>

namespace eco::jvm {

namespace {

/// What the name of a CAF's slot starts with if the CAF returns an object. The rest is the function's symbol.
constexpr llvm::StringLiteral CafPrefix = "__eco_caf$";
/// The same for a CAF whose value is a long, a double or an int. Neither prefix is a prefix of the other.
constexpr llvm::StringLiteral ScalarCafPrefix = "__eco_cafs$";

/// Sets `params`, `results`, `desc` and `wide` of `s` from its `type`, and returns an empty string.
///
/// If the JVM back end does not support the signature, returns a message that names the function by `s.name`. `desc`
/// and `wide` are then unchanged, and `params` and `results` may be incomplete.
std::string signatureOf(FuncSym &s) {
    auto ft = s.type;
    s.params.clear();
    s.results.clear();
    u32 slots = 0;
    for (auto [i, t] : llvm::enumerate(ft.getInputs())) {
        auto k = ssaKind(t);
        if (!k) {
            return "parameter " + std::to_string(i) + " of @" + s.name + " has type " + typeStr(t) +
                   ", which the JVM backend does not support";
        }
        s.params.push_back(*k);
        slots += slotWidth(jtypeOf(*k));
    }
    if (ft.getNumResults() > 1) {
        return "@" + s.name + " has " + std::to_string(ft.getNumResults()) +
               " results; multi-result functions are not supported on the JVM (JVM profile: sretResults=false)";
    }
    for (mlir::Type t : ft.getResults()) {
        auto k = ssaKind(t);
        if (!k) {
            return "the result of @" + s.name + " has type " + typeStr(t) +
                   ", which the JVM backend does not support";
        }
        s.results.push_back(*k);
    }
    std::string res = s.results.empty() ? "V" : descOf(s.results[0]);
    // The JVM allows a static method at most 255 parameter slots.
    s.wide = slots > 255;
    if (s.wide) {
        s.desc = std::string("(") + rt::ObjArrDesc + ")" + res;
    } else {
        s.desc = "(";
        for (SsaKind k : s.params) {
            s.desc += descOf(k);
        }
        s.desc += ")" + res;
    }
    return "";
}

} // namespace

// The module lists are copied in test/scripts/jvm-check-kernel-abi.sh and test/scripts/jvm-e2e/report.js.
// test/scripts/jvm-check-kernel-table.py reads the `Elm_Kernel_` and `Eco_Kernel_` rows below as text, and compares
// their module lists with those copies, with the libraries' sources and with the classes in the runtime jar.
const std::vector<KernelBindingRule> &kernelBindingRules() {
    static const std::vector<KernelBindingRule> rules = {
        // The elm-explorations kernels, one row for each package. They must come before the row for all other
        // Elm_Kernel_ modules, which would match theirs too, and each must list its modules, or it would match all.
        {"Elm_Kernel_", "eco/kernel/explorations/linearalgebra/", "", "", {"MJS"}},
        {"Elm_Kernel_", "eco/kernel/explorations/webgl/", "", "", {"WebGL", "Texture"}},
        {"Elm_Kernel_", "eco/kernel/explorations/test/", "", "", {"Test", "HtmlAsJson"}},
        {"Elm_Kernel_", "eco/kernel/explorations/markdown/", "", "", {"Markdown"}},
        {"Elm_Kernel_", "eco/kernel/explorations/benchmark/", "", "", {"Benchmark"}},
        // The elm/* kernels: every Elm_Kernel_ module that no row above lists.
        {"Elm_Kernel_", "eco/kernel/elm/", "", "", {}},
        // The kernels of eco's own libraries, one row for each library. They share a prefix, so each row lists its
        // modules and there is no row for the rest: a module that no row lists is an error, and is not
        // bound to another library's package.
        {"Eco_Kernel_", "eco/kernel/eco/", "", "", {"Crash", "GC", "Hash", "MVar", "NativeDriver"}},
        {"Eco_Kernel_", "eco/kernel/system/", "", "",
         {"Bitmap", "ChildProcess", "Dom", "FileSystem", "FNV", "HttpServer", "HttpStream", "SeqDictTrie",
          "Socket", "Stream", "System", "Terminal", "Tls", "WebSocket"}},
        {"Eco_Kernel_", "eco/kernel/experimental/", "", "", {"Dynamic", "JsonAuto", "Tensor"}},
        // The kernel of eco/test's worker, in eco-test/package.
        {"Eco_Kernel_", "eco/kernel/test/", "", "", {"TestRunner"}},
        // The functions that register the effect managers of eco/system. The rest of the symbol is the manager's Elm
        // module, with `_` for each `.`.
        {"Eco_System_registerManager_", "", "eco/kernel/system/Managers", "registerManager_", {}},
    };
    return rules;
}

bool isJavaReservedWord(llvm::StringRef n) {
    static const char *reserved[] = {
        "abstract", "assert",     "boolean",   "break",     "byte",     "case",       "catch",
        "char",     "class",      "const",     "continue",  "default",  "do",         "double",
        "else",     "enum",       "extends",   "final",     "finally",  "float",      "for",
        "goto",     "if",         "implements", "import",   "instanceof", "int",      "interface",
        "long",     "native",     "new",       "package",   "private",  "protected",  "public",
        "return",   "short",      "static",    "strictfp",  "super",    "switch",     "synchronized",
        "this",     "throw",      "throws",    "transient", "try",      "void",       "volatile",
        "while",    "_",          "true",      "false",     "null",
    };
    for (const char *r : reserved) {
        if (n == r) {
            return true;
        }
    }
    return false;
}

/// Returns the Java method name for a kernel function called `fname`: the escaped name, with `_` appended if Java
/// reserves it.
static std::string kernelMethodName(llvm::StringRef fname) {
    std::string m = sanitizeMethodName(fname);
    return isJavaReservedWord(m) ? m + "_" : m;
}

std::string bindKernel(llvm::StringRef symbol, std::string &owner, std::string &method) {
    std::string unlistedModule; // The module, if the prefix has rows but none lists it.
    for (const KernelBindingRule &r : kernelBindingRules()) {
        if (!symbol.starts_with(r.prefix)) {
            continue;
        }
        llvm::StringRef rest = symbol.drop_front(r.prefix.size());
        if (!r.fixed_class.empty()) {
            if (rest.empty()) {
                return "kernel @" + symbol.str() + " does not name a function after " + r.prefix;
            }
            owner = r.fixed_class;
            method = kernelMethodName(r.method_prefix + rest.str());
            return "";
        }
        auto [mod, fname] = rest.split('_');
        if (mod.empty() || fname.empty()) {
            return "kernel @" + symbol.str() + " does not name a module and a function";
        }
        if (!r.modules.empty() && std::find(r.modules.begin(), r.modules.end(), mod.str()) == r.modules.end()) {
            unlistedModule = mod.str();
            continue;
        }
        owner = r.package + mod.str();
        method = kernelMethodName(fname);
        return "";
    }
    if (!unlistedModule.empty()) {
        return "kernel @" + symbol.str() + " is not available on the JVM (module " + unlistedModule +
               " is in no row of the kernel binding table)";
    }
    std::string known;
    for (const KernelBindingRule &r : kernelBindingRules()) {
        if (known.find(r.prefix + "*") == std::string::npos) {
            known += (known.empty() ? "" : ", ") + r.prefix + "*";
        }
    }
    return "kernel @" + symbol.str() + " is not available on the JVM (no binding rule for its prefix; bound: " +
           known + ")";
}

const FuncSym *SymbolMap::lookup(llvm::StringRef name) const {
    auto it = index.find(name.str());
    return it == index.end() ? nullptr : &funcs[it->second];
}

std::string sanitizeMethodName(llvm::StringRef symbol) {
    static const char *hex = "0123456789ABCDEF";
    std::string out;
    out.reserve(symbol.size());
    for (char c : symbol) {
        switch (c) {
        case '.':
        case ';':
        case '[':
        case '/':
        case '<':
        case '>':
        case '~': {
            unsigned char u = static_cast<unsigned char>(c);
            out += '~';
            out += hex[u >> 4];
            out += hex[u & 15];
            break;
        }
        default:
            out += c;
        }
    }
    if (out.empty()) {
        out = "~empty";
    }
    return out;
}

void buildSymbolMap(mlir::ModuleOp module, const PartitionOptions &opts, SymbolMap &map,
                    std::vector<std::string> &errors) {
    map = SymbolMap();
    map.globals_class = opts.package + "G";

    // The functions that a slot marks as CAFs. `scalar_caf_slots` is the subset whose slot has the scalar prefix.
    llvm::StringSet<> caf_slots;
    llvm::StringSet<> scalar_caf_slots;
    for (mlir::Operation &op : module.getBody()->getOperations()) {
        if (op.getName().getStringRef() != "eco.global") {
            continue;
        }
        auto name = op.getAttrOfType<mlir::StringAttr>("sym_name");
        if (!name) {
            errors.push_back("eco.global without a name");
            continue;
        }
        bool scalarSlot = name.getValue().starts_with(ScalarCafPrefix);
        if (!scalarSlot && !name.getValue().starts_with(CafPrefix)) {
            // An initializer is ignored, as the native lowering does, which starts every global at 0.
            if (!map.globals.count(name.getValue().str())) {
                map.globals.emplace(name.getValue().str(), sanitizeMethodName(name.getValue()));
                map.global_order.push_back(name.getValue().str());
            }
            continue;
        }
        if (op.getAttr("initializer")) {
            errors.push_back("eco.global @" + name.getValue().str() +
                             " has an initializer, which the JVM backend does not support");
        }
        if (scalarSlot) {
            caf_slots.insert(name.getValue().drop_front(ScalarCafPrefix.size()));
            scalar_caf_slots.insert(name.getValue().drop_front(ScalarCafPrefix.size()));
        } else {
            caf_slots.insert(name.getValue().drop_front(CafPrefix.size()));
        }
    }

    for (auto fn : module.getOps<mlir::func::FuncOp>()) {
        FuncSym s;
        s.name = fn.getSymName().str();
        s.type = fn.getFunctionType();
        s.op = fn;
        s.kernel = fn->hasAttr("is_kernel");
        if (std::string e = signatureOf(s); !e.empty()) {
            errors.push_back(e);
        }
        if (s.kernel) {
            if (std::string e = bindKernel(fn.getSymName(), s.owner, s.method); !e.empty()) {
                errors.push_back(e);
            }
            if (s.wide) {
                errors.push_back("kernel @" + s.name + " takes more than 255 parameter slots");
            }
        } else {
            if (fn.isDeclaration()) {
                errors.push_back("@" + s.name + " is a declaration without a body and not a kernel");
            }
            s.method = sanitizeMethodName(fn.getSymName());
            if (fn->hasAttr("eco.caf_memo") || caf_slots.contains(fn.getSymName())) {
                s.caf = true;
                s.caf_field = s.method + "~caf";
                bool scalarResult = s.results.size() == 1 &&
                                    (s.results[0] == SsaKind::I64 || s.results[0] == SsaKind::F64 ||
                                     s.results[0] == SsaKind::I32);
                if (!s.params.empty() || s.results.size() != 1 ||
                    (s.results[0] != SsaKind::Ref && !scalarResult)) {
                    errors.push_back("eco.caf_memo on @" + s.name +
                                     ", which is not a () -> !eco.value, i64, f64 or i32 thunk");
                } else if (scalarResult != scalar_caf_slots.contains(fn.getSymName()) &&
                           caf_slots.contains(fn.getSymName())) {
                    errors.push_back("CAF thunk @" + s.name + " returns " + typeStr(s.type.getResult(0)) +
                                     " but its slot is @" + (scalarResult ? CafPrefix : ScalarCafPrefix).str() +
                                     s.name + " (a scalar thunk's slot is __eco_cafs$, any other's __eco_caf$)");
                } else if (scalarResult) {
                    s.caf_scalar = true;
                    s.caf_flag = s.method + "~cafset";
                }
            }
            size_t n = 0;
            fn.walk([&](mlir::Operation *) { ++n; });
            s.size_estimate = n;
        }
        if (map.index.count(s.name)) {
            errors.push_back("duplicate function @" + s.name);
            continue;
        }
        map.index.emplace(s.name, map.funcs.size());
        map.funcs.push_back(std::move(s));
    }
    for (auto &slot : caf_slots) {
        const FuncSym *f = map.lookup(slot.getKey());
        if (!f || f->kernel) {
            errors.push_back("CAF slot @" +
                             (scalar_caf_slots.contains(slot.getKey()) ? ScalarCafPrefix : CafPrefix).str() +
                             slot.getKey().str() + " has no thunk function");
        }
    }

    auto checkTarget = [&](mlir::Operation *op, mlir::Attribute a) {
        auto ref = llvm::dyn_cast_or_null<mlir::FlatSymbolRefAttr>(a);
        if (!ref) {
            errors.push_back(op->getName().getStringRef().str() + " without a function symbol");
        } else if (!map.index.count(ref.getValue().str())) {
            errors.push_back(op->getName().getStringRef().str() + " names an undefined function @" +
                             ref.getValue().str());
        }
    };
    module.walk([&](mlir::Operation *op) {
        llvm::StringRef n = op->getName().getStringRef();
        if (n == "eco.papCreate") {
            checkTarget(op, op->getAttr("function"));
        } else if (n == "eco.papCreateGroup") {
            if (auto arr = op->getAttrOfType<mlir::ArrayAttr>("functions")) {
                for (mlir::Attribute a : arr) {
                    checkTarget(op, a);
                }
            } else {
                errors.push_back("eco.papCreateGroup without functions");
            }
        }
    });

    // Fill the classes in module order. The cost of a function in constant-pool slots is only an estimate from its
    // number of operations, and the default budget is well below the JVM's limit to leave room for error.
    size_t cls = 0, pool = 0, methods = 0;
    auto className = [&](size_t i) { return opts.package + "P" + std::to_string(i); };
    bool any = false;
    for (size_t i = 0; i < map.funcs.size(); ++i) {
        FuncSym &f = map.funcs[i];
        if (f.kernel) {
            continue;
        }
        size_t cost = 16 + 5 * f.size_estimate + (f.caf ? (f.caf_scalar ? 8 : 4) : 0);
        size_t m = 1;
        if (any && (pool + cost > opts.pool_budget || methods + m > opts.method_budget)) {
            ++cls;
            pool = 0;
            methods = 0;
        }
        any = true;
        pool += cost;
        methods += m;
        f.owner = className(cls);
        if (map.classes.empty() || map.classes.back() != f.owner) {
            map.classes.push_back(f.owner);
        }
        map.members[f.owner].push_back(i);
    }
}

std::string symbolMapText(const SymbolMap &map) {
    std::string out;
    for (const FuncSym &f : map.funcs) {
        out += f.name + "\t" + f.owner + "." + f.method + "\t" + f.desc;
        if (f.kernel) {
            out += "\tkernel";
        }
        if (f.wide) {
            out += "\twide";
        }
        if (f.caf) {
            out += "\tcaf=" + f.caf_field;
            if (f.caf_scalar) {
                out += "\tcafset=" + f.caf_flag;
            }
        }
        out += "\n";
    }
    return out;
}

} // namespace eco::jvm
