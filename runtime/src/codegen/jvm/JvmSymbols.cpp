//===- JvmSymbols.cpp - Symbol map of the JVM lowering ----------------------===//

#include "JvmSymbols.h"

#include "../dialect/EcoDialect.h"
#include "../dialect/EcoOps.h"

#include "llvm/ADT/StringSet.h"

#include <algorithm>
#include <set>

namespace eco::jvm {

namespace {

constexpr llvm::StringLiteral CafPrefix = "__eco_caf$";
constexpr llvm::StringLiteral ScalarCafPrefix = "__eco_cafs$"; // A thunk returning i64, f64 or i32.

// Fills params/results/desc/wide from the MLIR signature. Returns an error message or "".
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
    // JVMS 4.3.3: at most 255 parameter slots for a static method.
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

// The kernel binding table (E1, plans/jvm-phase2-00-master.md). Every prefix the compiler emits
// for an is_kernel declaration has a row (Eco_Kernel_ one per package, with its modules); a symbol
// no row matches is an error. Checked by test/scripts/jvm-check-kernel-abi.sh, which carries the
// same table, and against the jar by test/scripts/jvm-check-kernel-table.sh.
const std::vector<KernelBindingRule> &kernelBindingRules() {
    static const std::vector<KernelBindingRule> rules = {
        // elm-explorations kernels (elm-explorations-kernel): Elm_Kernel_<Module>_<name> of a module
        // listed here binds to eco.kernel.explorations.<jpkg>.<Module>, one row per package
        // (linearalgebra, webgl, test, markdown, benchmark), each with a non-empty module list and
        // all BEFORE the Elm_Kernel_ catch-all below: bindKernel takes the first row that matches, and
        // a row with an empty list would capture every Elm kernel. Each kernel sub-plan adds its row
        // (elm-explorations-kernel/README.md, the kernel-wiring checklist), mirrored in
        // test/scripts/jvm-check-kernel-abi.sh and test/scripts/jvm-e2e/report.js and checked by
        // test/scripts/jvm-check-kernel-table.py.
        {"Elm_Kernel_", "eco/kernel/explorations/linearalgebra/", "", "", {"MJS"}},
        {"Elm_Kernel_", "eco/kernel/explorations/webgl/", "", "", {"WebGL", "Texture"}},
        {"Elm_Kernel_", "eco/kernel/explorations/test/", "", "", {"Test", "HtmlAsJson"}},
        {"Elm_Kernel_", "eco/kernel/explorations/markdown/", "", "", {"Markdown"}},
        {"Elm_Kernel_", "eco/kernel/explorations/benchmark/", "", "", {"Benchmark"}},
        //
        // elm/* kernels (elm-kernel): Elm_Kernel_<Module>_<name>, every module no row above lists.
        {"Elm_Kernel_", "eco/kernel/elm/", "", "", {}},
        // eco/kernel, eco/system and eco/experimental kernels (eco-kernel, system-kernel,
        // experimental-kernel): Eco_Kernel_<Module>_<name>, in the package of the library that
        // owns <Module> (plans/jvm-source-layout-and-build.md D3). Every module is listed: one in no
        // row is an error, so a new kernel module cannot bind into the wrong package. The table is
        // checked against the jar by test/scripts/jvm-check-kernel-table.sh.
        {"Eco_Kernel_", "eco/kernel/eco/", "", "", {"Crash", "GC", "Hash", "MVar", "NativeDriver"}},
        {"Eco_Kernel_", "eco/kernel/system/", "", "",
         {"Bitmap", "ChildProcess", "Dom", "FileSystem", "FNV", "HttpServer", "HttpStream", "SeqDictTrie",
          "Socket", "Stream", "System", "Terminal", "Tls", "WebSocket"}},
        {"Eco_Kernel_", "eco/kernel/experimental/", "", "", {"Dynamic", "JsonAuto", "Tensor"}},
        // eco/test's worker kernel (eco-test/package/jvm/src/eco/kernel/test/TestRunner.java, plans/eco-0.3.0-
        // elm-explorations-10-eco-test-package-and-worker.md).
        {"Eco_Kernel_", "eco/kernel/test/", "", "", {"TestRunner"}},
        // The eco/system effect-manager hooks, Eco_System_registerManager_<Home with . as _>
        // (Compiler.GenerateMlir.Functions.ecoSystemRegisterManagerSymbol), called from
        // @__eco_register_ports: one class, a method per home.
        {"Eco_System_registerManager_", "", "eco/kernel/system/Managers", "registerManager_", {}},
    };
    return rules;
}

bool isJavaReservedWord(llvm::StringRef n) {
    // JLS 3.9 reserved keywords, `_`, and the literals true, false and null: no Java source can
    // declare a method with one of these names. Contextual keywords (var, yield, record, ...) can.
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

// A kernel function named by a Java reserved word gets `_` appended (Eco_Kernel_MVar_new ->
// MVar.new_), so that the Java kernel can define it.
static std::string kernelMethodName(llvm::StringRef fname) {
    std::string m = sanitizeMethodName(fname);
    return isJavaReservedWord(m) ? m + "_" : m;
}

std::string bindKernel(llvm::StringRef symbol, std::string &owner, std::string &method) {
    std::string unlistedModule; // set when the prefix has rows but none lists the module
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

    // CAF slots: `caf_slots` names every thunk with a slot, `scalar_caf_slots` those of scalar thunks.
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
            // A plain global: its initializer, if any, is never run natively (EcoToLLVMGlobals.cpp
            // lowers every global to 0 and __eco_init_globals only registers roots).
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

    // Functions.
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

    // Closure targets must be functions of the map.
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

    // Partition the defined functions in module order. Each class gets an estimated budget of
    // constant-pool slots (a generous per-op upper bound) and methods.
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
