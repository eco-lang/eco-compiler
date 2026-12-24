//===- EcoToJvmClosures.cpp - closure classes and closure sites ----------------===//
//
// In the comments below, "pushes" and "the stack" speak of the stack of values
// that a `MethodBuilder` keeps while a method is written, not of the operand
// stack of a running method.
//
//===----------------------------------------------------------------------===//

#include "EcoToJvmClosures.h"
#include "EcoToJvmFunction.h"

#include "mlir/IR/BuiltinAttributes.h"

#include <algorithm>
#include <set>

namespace eco::jvm::closures {

namespace {

/// The internal name of the Java class whose static methods box and unbox values.
constexpr const char *RtC = "eco/runtime/Rt";

/// Returns the descriptor of a value with letter `l`: `J`, `D`, `I` for a `C`, and `Ljava/lang/Object;` for any other
/// letter. The string is a constant that stays valid for the whole run.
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

/// Replaces the value of kind `k` on top of the stack by its box. A `Ref` is left as it is.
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

/// Replaces the box on top of the stack by the value of kind `k` that it holds. For a `Ref` the object is left as it
/// is.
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

/// Replaces the raw value of letter `l` on top of the stack by its box. An `O` is left as it is.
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

/// Replaces the object on top of the stack, which a boxed entry returned, by the raw value of letter `l`. An `O` is
/// left as it is.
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

/// Returns the code of the result of `t` for the Java field `Closure.resultKind`: 1 for a `J`, 2 for a `D`, 3 for a
/// `C`, and 0 for an `O`. `t` must have a result.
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

/// Ends the method that `cb` builds and adds it to `cw`. Returns an empty string, or an error message that starts with
/// `what`. Each method of `cw` must be added before the next one is ended.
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

/// Returns the integers of the attribute `name` of `op`, which may be a `DenseI64ArrayAttr` or an `ArrayAttr` of
/// integers. Returns `std::nullopt` if there is no such attribute or it is anything else.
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

/// Returns the integer attribute `name` of `op`, or `dflt` if there is none.
int64_t intAttr(mlir::Operation *op, llvm::StringRef name, int64_t dflt) {
    auto a = op->getAttrOfType<mlir::IntegerAttr>(name);
    return a ? a.getInt() : dflt;
}

/// Returns the kind of `v`, or `Ref` if its type is not supported. The conversion of the function that holds `v`
/// reports such a type.
SsaKind kindOfValue(mlir::Value v) {
    std::optional<SsaKind> k = ssaKind(v.getType());
    return k ? *k : SsaKind::Ref;
}

/// Returns the signature of the application site `op`, from the kinds of its operands after the closure and of its
/// result. The result letter is `O` if there is not exactly one result.
std::string siteSignature(mlir::Operation *op) {
    std::vector<SsaKind> params;
    for (mlir::Value v : op->getOperands().drop_front()) {
        params.push_back(kindOfValue(v));
    }
    SsaKind r = op->getNumResults() == 1 ? kindOfValue(op->getResult(0)) : SsaKind::Ref;
    return signatureOf(params, r);
}

/// Returns how many operands the template op named `n` has between its callback, which is its first operand, and the
/// values that the callback holds, which are the last operands and are passed to its callee. A template op is one that
/// applies a callback, such as `eco.list.map`. `n` must name one: for another name the result means nothing.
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

/// Returns the letter of kind `k` in a capture layout. It differs from `letterOf` in giving `Z` for an `I1`, because a
/// captured Bool is held raw.
char capsLetter(SsaKind k) { return k == SsaKind::I1 ? 'Z' : letterOf(k); }

/// Returns the letters of the layout made by the first `n` parameters of `t`, which must have that many.
std::string capsLetters(const FuncSym &t, size_t n) {
    std::string l;
    for (size_t i = 0; i < n; ++i) {
        l += capsLetter(t.params[i]);
    }
    return l;
}

/// Returns `letters` with each run of two or more of one letter written as the letter and the length, as in `O3J` for
/// `OOOJ`. Different layouts give different texts.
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

/// Returns the longest prefix of `s` of at most `max` bytes that does not end inside a UTF-8 character.
std::string cutUtf8(const std::string &s, size_t max) {
    size_t n = std::min(max, s.size());
    while (n > 0 && n < s.size() && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) {
        --n;
    }
    return s.substr(0, n);
}

/// What the entries of one generated class do: call `t` with `pre` values held by the closure, its flat slots, and then
/// the `m` arguments of the stage.
///
/// `t` must be set before use, to a function of the symbol map that is not wide, and must outlive this.
struct Forwarder {
    std::string cls;                   ///< The class itself, for messages.
    std::string owner;                 ///< The class that declares the fields of the flat slots.
    const FuncSym *t = nullptr;
    size_t pre = 0;
    std::vector<bool> self;            ///< For each flat slot, whether its value is `this`, so that no field is read.
    std::vector<std::string> desc;     ///< For each flat slot, the field's descriptor. Not used for a self slot.
    size_t m = 0;
};

/// Pushes the values of the flat slots of `f`, inside an instance method of its class.
void loadPre(MethodBuilder &cb, const Forwarder &f) {
    for (size_t i = 0; i < f.pre; ++i) {
        cb.load(cb.self());
        if (!f.self[i]) {
            cb.getField(f.owner, "c" + std::to_string(i), f.desc[i]);
        }
    }
}

/// Adds the entry `call<m>`, which unboxes its arguments by the kinds of the target's parameters and boxes the result.
/// Returns an empty string or an error message.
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

/// Adds the typed entry `call_<sig>`, where `sig` must be the signature of the stage. The values pass through as they
/// are, apart from Bools, which are boxed in an entry and raw in the target. Returns an empty string or an error
/// message.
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

/// Adds the entry `sat`, which finds the arguments boxed in an array and returns the result boxed. Returns an empty
/// string or an error message.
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

/// Adds the typed tail `sat_<tail>`, where `tail` must be the signature of the last `k` arguments and the result.
///
/// The arguments before those come boxed in an array. The last `k` and the result are passed as in a typed entry, so a
/// Bool among them is boxed. The Java class `Pap`, the general partial application, calls a tail with one or two
/// arguments to complete the stage without boxing them. Returns an empty string or an error message.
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

/// Adds the entries of a class whose stage has the signature `sig`, and returns an empty string or an error message.
///
/// A stage of up to four arguments gets `call<m>`, and its typed entry if `sig` is in the runtime set or the program
/// set. A longer one gets `sat`, and its typed entry if `sig` is in the program set. A stage of three or more also gets
/// the typed tails of its last argument and of its last two, each only if the tail's signature, result included, has a
/// letter other than `O`. `sig` may be empty if the stage takes more than `MaxProgramEntryArity` arguments.
std::string emitEntries(ClassBuilder &cw, const Forwarder &f, const std::string &sig, const ClosurePlan &plan) {
    if (f.m >= 3) {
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
    static const std::vector<std::string> r = {
        "O_J",  "O_D",  "O_C",  "J_O",  "J_J",  "J_D",  "J_C",  "D_O",  "D_J",  "D_D",  "D_C",
        "C_O",  "C_J",  "C_D",  "C_C",  "CC_C", "CD_D", "CJ_J", "CO_O", "DC_C", "DD_D", "DJ_J",
        "DO_O", "JC_C", "JC_D", "JC_J", "JC_O", "JD_C", "JD_D", "JD_J", "JD_O", "JJ_C", "JJ_D",
        "JJ_J", "JJ_O", "JO_C", "JO_D", "JO_J", "JO_O", "OC_C", "OD_D", "OJ_J", "OJ_O",
        // The signatures of the next line, with those of two arguments above that start with `O`, let a `Pap` whose one
        // held value has the letter `O` forward each typed entry of one argument to a typed entry of two arguments of
        // its function.
        "OJ_D", "OJ_C", "OD_O", "OD_J", "OD_C", "OC_O", "OC_J", "OC_D", "OO_J", "OO_D", "OO_C",
        "DJ_O", "DD_O", "DC_O", "CJ_O", "CD_O", "CC_O",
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
            // A generic site, one without arguments, or one whose value is what the target returned.
            return std::nullopt;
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
    // A cut symbol is told apart by the target's position in the symbol map, and the later keys of one target by their
    // number among its classes.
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

    // The closure keys.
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

    // The capture layouts.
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

    // The typed PAP classes, one for each closure class and number of held arguments that a traced site needs.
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

    // The program set. A candidate is a signature that some site uses through the entry choice. A signature of one
    // or two arguments is never one, because each that has a letter other than `O` is in the runtime set. No closure
    // need have a stage of that signature: the general body in `Fn` serves the others. The second application of a
    // `DirectOver` site makes the entry choice too, but is not counted.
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
        // `DirectOver` has no name here, so it and the forms after it up to `StampedPap` are each counted under the
        // name of the next form. For `TypedPap` the read is past the end of the array, which is undefined behaviour.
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
        // How many arguments the closure takes follows from its creation, so this needs no `remaining_arity` and holds
        // for a generic site too.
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
        return sp;
    }
    int64_t r = ra.getInt();
    if (static_cast<int64_t>(sp.nargs) == r) {
        // A trace is preferred to a stamp, because it reads no field of the closure object.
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
                    // The layout's class and not the class of `t`, which another member of the stamped group is not an
                    // instance of. A layout that no closure of the module has leaves the entry choice.
                    if (const CapsClass *cc = capsOfLayout(*t, c)) {
                        sp.form = SiteForm::Stamped;
                        sp.callee = t;
                        sp.caps = cc;
                        return sp;
                    }
                } else {
                    // The stamp does not say which of several keys the closure has, so there must be only one.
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
    // A template op passes its callee the values that its callback holds, as its last operands. So a template op with
    // `v` as its callback says what `v` holds, and the first one found is used: `t` is its callee, and `c` the number
    // of those values.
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
        return pp;
    }
    // If `c` is not 0, the callback is taken to be a closure created with `c` captures if `t` has a class with that
    // many, or if its name ends in `$cap`, which marks the function of a closure with captures. In any other case, or
    // if there is no class to read the captures from, it is taken to be a partial application of a closure without
    // captures.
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

/// Pushes the local `l`, which holds a value of letter `letter` as a typed entry takes it, and boxes it if `box`.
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
    // Closures written in Java, in the runtime and the kernels, are not instances of `Fn` and do not have this entry.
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
        // If the stage takes fewer than `n` arguments, the stage and then its result are each applied by the entry
        // choice. This boxes nothing where both have a typed entry that the closure's class overrides.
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
    // `Fn`.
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

    // The capture-layout classes.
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

    // The closure classes.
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
                // `this` cannot be passed before the superclass is constructed, so a self slot is written after that.
                // The code that creates the group writes the sibling slots.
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
            // The target takes the captures and the arguments in one array, so nothing is unboxed.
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

    // The typed PAP classes.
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
        // Code that knows only that a closure holds arguments reads them through `heldCount` and `heldValue`. Captures
        // are not counted.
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
