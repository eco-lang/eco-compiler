//===- EcoToJvmClosures.cpp - closure classes and closure sites ----------------===//
//
// See EcoToJvmClosures.h and design_docs/jvm-backend/closures-and-calls.md.
//
//===----------------------------------------------------------------------===//

#include "EcoToJvmClosures.h"
#include "EcoToJvmFunction.h"

#include "mlir/IR/BuiltinAttributes.h"

#include <algorithm>
#include <set>

namespace eco::jvm::closures {

namespace {

constexpr const char *RtC = "eco/runtime/Rt";

const char *letterDesc(char l) {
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

// Boxes the value of kind `k` on the stack (D4: Rt.boxInt & co.; a Bool is Boolean).
void boxKind(MethodBuilder &cb, SsaKind k) {
    switch (k) {
    case SsaKind::I64:
        cb.invokeStatic(RtC, "boxInt", "(J)Ljava/lang/Object;");
        break;
    case SsaKind::F64:
        cb.invokeStatic(RtC, "boxFloat", "(D)Ljava/lang/Object;");
        break;
    case SsaKind::I32:
        cb.invokeStatic(RtC, "boxChar", "(I)Ljava/lang/Object;");
        break;
    case SsaKind::I1:
        cb.invokeStatic(RtC, "boxBool", "(I)Ljava/lang/Object;");
        break;
    case SsaKind::Ref:
        break;
    }
}

// Unboxes the Object on the stack to kind `k` (a closure slot's argument: Rt.unboxInt & co.).
void unboxKind(MethodBuilder &cb, SsaKind k) {
    switch (k) {
    case SsaKind::I64:
        cb.invokeStatic(RtC, "unboxInt", "(Ljava/lang/Object;)J");
        break;
    case SsaKind::F64:
        cb.invokeStatic(RtC, "unboxFloat", "(Ljava/lang/Object;)D");
        break;
    case SsaKind::I32:
        cb.invokeStatic(RtC, "unboxChar", "(Ljava/lang/Object;)I");
        break;
    case SsaKind::I1:
        cb.invokeStatic(RtC, "unboxBool", "(Ljava/lang/Object;)I");
        break;
    case SsaKind::Ref:
        break;
    }
}

// Boxes a raw value of letter `l` (J/D/C; O: nothing).
void boxLetter(MethodBuilder &cb, char l) {
    switch (l) {
    case 'J':
        boxKind(cb, SsaKind::I64);
        break;
    case 'D':
        boxKind(cb, SsaKind::F64);
        break;
    case 'C':
        boxKind(cb, SsaKind::I32);
        break;
    default:
        break;
    }
}

// Converts the boxed result of a boxed entry to letter `l` (Closure.resultJ/D/C, §2).
void resultLetter(MethodBuilder &cb, char l) {
    switch (l) {
    case 'J':
        cb.invokeStatic(ClosureC, "resultJ", "(Ljava/lang/Object;)J");
        break;
    case 'D':
        cb.invokeStatic(ClosureC, "resultD", "(Ljava/lang/Object;)D");
        break;
    case 'C':
        cb.invokeStatic(ClosureC, "resultC", "(Ljava/lang/Object;)I");
        break;
    default:
        break;
    }
}

// The result kind of a target's stage (Closure.resultKind: 0 O, 1 J, 2 D, 3 C; a Bool is O).
i32 resultKindOf(const FuncSym &t) {
    switch (t.results[0]) {
    case SsaKind::I64:
        return 1;
    case SsaKind::F64:
        return 2;
    case SsaKind::I32:
        return 3;
    default:
        return 0;
    }
}

// Ends a method and adds it to the class; returns "" or an error.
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

std::optional<std::vector<int64_t>> i64Array(mlir::Operation *op, llvm::StringRef name) {
    mlir::Attribute a = op->getAttr(name);
    if (auto d = llvm::dyn_cast_or_null<mlir::DenseI64ArrayAttr>(a)) {
        return std::vector<int64_t>(d.asArrayRef().begin(), d.asArrayRef().end());
    }
    if (auto arr = llvm::dyn_cast_or_null<mlir::ArrayAttr>(a)) {
        std::vector<int64_t> v;
        for (mlir::Attribute e : arr) {
            auto i = llvm::dyn_cast<mlir::IntegerAttr>(e);
            if (!i) {
                return std::nullopt;
            }
            v.push_back(i.getInt());
        }
        return v;
    }
    return std::nullopt;
}

int64_t intAttr(mlir::Operation *op, llvm::StringRef name, int64_t dflt) {
    auto a = op->getAttrOfType<mlir::IntegerAttr>(name);
    return a ? a.getInt() : dflt;
}

// The kind of a value (Ref for an unsupported type: the function converter reports those).
SsaKind kindOfValue(mlir::Value v) {
    std::optional<SsaKind> k = ssaKind(v.getType());
    return k ? *k : SsaKind::Ref;
}

// The site signature of an apply: its new arguments' and result's SSA kinds (i1 is O).
std::string siteSignature(mlir::Operation *op) {
    std::vector<SsaKind> params;
    for (mlir::Value v : op->getOperands().drop_front()) {
        params.push_back(kindOfValue(v));
    }
    SsaKind r = op->getNumResults() == 1 ? kindOfValue(op->getResult(0)) : SsaKind::Ref;
    return signatureOf(params, r);
}

// Kernel operands of a list or array template op (after the callback, before the captures).
size_t templateKernelOperands(llvm::StringRef n) {
    if (n == "eco.list.foldl" || n == "eco.list.foldr") {
        return 2;
    }
    if (n.starts_with("eco.array.")) {
        return arrayDirectShape(n).first;
    }
    if (stringDirectShape(n).first != 0) {
        return stringDirectShape(n).first;
    }
    if (n == "eco.list.map2" || n == "eco.list.map3" || n == "eco.list.map4" || n == "eco.list.map5") {
        return static_cast<size_t>(n.back() - '0');
    }
    return 1;
}

// The capture-layout letter of a kind: O J D C, Z for an i1.
char capsLetter(SsaKind k) { return k == SsaKind::I1 ? 'Z' : letterOf(k); }

std::string capsLetters(const FuncSym &t, size_t n) {
    std::string l;
    for (size_t i = 0; i < n; ++i) {
        l += capsLetter(t.params[i]);
    }
    return l;
}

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

// Cuts `s` to at most `max` bytes at a UTF-8 boundary.
std::string cutUtf8(const std::string &s, size_t max) {
    size_t n = std::min(max, s.size());
    while (n > 0 && n < s.size() && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) {
        --n;
    }
    return s.substr(0, n);
}

/**
 * What a concrete closure class forwards: `pre` flat slots read from the receiver, then the stage's
 * `m` arguments, to `t`.
 */
struct Forwarder {
    std::string cls;
    std::string owner;                 // The class declaring the pre-slot fields.
    const FuncSym *t = nullptr;
    size_t pre = 0;
    std::vector<bool> self;            // Per pre slot: `this`.
    std::vector<std::string> desc;     // Per pre slot: the field's descriptor.
    size_t m = 0;
};

void loadPre(MethodBuilder &cb, const Forwarder &f) {
    for (size_t i = 0; i < f.pre; ++i) {
        cb.load(cb.self());
        if (!f.self[i]) {
            cb.getField(f.owner, "c" + std::to_string(i), f.desc[i]);
        }
    }
}

// call<m>(Object x m)Object: unbox each argument by its parameter kind, call, box the result.
std::string emitBoxedEntry(ClassBuilder &cw, const Forwarder &f) {
    std::string desc = boxedEntryDesc(f.m);
    std::unique_ptr<MethodBuilder> owner = cw.method(Acc::Public, "call" + std::to_string(f.m), desc);
    MethodBuilder &cb = *owner;
    loadPre(cb, f);
    for (size_t j = 0; j < f.m; ++j) {
        cb.load(cb.param(j));
        unboxKind(cb, f.t->params[f.pre + j]);
    }
    cb.invokeStatic(f.t->owner, f.t->method, f.t->desc);
    boxKind(cb, f.t->results[0]);
    cb.returnValue();
    return addMethod(cw, cb, f.cls + ".call" + std::to_string(f.m));
}

// call_<sig>: the raw arguments (a Bool parameter is boxed: unboxed here), the raw result (a Bool
// result is boxed here).
std::string emitTypedEntry(ClassBuilder &cw, const Forwarder &f, const std::string &sig) {
    std::unique_ptr<MethodBuilder> owner = cw.method(Acc::Public, "call_" + sig, entryDesc(sig));
    MethodBuilder &cb = *owner;
    loadPre(cb, f);
    for (size_t j = 0; j < f.m; ++j) {
        cb.load(cb.param(j));
        if (f.t->params[f.pre + j] == SsaKind::I1) {
            unboxKind(cb, SsaKind::I1);
        }
    }
    cb.invokeStatic(f.t->owner, f.t->method, f.t->desc);
    if (f.t->results[0] == SsaKind::I1) {
        boxKind(cb, SsaKind::I1);
    }
    cb.returnValue();
    return addMethod(cw, cb, f.cls + ".call_" + sig);
}

// sat([Object)Object: argument j is a[j].
std::string emitSat(ClassBuilder &cw, const Forwarder &f) {
    std::unique_ptr<MethodBuilder> owner = cw.method(Acc::Public, "sat", "([Ljava/lang/Object;)Ljava/lang/Object;");
    MethodBuilder &cb = *owner;
    loadPre(cb, f);
    for (size_t j = 0; j < f.m; ++j) {
        cb.load(cb.param(0));
        cb.iconst(static_cast<i32>(j));
        cb.op(Op::AALoad);
        unboxKind(cb, f.t->params[f.pre + j]);
    }
    cb.invokeStatic(f.t->owner, f.t->method, f.t->desc);
    boxKind(cb, f.t->results[0]);
    cb.returnValue();
    return addMethod(cw, cb, f.cls + ".sat");
}

// sat_<raw letters>_<r>([Object; raws...)r, a typed tail (§5.1): the first m-k arguments boxed in the
// array (unboxed here by their kinds), the last k (1 or 2) raw (a Bool boxed), the raw result (a Bool
// boxed). A generic Pap whose last stage takes k arguments calls it from its own typed entry.
std::string emitTail(ClassBuilder &cw, const Forwarder &f, const std::string &tail, size_t k) {
    std::string desc = "([Ljava/lang/Object;" + entryDesc(tail).substr(1);
    std::unique_ptr<MethodBuilder> owner = cw.method(Acc::Public, "sat_" + tail, desc);
    MethodBuilder &cb = *owner;
    loadPre(cb, f);
    for (size_t j = 0; j + k < f.m; ++j) {
        cb.load(cb.param(0));
        cb.iconst(static_cast<i32>(j));
        cb.op(Op::AALoad);
        unboxKind(cb, f.t->params[f.pre + j]);
    }
    for (size_t j = 0; j < k; ++j) {
        cb.load(cb.param(1 + j));
        if (f.t->params[f.pre + f.m - k + j] == SsaKind::I1) {
            unboxKind(cb, SsaKind::I1);
        }
    }
    cb.invokeStatic(f.t->owner, f.t->method, f.t->desc);
    if (f.t->results[0] == SsaKind::I1) {
        boxKind(cb, SsaKind::I1);
    }
    cb.returnValue();
    return addMethod(cw, cb, f.cls + ".sat_" + tail);
}

// The entries of a forwarding class (§4.4): call<m> and its typed entry, or sat; and, for a stage of
// three or more, its typed tails of one and two raw arguments when they carry a J/D/C letter.
std::string emitEntries(ClassBuilder &cw, const Forwarder &f, const std::string &sig, const ClosurePlan &plan) {
    if (f.m >= 3) {
        // The typed tails of one and two raw arguments (letters from the target's own kinds).
        for (size_t k = 1; k <= 2; ++k) {
            std::string tail;
            for (size_t j = f.m - k; j < f.m; ++j) {
                tail += letterOf(f.t->params[f.pre + j]);
            }
            tail += std::string("_") + letterOf(f.t->results[0]);
            if (allBoxed(tail)) {
                continue;
            }
            if (std::string e = emitTail(cw, f, tail, k); !e.empty()) {
                return e;
            }
        }
    }
    if (f.m > 4) {
        if (std::string e = emitSat(cw, f); !e.empty()) {
            return e;
        }
        if (f.m <= MaxProgramEntryArity && !allBoxed(sig) && plan.inProgramSet(sig)) {
            return emitTypedEntry(cw, f, sig);
        }
        return "";
    }
    if (std::string e = emitBoxedEntry(cw, f); !e.empty()) {
        return e;
    }
    if (!allBoxed(sig) && (inRuntimeSet(sig) || plan.inProgramSet(sig))) {
        return emitTypedEntry(cw, f, sig);
    }
    return "";
}

} // namespace

// ========== Signatures ==========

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

std::string signatureOf(const std::vector<SsaKind> &params, SsaKind result) {
    std::string s;
    for (SsaKind k : params) {
        s += letterOf(k);
    }
    return s + "_" + letterOf(result);
}

bool allBoxed(const std::string &sig) {
    for (char c : sig) {
        if (c != 'O' && c != '_') {
            return false;
        }
    }
    return true;
}

const std::vector<std::string> &runtimeSet() {
    // Closure.TYPED_ENTRIES, in its declaration order (closures-and-calls.md §5.2).
    static const std::vector<std::string> r = {
        "O_J",  "O_D",  "O_C",  "J_O",  "J_J",  "J_D",  "J_C",  "D_O",  "D_J",  "D_D",  "D_C",
        "C_O",  "C_J",  "C_D",  "C_C",  "CC_C", "CD_D", "CJ_J", "CO_O", "DC_C", "DD_D", "DJ_J",
        "DO_O", "JC_C", "JC_D", "JC_J", "JC_O", "JD_C", "JD_D", "JD_J", "JD_O", "JJ_C", "JJ_D",
        "JJ_J", "JJ_O", "JO_C", "JO_D", "JO_J", "JO_O", "OC_C", "OD_D", "OJ_J", "OJ_O",
        // The O-prefixed two-argument family, so that a generic Pap holding one value forwards every
        // one-argument typed entry to its function's (Pap.java).
        "OJ_D", "OJ_C", "OD_O", "OD_J", "OD_C", "OC_O", "OC_J", "OC_D", "OO_J", "OO_D", "OO_C",
        // Every primitive-carrying XY_O (the platform's update: msg -> model -> (model, Cmd)).
        "DJ_O", "DD_O", "DC_O", "CJ_O", "CD_O", "CC_O",
        // The rest: every two-argument signature but the all-boxed OO_O (the coordinator's ruling).
        "DO_J", "DO_D", "DO_C", "DJ_D", "DJ_C", "DD_J", "DD_C", "DC_J", "DC_D",
        "CO_J", "CO_D", "CO_C", "CJ_D", "CJ_C", "CD_J", "CD_C", "CC_J", "CC_D",
    };
    return r;
}

bool inRuntimeSet(const std::string &sig) {
    static const std::set<std::string> r(runtimeSet().begin(), runtimeSet().end());
    return r.count(sig) != 0;
}

size_t sigArity(const std::string &sig) {
    size_t u = sig.find('_');
    return u == std::string::npos ? 0 : u;
}

std::string entryDesc(const std::string &sig) {
    size_t n = sigArity(sig);
    std::string d = "(";
    for (size_t i = 0; i < n; ++i) {
        d += letterDesc(sig[i]);
    }
    return d + ")" + letterDesc(sig[n + 1]);
}

std::string boxedEntryDesc(size_t n) {
    std::string d = "(";
    for (size_t i = 0; i < n; ++i) {
        d += rt::ObjDesc;
    }
    return d + ")" + rt::ObjDesc;
}

// ========== Classes ==========

std::string ClosureClass::fieldDesc(size_t i) const {
    if (sibling[i]) {
        return rt::ObjDesc;
    }
    return descOf(target->params[i]);
}

std::string ClosureClass::ctorDesc() const {
    if (wide) {
        return n > 0 ? "([Ljava/lang/Object;)V" : "()V";
    }
    std::string d = "(";
    for (size_t i = 0; i < n; ++i) {
        if (!self[i] && !sibling[i]) {
            d += fieldDesc(i);
        }
    }
    return d + ")V";
}

std::string CapsClass::fieldDesc(size_t i) const { return letterDesc(letters[i] == 'Z' ? 'C' : letters[i]); }

std::string CapsClass::ctorDesc() const {
    std::string d = "(II";
    for (size_t i = 0; i < letters.size(); ++i) {
        d += fieldDesc(i);
    }
    return d + ")V";
}

std::string PapClass::fieldDesc(const ClosureClass &K, size_t i) const {
    if (i < K.n && K.self[i]) {
        return rt::ObjDesc;
    }
    return descOf(K.target->params[i]);
}

std::string PapClass::ctorDesc(const ClosureClass &K) const {
    std::string d = "(";
    for (size_t i = 0; i < K.n + k; ++i) {
        d += fieldDesc(K, i);
    }
    return d + ")V";
}

// ========== Traces ==========

size_t Trace::captures() const { return create->getNumOperands(); }

bool Trace::isSelf(size_t i) const {
    if (auto self = create->getAttrOfType<mlir::DenseI64ArrayAttr>("self_capture_indices")) {
        for (int64_t s : self.asArrayRef()) {
            if (s == static_cast<int64_t>(i)) {
                return true;
            }
        }
    }
    return false;
}

mlir::Value Trace::slot(size_t i) const {
    size_t n = captures();
    if (i < n) {
        return isSelf(i) ? create->getResult(0) : create->getOperand(static_cast<unsigned>(i));
    }
    i -= n;
    for (mlir::Operation *e : chain) {
        size_t a = e->getNumOperands() - 1;
        if (i < a) {
            return e->getOperand(static_cast<unsigned>(1 + i));
        }
        i -= a;
    }
    return mlir::Value();
}

std::optional<Trace> traceDef(mlir::Value v) {
    Trace t;
    while (true) {
        mlir::Operation *d = v.getDefiningOp();
        if (!d) {
            return std::nullopt;
        }
        llvm::StringRef n = d->getName().getStringRef();
        if (n == "eco.papCreate") {
            std::reverse(t.chain.begin(), t.chain.end());
            t.create = d;
            int64_t nc = intAttr(d, "num_captured", -1);
            int64_t arity = intAttr(d, "arity", -1);
            if (nc != static_cast<int64_t>(d->getNumOperands()) ||
                nc + static_cast<int64_t>(t.held) >= arity) {
                return std::nullopt;
            }
            return t;
        }
        if (n != "eco.papExtend") {
            return std::nullopt;
        }
        auto ra = d->getAttrOfType<mlir::IntegerAttr>("remaining_arity");
        size_t nargs = d->getNumOperands() - 1;
        if (!ra || static_cast<int64_t>(nargs) >= ra.getInt() || nargs == 0) {
            return std::nullopt; // Generic, or saturated: whatever the stage returned.
        }
        t.chain.push_back(d);
        t.held += nargs;
        v = d->getOperand(0);
    }
}

// ========== The plan ==========

size_t ClosurePlan::keyClass(const FuncSym &t, size_t n, const std::vector<bool> &self,
                             const std::vector<bool> &sibling, bool group, std::vector<std::string> &errors) {
    std::string key = t.name + "|" + std::to_string(n) + "|";
    for (size_t i = 0; i < n; ++i) {
        key += self[i] ? 's' : sibling[i] ? 'g' : '-';
    }
    auto it = by_key.find(key);
    if (it != by_key.end()) {
        return it->second;
    }
    ClosureClass c;
    c.target = &t;
    c.n = n;
    c.self = self;
    c.sibling = sibling;
    c.m = t.params.size() - n;
    c.wide = t.wide;
    c.group = group;
    bool any_self = std::find(self.begin(), self.end(), true) != self.end();
    c.instance = n == 0 && !any_self && c.m <= MaxSharedArity && !c.wide;
    if (c.m <= MaxProgramEntryArity) {
        std::vector<SsaKind> ps(t.params.begin() + static_cast<long>(n), t.params.end());
        c.sig = signatureOf(ps, t.results[0]);
    }
    if (c.wide && group) {
        errors.push_back("eco.papCreateGroup sibling @" + t.name + " takes more than 255 parameter slots");
    }
    // The name (§4.1): the escaped symbol, cut when long; later keys of a target get ~v<i>.
    std::string base = sanitizeMethodName(t.name);
    if (base.size() > MaxNameBytes) {
        base = cutUtf8(base, CutNameBytes) + "~n" + std::to_string(syms->index.at(t.name));
    }
    std::vector<size_t> &of_target = by_target[t.name];
    c.name = fn_package + base + (of_target.empty() ? "" : "~v" + std::to_string(of_target.size()));
    size_t idx = classes.size();
    of_target.push_back(idx);
    classes.push_back(std::move(c));
    by_key.emplace(key, idx);
    return idx;
}

bool ClosurePlan::papQualifies(const ClosureClass &K, size_t k) const {
    if (K.wide || K.group || k == 0 || k >= K.m) {
        return false;
    }
    auto prim = [](SsaKind s) { return letterOf(s) != 'O'; };
    for (size_t i = K.n; i < K.n + K.m; ++i) {
        if (prim(K.target->params[i])) {
            return true;
        }
    }
    return prim(K.target->results[0]);
}

bool ClosurePlan::build(mlir::ModuleOp module, const SymbolMap &map, const std::string &package,
                        std::vector<std::string> &errors) {
    syms = &map;
    fn_class = package + "Fn";
    fn_package = package + "fn/";
    size_t errors_before = errors.size();
    auto target = [&](mlir::Operation *op, mlir::Attribute a) -> const FuncSym * {
        auto ref = llvm::dyn_cast_or_null<mlir::FlatSymbolRefAttr>(a);
        const FuncSym *f = ref ? map.lookup(ref.getValue()) : nullptr;
        if (!f) {
            errors.push_back(op->getName().getStringRef().str() + " without a known function");
            return nullptr;
        }
        if (f->results.size() != 1) {
            errors.push_back("@" + f->name + " is a closure target without a result");
            return nullptr;
        }
        if (f->caf) {
            errors.push_back("@" + f->name + " is a CAF thunk used as a closure target");
            return nullptr;
        }
        return f;
    };

    // 1. Keys, in module order.
    module.walk([&](mlir::Operation *op) {
        llvm::StringRef n = op->getName().getStringRef();
        if (n == "eco.papCreate") {
            const FuncSym *f = target(op, op->getAttr("function"));
            int64_t nc = intAttr(op, "num_captured", -1);
            int64_t arity = intAttr(op, "arity", -1);
            if (!f) {
                return;
            }
            if (arity != static_cast<int64_t>(f->params.size()) || nc < 0 || nc >= arity ||
                nc != static_cast<int64_t>(op->getNumOperands())) {
                errors.push_back("eco.papCreate of @" + f->name + " with arity " + std::to_string(arity) +
                                 " and " + std::to_string(nc) + " captures does not match its " +
                                 std::to_string(f->params.size()) + " parameters and " +
                                 std::to_string(op->getNumOperands()) + " operands");
                return;
            }
            std::vector<bool> self(static_cast<size_t>(nc), false), sib(static_cast<size_t>(nc), false);
            if (auto s = op->getAttrOfType<mlir::DenseI64ArrayAttr>("self_capture_indices")) {
                for (int64_t i : s.asArrayRef()) {
                    if (i < 0 || i >= nc) {
                        errors.push_back("self_capture_indices entry " + std::to_string(i) +
                                         " is not a capture slot of @" + f->name);
                        return;
                    }
                    if (f->params[static_cast<size_t>(i)] != SsaKind::Ref) {
                        errors.push_back("self-capture slot " + std::to_string(i) + " of @" + f->name +
                                         " is not a boxed parameter");
                        return;
                    }
                    self[static_cast<size_t>(i)] = true;
                }
            }
            create_class[op] = keyClass(*f, static_cast<size_t>(nc), self, sib, false, errors);
        } else if (n == "eco.papCreateGroup") {
            auto functions = op->getAttrOfType<mlir::ArrayAttr>("functions");
            auto arities = i64Array(op, "arities");
            auto ncs = i64Array(op, "num_captured");
            auto ccs = i64Array(op, "capture_counts");
            if (!functions || !arities || !ncs || !ccs || arities->size() != functions.size() ||
                ncs->size() != functions.size() || ccs->size() != functions.size()) {
                errors.push_back("eco.papCreateGroup without consistent functions, arities, num_captured and "
                                 "capture_counts");
                return;
            }
            std::vector<size_t> sibs;
            for (size_t i = 0; i < functions.size(); ++i) {
                const FuncSym *f = target(op, functions[i]);
                if (!f) {
                    return;
                }
                int64_t arity = (*arities)[i], nc = (*ncs)[i], cc = (*ccs)[i];
                if (arity != static_cast<int64_t>(f->params.size()) || cc < 0 || cc > nc || nc >= arity) {
                    errors.push_back("eco.papCreateGroup sibling @" + f->name + " has inconsistent arity or captures");
                    return;
                }
                std::vector<bool> self(static_cast<size_t>(nc), false), sib(static_cast<size_t>(nc), false);
                for (int64_t s = cc; s < nc; ++s) {
                    if (f->params[static_cast<size_t>(s)] != SsaKind::Ref) {
                        errors.push_back("sibling slot " + std::to_string(s) + " of @" + f->name +
                                         " is not a boxed parameter");
                        return;
                    }
                    sib[static_cast<size_t>(s)] = true;
                }
                sibs.push_back(keyClass(*f, static_cast<size_t>(nc), self, sib, true, errors));
            }
            group_class[op] = std::move(sibs);
        }
    });
    if (errors.size() != errors_before) {
        return false;
    }

    // Capture layouts (§4.2): one abstract base class per layout, named by its letters.
    {
        std::map<std::string, std::vector<bool>> layouts;
        for (const ClosureClass &c : classes) {
            if (c.n == 0 || c.wide) {
                continue;
            }
            std::vector<bool> &late = layouts.try_emplace(capsLetters(*c.target, c.n), c.n, false).first->second;
            for (size_t i = 0; i < c.n; ++i) {
                late[i] = late[i] || c.self[i] || c.sibling[i];
            }
        }
        for (auto &[letters, late] : layouts) {
            caps_index[letters] = caps.size();
            caps.push_back(CapsClass{fn_package + "caps/Caps" + rle(letters), letters, late});
        }
        for (ClosureClass &c : classes) {
            if (c.n > 0 && !c.wide) {
                c.caps = caps[caps_index.at(capsLetters(*c.target, c.n))].name;
            }
        }
    }

    // 2. Typed PAP classes: the (K, k) pairs a typed partial site builds (§5.2).
    std::set<std::pair<size_t, size_t>> pairs;
    module.walk([&](mlir::Operation *op) {
        if (op->getName().getStringRef() != "eco.papExtend" || op->getNumResults() != 1) {
            return;
        }
        auto ra = op->getAttrOfType<mlir::IntegerAttr>("remaining_arity");
        size_t nargs = op->getNumOperands() - 1;
        if (!ra || static_cast<int64_t>(nargs) >= ra.getInt() || nargs == 0) {
            return;
        }
        std::optional<Trace> tr = traceDef(op->getOperand(0));
        if (!tr) {
            return;
        }
        auto it = create_class.find(tr->create);
        if (it == create_class.end()) {
            return;
        }
        size_t k = tr->held + nargs;
        if (papQualifies(classes[it->second], k)) {
            pairs.insert({it->second, k});
        }
    });
    for (auto [ci, k] : pairs) {
        PapClass p;
        p.base = ci;
        p.k = k;
        p.name = classes[ci].name + "~p" + std::to_string(k);
        const ClosureClass &K = classes[ci];
        if (K.m - k <= MaxProgramEntryArity) {
            std::vector<SsaKind> ps(K.target->params.begin() + static_cast<long>(K.n + k), K.target->params.end());
            p.sig = signatureOf(ps, K.target->results[0]);
        }
        paps.push_back(std::move(p));
    }
    std::sort(paps.begin(), paps.end(), [](const PapClass &a, const PapClass &b) { return a.name < b.name; });
    for (size_t i = 0; i < paps.size(); ++i) {
        pap_index[{paps[i].base, paps[i].k}] = i;
    }

    // 3. The program's typed entries P (§3.2): signatures of some class's stage, outside R, with a
    // primitive letter, ranked by the sites that would call them through the entry choice.
    // A candidate is a signature some site would call through the entry choice: two to
    // MaxProgramEntryArity parameters (every one-argument signature is in R), a primitive letter, not
    // in R. (A closure of that stage overrides it; any other closure reaches Fn's default, which applies
    // the stages one at a time through their typed entries.)
    auto candidate = [](const std::string &sig) {
        size_t n = sigArity(sig);
        return n >= 2 && n <= MaxProgramEntryArity && !allBoxed(sig) && !inRuntimeSet(sig);
    };
    std::map<std::string, size_t> count;
    std::vector<std::string> entry_sigs;
    module.walk([&](mlir::Operation *op) {
        llvm::StringRef n = op->getName().getStringRef();
        bool indirect = n == "eco.call" && !op->getAttr("callee");
        if ((n != "eco.papExtend" && !indirect) || op->getNumResults() != 1) {
            return;
        }
        SitePlan sp = planSite(op);
        if ((sp.form == SiteForm::Entry || sp.form == SiteForm::StampedPap) && candidate(sp.sig)) {
            ++count[sp.sig];
        }
        static const char *form_names[] = {"entry", "direct", "stamped-bare", "stamped", "stamped-pap", "typed-pap"};
        std::string form = form_names[static_cast<int>(sp.form)];
        if (sp.form == SiteForm::Entry) {
            bool stamped = op->hasAttr("_fast_evaluator");
            form += stamped ? "[stamped " : "[";
            form += op->hasAttr("remaining_arity") ? "typed]" : "generic]";
        }
        ++site_counts[form];
        if (sp.form == SiteForm::Entry || sp.form == SiteForm::StampedPap) {
            entry_sigs.push_back(sp.sig);
        }
    });
    for (const std::string &sig : entry_sigs) {
        size_t n = sigArity(sig);
        ++site_counts[n == 0 || (n > 4 && count.count(sig) == 0) ? "~apply"
                      : allBoxed(sig)         ? "~callN"
                      : inRuntimeSet(sig)     ? "~R"
                      : count.count(sig) != 0 ? "~P-or-boxed"
                                              : "~boxed"];
    }
    std::vector<std::pair<std::string, size_t>> ranked(count.begin(), count.end());
    std::stable_sort(ranked.begin(), ranked.end(), [](const auto &a, const auto &b) {
        return a.second != b.second ? a.second > b.second : a.first < b.first;
    });
    for (size_t i = 0; i < ranked.size() && i < MaxProgramEntries; ++i) {
        program_set.push_back(ranked[i].first);
    }
    return errors.size() == errors_before;
}

const ClosureClass *ClosurePlan::classOfCreate(mlir::Operation *create) const {
    auto it = create_class.find(create);
    return it == create_class.end() ? nullptr : &classes[it->second];
}

const ClosureClass *ClosurePlan::classOfSibling(mlir::Operation *group, size_t i) const {
    auto it = group_class.find(group);
    if (it == group_class.end() || i >= it->second.size()) {
        return nullptr;
    }
    return &classes[it->second[i]];
}

const PapClass *ClosurePlan::papOf(const ClosureClass *K, size_t k) const {
    if (!K) {
        return nullptr;
    }
    auto it = pap_index.find({static_cast<size_t>(K - classes.data()), k});
    return it == pap_index.end() ? nullptr : &paps[it->second];
}

std::vector<const ClosureClass *> ClosurePlan::classesOf(const std::string &target, size_t n) const {
    std::vector<const ClosureClass *> out;
    auto it = by_target.find(target);
    if (it == by_target.end()) {
        return out;
    }
    for (size_t i : it->second) {
        if (classes[i].n == n) {
            out.push_back(&classes[i]);
        }
    }
    return out;
}

const CapsClass &ClosurePlan::capsOf(const ClosureClass &K) const {
    return caps[caps_index.at(capsLetters(*K.target, K.n))];
}

const CapsClass *ClosurePlan::capsOfLayout(const FuncSym &t, size_t n) const {
    auto it = caps_index.find(capsLetters(t, n));
    return it == caps_index.end() ? nullptr : &caps[it->second];
}

bool ClosurePlan::inProgramSet(const std::string &sig) const {
    return std::find(program_set.begin(), program_set.end(), sig) != program_set.end();
}

SitePlan ClosurePlan::planSite(mlir::Operation *op) const {
    SitePlan sp;
    sp.nargs = op->getNumOperands() - 1;
    sp.sig = siteSignature(op);
    auto ra = op->getAttrOfType<mlir::IntegerAttr>("remaining_arity");
    if (sp.nargs > 1 && op->getNumResults() == 1) {
        // Over-saturating a closure traced to its creation (by definitions only): the stage is the
        // target's parameters less the captures and held arguments, a fact of the creation, so the
        // target is called directly with that many and the rest applied to its result (as natively).
        if (std::optional<Trace> tr = traceDef(op->getOperand(0))) {
            auto ref = tr->create->getAttrOfType<mlir::FlatSymbolRefAttr>("function");
            const FuncSym *f = ref ? syms->lookup(ref.getValue()) : nullptr;
            size_t pre = tr->captures() + tr->held;
            if (f && !f->wide && f->results.size() == 1 && f->params.size() > pre &&
                f->params.size() - pre < sp.nargs) {
                sp.form = SiteForm::DirectOver;
                sp.callee = f;
                sp.split = f->params.size() - pre;
                sp.trace = std::move(tr);
                return sp;
            }
        }
    }
    if (!ra || sp.nargs == 0 || op->getNumResults() != 1) {
        return sp; // Generic: the entry choice.
    }
    int64_t r = ra.getInt();
    if (static_cast<int64_t>(sp.nargs) == r) {
        // Saturating, typed (remaining_arity is proven). A closure traced to its creation is called
        // directly; else a stamp names the code.
        if (std::optional<Trace> tr = traceDef(op->getOperand(0))) {
            auto ref = tr->create->getAttrOfType<mlir::FlatSymbolRefAttr>("function");
            const FuncSym *f = ref ? syms->lookup(ref.getValue()) : nullptr;
            if (f && f->results.size() == 1 && tr->captures() + tr->held + sp.nargs == f->params.size()) {
                sp.form = SiteForm::Direct;
                sp.callee = f;
                sp.trace = std::move(tr);
                return sp;
            }
        }
        auto fast = op->getAttrOfType<mlir::FlatSymbolRefAttr>("_fast_evaluator");
        auto cabi = op->getAttrOfType<mlir::ArrayAttr>("_capture_abi");
        if (op->getName().getStringRef() == "eco.papExtend" && fast && cabi) {
            const FuncSym *t = syms->lookup(fast.getValue());
            size_t c = cabi.size();
            int64_t prefix = intAttr(op, "_pap_prefix", 0);
            if (t && !t->wide && t->results.size() == 1 && t->params.size() == c + sp.nargs && prefix >= 0 &&
                static_cast<size_t>(prefix) <= c) {
                if (prefix == 0) {
                    if (c == 0) {
                        sp.form = SiteForm::StampedBare;
                        sp.callee = t;
                        return sp;
                    }
                    // The stamp proves the capture layout, not the class (§6): read by position.
                    if (const CapsClass *cc = capsOfLayout(*t, c)) {
                        sp.form = SiteForm::Stamped;
                        sp.callee = t;
                        sp.caps = cc;
                        return sp;
                    }
                } else {
                    std::vector<const ClosureClass *> ks = classesOf(t->name, c - static_cast<size_t>(prefix));
                    const PapClass *p = ks.size() == 1 ? papOf(ks[0], static_cast<size_t>(prefix)) : nullptr;
                    if (p) {
                        sp.form = SiteForm::StampedPap;
                        sp.callee = t;
                        sp.cls = ks[0];
                        sp.pap = p;
                        return sp;
                    }
                }
            }
        }
        return sp;
    }
    if (static_cast<int64_t>(sp.nargs) < r) {
        // Typed partial: a typed PAP when traced and qualifying.
        if (std::optional<Trace> tr = traceDef(op->getOperand(0))) {
            const ClosureClass *K = classOfCreate(tr->create);
            const PapClass *p = papOf(K, tr->held + sp.nargs);
            if (p) {
                sp.form = SiteForm::TypedPap;
                sp.cls = K;
                sp.pap = p;
                sp.trace = std::move(tr);
                return sp;
            }
        }
    }
    return sp;
}

ProjectPlan ClosurePlan::planProject(mlir::Operation *op) const {
    ProjectPlan pp;
    int64_t index = intAttr(op, "index", -1);
    mlir::Value v = op->getOperand(0);
    if (std::optional<Trace> tr = traceDef(v)) {
        if (index >= 0 && static_cast<size_t>(index) < tr->captures() + tr->held) {
            pp.kind = ProjectPlan::Traced;
            pp.trace = std::move(tr);
            return pp;
        }
    }
    // The template whose callback this is names its callee T and passes c captures.
    const FuncSym *t = nullptr;
    size_t c = 0;
    for (mlir::Operation *u : v.getUsers()) {
        auto callee = u->getAttrOfType<mlir::FlatSymbolRefAttr>("callee");
        llvm::StringRef un = u->getName().getStringRef();
        if (!callee || !(un.starts_with("eco.list.") || arrayDirectShape(un).first != 0 || stringDirectShape(un).first != 0) || u->getNumOperands() == 0 ||
            u->getOperand(0) != v) {
            continue;
        }
        size_t nk = templateKernelOperands(u->getName().getStringRef());
        if (u->getNumOperands() < 1 + nk) {
            continue;
        }
        t = syms->lookup(callee.getValue());
        c = u->getNumOperands() - 1 - nk;
        break;
    }
    if (!t) {
        return pp; // Held, no guard: heldValue.
    }
    // A lambda with c captures (CallbackLambda): its captures by position in the layout's class.
    std::vector<const ClosureClass *> lambdas = classesOf(t->name, c);
    if (c > 0 && (!lambdas.empty() || llvm::StringRef(t->name).ends_with("$cap"))) {
        if (!lambdas.empty() && lambdas[0]->wide) {
            pp.kind = ProjectPlan::Lambda;
            pp.wide = lambdas[0];
            return pp;
        }
        if (const CapsClass *cc = t->wide ? nullptr : capsOfLayout(*t, c)) {
            pp.kind = ProjectPlan::Lambda;
            pp.caps = cc;
            return pp;
        }
    }
    for (const ClosureClass *K : classesOf(t->name, 0)) {
        if (const PapClass *p = papOf(K, c)) {
            pp.paps.push_back(p);
        }
    }
    return pp;
}

// ========== Emission ==========

namespace {

// Pushes local `l` (a raw argument of letter `letter`), boxed when `box`.
void pushArg(MethodBuilder &cb, Local l, char letter, bool box) {
    cb.load(l);
    if (box) {
        boxLetter(cb, letter);
    }
}

} // namespace

void ClosurePlan::emitApply(MethodBuilder &cb, Local recv, const std::vector<Local> &args, const std::string &sig) const {
    size_t n = sigArity(sig);
    char res = sig[n + 1];
    if (allBoxed(sig) || n > MaxProgramEntryArity || (!inRuntimeSet(sig) && !inProgramSet(sig))) {
        // Boxed: call<n>, or Closure.apply above four.
        if (n <= 4) {
            cb.load(recv);
            cb.checkcast(ClosureC);
            for (size_t j = 0; j < n; ++j) {
                pushArg(cb, args[j], sig[j], true);
            }
            cb.invokeVirtual(ClosureC, "call" + std::to_string(n), boxedEntryDesc(n));
        } else {
            cb.load(recv);
            cb.iconst(static_cast<i32>(n));
            cb.anewarray(rt::Object);
            for (size_t j = 0; j < n; ++j) {
                cb.dup();
                cb.iconst(static_cast<i32>(j));
                pushArg(cb, args[j], sig[j], true);
                cb.op(Op::AAStore);
            }
            cb.invokeStatic(ClosureC, "apply", "(Ljava/lang/Object;[Ljava/lang/Object;)Ljava/lang/Object;");
        }
        resultLetter(cb, res);
        return;
    }
    if (inRuntimeSet(sig)) {
        cb.load(recv);
        cb.checkcast(ClosureC);
        for (size_t j = 0; j < n; ++j) {
            pushArg(cb, args[j], sig[j], false);
        }
        cb.invokeVirtual(ClosureC, "call_" + sig, entryDesc(sig));
        return;
    }
    // A program entry: through Fn when the closure is a program closure, else its static slow path.
    Local out = cb.newLocal(res == 'J' ? JType::Long : res == 'D' ? JType::Double : res == 'C' ? JType::Int : JType::Ref);
    Label slow = cb.newLabel(), end = cb.newLabel();
    cb.load(recv);
    cb.instanceOf(fn_class);
    cb.ifZero(Cond::Eq, slow);
    cb.load(recv);
    cb.checkcast(fn_class);
    for (size_t j = 0; j < n; ++j) {
        pushArg(cb, args[j], sig[j], false);
    }
    cb.invokeVirtual(fn_class, "call_" + sig, entryDesc(sig));
    cb.store(out);
    cb.goTo(end);
    cb.bind(slow);
    cb.load(recv);
    for (size_t j = 0; j < n; ++j) {
        pushArg(cb, args[j], sig[j], false);
    }
    cb.invokeStatic(fn_class, "boxed_" + sig, "(Ljava/lang/Object;" + entryDesc(sig).substr(1));
    cb.store(out);
    cb.bind(end);
    cb.load(out);
}

std::string ClosurePlan::emitProgramEntry(ClassBuilder &cw, const std::string &sig, bool is_static) const {
    size_t n = sigArity(sig);
    char res = sig[n + 1];
    std::string name = (is_static ? "boxed_" : "call_") + sig;
    std::string desc = entryDesc(sig);
    if (is_static) {
        desc = "(Ljava/lang/Object;" + desc.substr(1);
    }
    std::unique_ptr<MethodBuilder> mo = cw.method(is_static ? Acc::Public | Acc::Static : Acc::Public, name, desc);
    MethodBuilder &cb = *mo;
    size_t first = is_static ? 1 : 0;
    Local recv = is_static ? cb.param(0) : cb.self();
    std::vector<Local> args;
    for (size_t j = 0; j < n; ++j) {
        args.push_back(cb.param(first + j));
    }
    if (n <= 4) {
        // A closure whose stage takes fewer arguments: each stage through its typed entry (the first k
        // arguments to an Object, then the rest), nothing boxed when those entries are overridden.
        std::vector<std::pair<i32, Label>> cases;
        for (size_t k = 1; k < n; ++k) {
            cases.emplace_back(static_cast<i32>(k), cb.newLabel());
        }
        Label dflt = cb.newLabel();
        cb.load(recv);
        cb.checkcast(ClosureC);
        cb.getField(ClosureC, "arity", "I");
        cb.intSwitch(cases, dflt);
        for (auto &[k, label] : cases) {
            cb.bind(label);
            std::string prefix = sig.substr(0, static_cast<size_t>(k)) + "_O";
            std::string rest = sig.substr(static_cast<size_t>(k), n - static_cast<size_t>(k)) + "_" + res;
            std::vector<Local> head(args.begin(), args.begin() + k), tail(args.begin() + k, args.end());
            emitApply(cb, recv, head, prefix);
            Local mid = cb.newLocal(JType::Ref);
            cb.store(mid);
            emitApply(cb, mid, tail, rest);
            cb.returnValue();
        }
        cb.bind(dflt);
        cb.load(recv);
        cb.checkcast(ClosureC);
        for (size_t j = 0; j < n; ++j) {
            pushArg(cb, args[j], sig[j], true);
        }
        cb.invokeVirtual(ClosureC, "call" + std::to_string(n), boxedEntryDesc(n));
        resultLetter(cb, res);
        cb.returnValue();
    } else {
        // Five to eight arguments: a closure that does not override this goes through Closure.apply.
        cb.load(recv);
        cb.iconst(static_cast<i32>(n));
        cb.anewarray(rt::Object);
        for (size_t j = 0; j < n; ++j) {
            cb.dup();
            cb.iconst(static_cast<i32>(j));
            pushArg(cb, args[j], sig[j], true);
            cb.op(Op::AAStore);
        }
        cb.invokeStatic(ClosureC, "apply", "(Ljava/lang/Object;[Ljava/lang/Object;)Ljava/lang/Object;");
        resultLetter(cb, res);
        cb.returnValue();
    }
    return addMethod(cw, cb, fn_class + "." + name);
}


std::string ClosurePlan::emitClasses(ModuleBuilder &builder) const {
    // eco/program/Fn (§3.2).
    {
        std::unique_ptr<ClassBuilder> owner = builder.newClass(fn_class);
        ClassBuilder &cw = *owner;
        cw.setAccess(Acc::Public | Acc::Abstract | Acc::Super);
        cw.setSuperName(ClosureC);
        cw.setSourceFile("eco-program");
        {
            std::unique_ptr<MethodBuilder> mo = cw.method(Acc::Protected, "<init>", "(II)V");
            MethodBuilder &cb = *mo;
            cb.load(cb.self());
            cb.load(cb.param(0));
            cb.load(cb.param(1));
            cb.superInit(ClosureC, "(II)V");
            cb.store(cb.self());
            cb.returnValue();
            if (std::string e = addMethod(cw, cb, fn_class + ".<init>"); !e.empty()) {
                return e;
            }
        }
        for (const std::string &sig : program_set) {
            for (bool is_static : {false, true}) {
                if (std::string e = emitProgramEntry(cw, sig, is_static); !e.empty()) {
                    return e;
                }
            }
        }
        if (Status s = cw.finish(); !s) {
            return "class " + fn_class + ": " + s.error().message;
        }
    }

    // Capture-layout classes (§4.2).
    for (const CapsClass &C : caps) {
        std::unique_ptr<ClassBuilder> owner = builder.newClass(C.name);
        ClassBuilder &cw = *owner;
        cw.setAccess(Acc::Public | Acc::Abstract | Acc::Super);
        cw.setSuperName(fn_class);
        cw.setSourceFile("eco-program");
        for (size_t i = 0; i < C.letters.size(); ++i) {
            u16 acc = C.late[i] ? Acc::Public : Acc::Public | Acc::Final;
            if (Status s = cw.addField(acc, "c" + std::to_string(i), C.fieldDesc(i)); !s) {
                return "class " + C.name + ": " + s.error().message;
            }
        }
        std::unique_ptr<MethodBuilder> mo = cw.method(Acc::Protected, "<init>", C.ctorDesc());
        MethodBuilder &cb = *mo;
        cb.load(cb.self());
        cb.load(cb.param(0));
        cb.load(cb.param(1));
        cb.superInit(fn_class, "(II)V");
        cb.store(cb.self());
        for (size_t i = 0; i < C.letters.size(); ++i) {
            cb.load(cb.self());
            cb.load(cb.param(2 + i));
            cb.putField(C.name, "c" + std::to_string(i), C.fieldDesc(i));
        }
        cb.returnValue();
        if (std::string e = addMethod(cw, cb, C.name + ".<init>"); !e.empty()) {
            return e;
        }
        if (Status s = cw.finish(); !s) {
            return "class " + C.name + ": " + s.error().message;
        }
    }

    // Target classes (§4).
    for (const ClosureClass &K : classes) {
        std::unique_ptr<ClassBuilder> owner = builder.newClass(K.name);
        ClassBuilder &cw = *owner;
        cw.setSuperName(K.caps.empty() ? fn_class : K.caps);
        cw.setSourceFile("eco-program");
        const FuncSym &t = *K.target;
        if (K.wide && K.n > 0) {
            if (Status s = cw.addField(Acc::Public | Acc::Final, "cs", rt::ObjArrDesc); !s) {
                return "class " + K.name + ": " + s.error().message;
            }
        }
        std::string self_desc = "L" + K.name + ";";
        if (K.instance) {
            if (Status s = cw.addField(Acc::Public | Acc::Static | Acc::Final, "INSTANCE", self_desc); !s) {
                return "class " + K.name + ": " + s.error().message;
            }
        }
        // <init>.
        {
            std::unique_ptr<MethodBuilder> mo = cw.method(Acc::Public, "<init>", K.ctorDesc());
            MethodBuilder &cb = *mo;
            cb.load(cb.self());
            cb.iconst(static_cast<i32>(K.m));
            cb.iconst(resultKindOf(t));
            if (K.caps.empty()) {
                cb.superInit(fn_class, "(II)V");
                cb.store(cb.self());
                if (K.wide && K.n > 0) {
                    cb.load(cb.self());
                    cb.load(cb.param(0));
                    cb.putField(K.name, "cs", rt::ObjArrDesc);
                }
            } else {
                // The captures go to the layout class; a self slot is `this` (written after the super
                // call), a sibling slot null until the group is wired (§4.6).
                const CapsClass &C = capsOf(K);
                size_t p = 0;
                for (size_t i = 0; i < K.n; ++i) {
                    if (K.self[i] || K.sibling[i]) {
                        cb.aconstNull();
                    } else {
                        cb.load(cb.param(p++));
                    }
                }
                cb.superInit(C.name, C.ctorDesc());
                cb.store(cb.self());
                for (size_t i = 0; i < K.n; ++i) {
                    if (K.self[i]) {
                        cb.load(cb.self());
                        cb.load(cb.self());
                        cb.putField(C.name, "c" + std::to_string(i), C.fieldDesc(i));
                    }
                }
            }
            cb.returnValue();
            if (std::string e = addMethod(cw, cb, K.name + ".<init>"); !e.empty()) {
                return e;
            }
        }
        if (K.instance) {
            std::unique_ptr<MethodBuilder> mo = cw.method(Acc::Static, "<clinit>", "()V");
            MethodBuilder &cb = *mo;
            cb.newInit(K.name, "()V");
            cb.putStatic(K.name, "INSTANCE", self_desc);
            cb.returnValue();
            if (std::string e = addMethod(cw, cb, K.name + ".<clinit>"); !e.empty()) {
                return e;
            }
        }
        if (K.wide) {
            // sat: (captures ++ a) or a, to the target's Object[] (§4.7).
            std::unique_ptr<MethodBuilder> mo =
                cw.method(Acc::Public, "sat", "([Ljava/lang/Object;)Ljava/lang/Object;");
            MethodBuilder &cb = *mo;
            if (K.n > 0) {
                cb.load(cb.self());
                cb.getField(K.name, "cs", rt::ObjArrDesc);
                cb.load(cb.param(0));
                cb.invokeStatic(ClosureC, "concat",
                                "([Ljava/lang/Object;[Ljava/lang/Object;)[Ljava/lang/Object;");
            } else {
                cb.load(cb.param(0));
            }
            cb.invokeStatic(t.owner, t.method, t.desc);
            boxKind(cb, t.results[0]);
            cb.returnValue();
            if (std::string e = addMethod(cw, cb, K.name + ".sat"); !e.empty()) {
                return e;
            }
        } else {
            Forwarder f;
            f.cls = K.name;
            f.owner = K.caps;
            f.t = &t;
            f.pre = K.n;
            f.self = K.self;
            for (size_t i = 0; i < K.n; ++i) {
                f.desc.push_back(K.self[i] ? std::string() : capsOf(K).fieldDesc(i));
            }
            f.m = K.m;
            if (std::string e = emitEntries(cw, f, K.sig, *this); !e.empty()) {
                return e;
            }
        }
        if (Status s = cw.finish(); !s) {
            return "class " + K.name + ": " + s.error().message;
        }
    }

    // Typed PAP classes (§5.2).
    for (const PapClass &P : paps) {
        const ClosureClass &K = classes[P.base];
        const FuncSym &t = *K.target;
        std::unique_ptr<ClassBuilder> owner = builder.newClass(P.name);
        ClassBuilder &cw = *owner;
        cw.setSuperName(fn_class);
        cw.setSourceFile("eco-program");
        size_t slots = K.n + P.k;
        for (size_t i = 0; i < slots; ++i) {
            if (Status s = cw.addField(Acc::Public | Acc::Final, "c" + std::to_string(i), P.fieldDesc(K, i)); !s) {
                return "class " + P.name + ": " + s.error().message;
            }
        }
        {
            std::unique_ptr<MethodBuilder> mo = cw.method(Acc::Public, "<init>", P.ctorDesc(K));
            MethodBuilder &cb = *mo;
            cb.load(cb.self());
            cb.iconst(static_cast<i32>(K.m - P.k));
            cb.iconst(resultKindOf(t));
            cb.superInit(fn_class, "(II)V");
            cb.store(cb.self());
            for (size_t i = 0; i < slots; ++i) {
                cb.load(cb.self());
                cb.load(cb.param(i));
                cb.putField(P.name, "c" + std::to_string(i), P.fieldDesc(K, i));
            }
            cb.returnValue();
            if (std::string e = addMethod(cw, cb, P.name + ".<init>"); !e.empty()) {
                return e;
            }
        }
        Forwarder f;
        f.cls = P.name;
        f.owner = P.name;
        f.t = &t;
        f.pre = slots;
        f.self.assign(slots, false);
        for (size_t i = 0; i < slots; ++i) {
            f.desc.push_back(P.fieldDesc(K, i));
        }
        f.m = K.m - P.k;
        if (std::string e = emitEntries(cw, f, P.sig, *this); !e.empty()) {
            return e;
        }
        // heldCount()I and heldValue(I)Object.
        {
            std::unique_ptr<MethodBuilder> mo = cw.method(Acc::Public, "heldCount", "()I");
            MethodBuilder &cb = *mo;
            cb.iconst(static_cast<i32>(P.k));
            cb.returnValue();
            if (std::string e = addMethod(cw, cb, P.name + ".heldCount"); !e.empty()) {
                return e;
            }
        }
        {
            std::unique_ptr<MethodBuilder> mo = cw.method(Acc::Public, "heldValue", "(I)Ljava/lang/Object;");
            MethodBuilder &cb = *mo;
            std::vector<std::pair<i32, Label>> cases;
            for (size_t i = 0; i < P.k; ++i) {
                cases.emplace_back(static_cast<i32>(i), cb.newLabel());
            }
            Label dflt = cb.newLabel();
            cb.load(cb.param(0));
            cb.intSwitch(cases, dflt);
            for (size_t i = 0; i < P.k; ++i) {
                size_t slot = K.n + i;
                cb.bind(cases[i].second);
                cb.load(cb.self());
                cb.getField(P.name, "c" + std::to_string(slot), P.fieldDesc(K, slot));
                boxKind(cb, t.params[slot]);
                cb.returnValue();
            }
            cb.bind(dflt);
            cb.load(cb.param(0));
            cb.newInit("java/lang/IndexOutOfBoundsException", "(I)V");
            cb.athrow();
            if (std::string e = addMethod(cw, cb, P.name + ".heldValue"); !e.empty()) {
                return e;
            }
        }
        if (Status s = cw.finish(); !s) {
            return "class " + P.name + ": " + s.error().message;
        }
    }
    return "";
}

std::string ClosurePlan::statsText() const {
    std::string out = "closure classes: " + std::to_string(classes.size()) + " targets, " +
                      std::to_string(caps.size()) + " capture layouts, " +
                      std::to_string(paps.size()) + " typed PAPs, " + std::to_string(program_set.size()) +
                      " program entries; sites:";
    for (auto &[k, v] : site_counts) {
        out += " " + k + " " + std::to_string(v);
    }
    out += "; creations: elided " + std::to_string(creates_elided) + ", shared " + std::to_string(creates_shared) +
           ", new " + std::to_string(creates_new) + "; partial applications elided " + std::to_string(extends_elided);
    return out;
}

std::string ClosurePlan::mapText() const {
    std::string out;
    out += "@fn\t" + fn_class;
    for (const std::string &s : program_set) {
        out += "\t" + s;
    }
    out += "\n";
    for (const ClosureClass &K : classes) {
        out += "@closure\t" + K.name + "\t" + K.target->name + "\tcaptures=" + std::to_string(K.n) +
               "\tstage=" + std::to_string(K.m);
        if (!K.sig.empty()) {
            out += "\tsig=" + K.sig;
        }
        if (K.instance) {
            out += "\tinstance";
        }
        if (K.wide) {
            out += "\twide";
        }
        out += "\n";
    }
    for (const CapsClass &C : caps) {
        out += "@caps\t" + C.name + "\t" + C.letters + "\n";
    }
    for (const PapClass &P : paps) {
        out += "@pap\t" + P.name + "\theld=" + std::to_string(P.k);
        if (!P.sig.empty()) {
            out += "\tsig=" + P.sig;
        }
        out += "\n";
    }
    return out;
}

} // namespace eco::jvm::closures
