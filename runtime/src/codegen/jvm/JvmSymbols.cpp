//===- JvmSymbols.cpp - Symbol map of the JVM lowering ----------------------===//

#include "JvmSymbols.h"

#include "EcoDialect.h"
#include "EcoOps.h"

#include "llvm/ADT/StringSet.h"

#include <set>

namespace eco::jvm {

namespace {

constexpr llvm::StringLiteral KernelPrefix = "Elm_Kernel_";
constexpr llvm::StringLiteral CafPrefix = "__eco_caf$";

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
    map.kernel_entry_class = opts.package + "K";

    // CAF slots.
    llvm::StringSet<> caf_slots;
    for (mlir::Operation &op : module.getBody()->getOperations()) {
        if (op.getName().getStringRef() != "eco.global") {
            continue;
        }
        auto name = op.getAttrOfType<mlir::StringAttr>("sym_name");
        if (!name || !name.getValue().starts_with(CafPrefix)) {
            errors.push_back("eco.global @" + (name ? name.getValue().str() : std::string("?")) +
                             " is not a CAF memo slot (__eco_caf$...); other globals are not supported on the JVM");
            continue;
        }
        if (op.getAttr("initializer")) {
            errors.push_back("eco.global @" + name.getValue().str() +
                             " has an initializer, which the JVM backend does not support");
        }
        caf_slots.insert(name.getValue().drop_front(CafPrefix.size()));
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
            llvm::StringRef n = fn.getSymName();
            if (!n.starts_with(KernelPrefix)) {
                errors.push_back("kernel @" + s.name + " is not available on the JVM (only Elm_Kernel_* kernels bind to "
                                 "eco.kernel.elm)");
            } else {
                llvm::StringRef rest = n.drop_front(KernelPrefix.size());
                auto [mod, fname] = rest.split('_');
                if (mod.empty() || fname.empty()) {
                    errors.push_back("kernel @" + s.name + " does not name a module and a function");
                }
                s.owner = "eco/kernel/elm/" + mod.str();
                s.method = sanitizeMethodName(fname);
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
                if (!s.params.empty() || s.results.size() != 1 || s.results[0] != SsaKind::Ref) {
                    errors.push_back("eco.caf_memo on @" + s.name + ", which is not a () -> !eco.value thunk");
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
            errors.push_back("CAF slot @__eco_caf$" + slot.getKey().str() + " has no thunk function");
        }
    }

    // Closure targets.
    auto markTarget = [&](mlir::Operation *op, mlir::Attribute a) {
        auto ref = llvm::dyn_cast_or_null<mlir::FlatSymbolRefAttr>(a);
        if (!ref) {
            errors.push_back(op->getName().getStringRef().str() + " without a function symbol");
            return;
        }
        auto it = map.index.find(ref.getValue().str());
        if (it == map.index.end()) {
            errors.push_back(op->getName().getStringRef().str() + " names an undefined function @" +
                             ref.getValue().str());
            return;
        }
        FuncSym &f = map.funcs[it->second];
        if (!f.needs_entry && f.kernel) {
            map.kernel_entries.push_back(f.name);
        }
        f.needs_entry = true;
    };
    module.walk([&](mlir::Operation *op) {
        llvm::StringRef n = op->getName().getStringRef();
        if (n == "eco.papCreate") {
            markTarget(op, op->getAttr("function"));
            auto nc = op->getAttrOfType<mlir::IntegerAttr>("num_captured");
            auto arity = op->getAttrOfType<mlir::IntegerAttr>("arity");
            auto ref = op->getAttrOfType<mlir::FlatSymbolRefAttr>("function");
            if (ref && nc && arity && nc.getInt() == 0 && arity.getInt() <= 20 &&
                !op->hasAttr("self_capture_indices")) {
                if (auto it = map.index.find(ref.getValue().str()); it != map.index.end()) {
                    map.funcs[it->second].intern = true;
                }
            }
        } else if (n == "eco.papCreateGroup") {
            if (auto arr = op->getAttrOfType<mlir::ArrayAttr>("functions")) {
                for (mlir::Attribute a : arr) {
                    markTarget(op, a);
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
        size_t cost = 16 + 5 * f.size_estimate + (f.needs_entry ? 8 : 0) + (f.caf ? 4 : 0);
        size_t m = 1 + (f.needs_entry ? 1 : 0);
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
        if (f.needs_entry) {
            f.entry_owner = f.owner;
            f.entry_method = f.method + "~entry";
        }
        if (f.intern) {
            f.intern_method = f.method + "~clo";
            f.intern_field = f.method + "~clo0";
        }
    }
    for (const std::string &k : map.kernel_entries) {
        FuncSym &f = map.funcs[map.index[k]];
        f.entry_owner = map.kernel_entry_class;
        // The kernel's module is folded into the name, as two modules may share a function name.
        std::string base = sanitizeMethodName(f.owner.substr(f.owner.rfind('/') + 1)) + "~k~" + f.method;
        f.entry_method = base + "~entry";
        if (f.intern) {
            f.intern_method = base + "~clo";
            f.intern_field = base + "~clo0";
        }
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
        }
        if (f.needs_entry) {
            out += "\tentry=" + f.entry_owner + "." + f.entry_method;
        }
        if (f.intern) {
            out += "\tintern=" + f.entry_owner + "." + f.intern_method;
        }
        out += "\n";
    }
    return out;
}

} // namespace eco::jvm
