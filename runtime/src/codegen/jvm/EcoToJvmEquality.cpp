//===- EcoToJvmEquality.cpp - typed equality methods for eco.value.eq -------===//
//
// See EcoToJvmEquality.h. The semantic specification is
// runtime/jvm/src/eco/runtime/Structural.java (`equal`, `leaf`, `nested`, the family loops).
//
//===----------------------------------------------------------------------===//

#include "EcoToJvmEquality.h"

#include "EcoToJvmShapes.h"
#include "JvmTypes.h"

#include "mlir/IR/BuiltinAttributes.h"

#include <algorithm>
#include <functional>
#include <set>

namespace eco::jvm::equality {

namespace {

constexpr const char *StructuralC = "eco/runtime/Structural";
constexpr const char *EqDesc = "(Ljava/lang/Object;Ljava/lang/Object;)Z";
constexpr const char *SlotHelper = "slot$";
// Tags at or above this are reserved (Json 0xFFF0-0xFFF5, SeqDict 0xFFFB, Dict nodes 0xFFFF):
// Structural compares them through registered equalities, so a type with one gets no method.
constexpr int64_t ReservedTagMin = 0xFFF0;
// Estimated bytecode bytes above which a constructor type's bodies move into per-constructor
// helpers (HotSpot inlines hot methods below 325 bytes).
constexpr size_t SplitBytes = 250;

using Row = std::vector<int64_t>;

int64_t at(const Row &r, size_t i) { return i < r.size() ? r[i] : 0; }

enum class K {
    Int,
    Float,
    Char,
    Str,   // Primitive String: Rt.stringEq.
    Plain, // Bool, Unit, functions, unspecialised structures: Structural.equal.
    Poly,  // A type variable or an unknown id: may hold a Double, slot$.
    List,
    Tuple,
    Record,
    Custom,
};

struct Ctor {
    int64_t tag = 0;
    std::vector<int64_t> fields; // Field type ids, in slot order.
    std::string letters;
    std::string cls;
};

struct Info {
    K k = K::Poly;
    bool structural = false; // List/Tuple/Record/Custom that may get a method.
    bool method = false;     // Gets eq$<id>.
    std::vector<int64_t> fields; // Tuple/Record field types; List: the element type.
    std::string letters;     // Tuple/Record letters; List: the element letter.
    std::string cls;         // Tuple/Record class; List: the cell class.
    std::vector<Ctor> ctors; // Custom: constructors with fields, by tag.
    int64_t max_tag = 0;     // Custom: the largest tag of the type.
    bool split = false;      // Custom: one helper per constructor.
};

} // namespace

struct EqPlan::Impl {
    std::vector<Row> types, fields, ctors, meta;
    std::vector<std::string> strings;
    std::set<std::string> keys;
    std::map<int64_t, Info> infos;
    std::vector<int64_t> methods; // Sorted.
    size_t sites = 0, site_method = 0, site_string = 0, site_generic = 0, site_untyped = 0;
    mutable bool uses_slot = false;

    bool valid(int64_t id) const { return id >= 0 && static_cast<size_t>(id) < types.size(); }

    // The slot letter of a field of type `id`, as shapes::collectLayoutKeys computes it.
    char letterOf(int64_t id) const {
        if (!valid(id)) {
            return 'O';
        }
        const Row &t = types[id];
        if (t.size() < 3) {
            return 'J';
        }
        if (t[1] != 0) {
            return 'O';
        }
        return t[2] == 0 ? 'J' : t[2] == 1 ? 'D' : t[2] == 2 ? 'C' : 'O';
    }

    std::string lettersOf(const std::vector<int64_t> &ids) const {
        std::string s;
        for (int64_t f : ids) {
            s += letterOf(f);
        }
        return s;
    }

    bool fieldRange(int64_t first, int64_t count, std::vector<int64_t> &out) const {
        if (first < 0 || count < 0 || static_cast<size_t>(first + count) > fields.size()) {
            return false;
        }
        for (int64_t f = first; f < first + count; ++f) {
            out.push_back(at(fields[f], 1));
        }
        return true;
    }

    std::string ctorName(const Row &c) const {
        int64_t n = at(c, 1);
        return n >= 0 && static_cast<size_t>(n) < strings.size() ? strings[n] : "";
    }

    // A narrow layout's class exists: 1..3 slots are runtime classes, wider ones the module's.
    bool hasClass(bool record, const std::string &letters) const {
        if (letters.empty() || letters.size() > shapes::MaxTypedArity) {
            return false;
        }
        return letters.size() <= shapes::SmallFixedSlots || keys.count(shapes::layoutKey(record, letters)) != 0;
    }

    const Info &info(int64_t id) {
        auto it = infos.find(id);
        if (it != infos.end()) {
            return it->second;
        }
        Info in = classify(id);
        return infos.emplace(id, std::move(in)).first->second;
    }

    Info classify(int64_t id) const {
        Info in;
        if (!valid(id)) {
            return in; // Poly
        }
        const Row &t = types[id];
        if (t.size() < 3) {
            in.k = K::Int;
            return in;
        }
        switch (t[1]) {
        case 0:
            switch (t[2]) {
            case 0: in.k = K::Int; break;
            case 1: in.k = K::Float; break;
            case 2: in.k = K::Char; break;
            case 4: in.k = K::Str; break;
            default: in.k = K::Plain; break;
            }
            return in;
        case 1:
            in.k = K::List;
            in.fields = {at(t, 2)};
            in.letters = std::string(1, letterOf(at(t, 2)));
            in.cls = shapes::consClass(in.letters[0]);
            in.structural = true;
            return in;
        case 2: {
            in.k = K::Plain;
            int64_t arity = at(t, 2);
            if ((arity != 2 && arity != 3) || at(t, 4) != arity || !fieldRange(at(t, 3), arity, in.fields)) {
                return in;
            }
            in.k = K::Tuple;
            in.letters = lettersOf(in.fields);
            in.cls = shapes::tupleClass(in.letters);
            in.structural = true;
            return in;
        }
        case 3: {
            in.k = K::Plain;
            if (!fieldRange(at(t, 2), at(t, 3), in.fields)) {
                return in;
            }
            in.letters = lettersOf(in.fields);
            if (!hasClass(true, in.letters)) {
                return in; // Empty or wide record.
            }
            in.k = K::Record;
            in.cls = shapes::shapeClass(true, in.letters);
            in.structural = true;
            return in;
        }
        case 4: {
            in.k = K::Plain;
            if (id < static_cast<int64_t>(meta.size()) && meta[id].size() >= 3 && meta[id][1] >= 2) {
                return in; // Dict, Set, Array, ... (type_meta builtin; Maybe is 1).
            }
            int64_t first = at(t, 2), count = at(t, 3);
            if (count <= 0 || first < 0 || static_cast<size_t>(first + count) > ctors.size()) {
                return in;
            }
            std::set<int64_t> tags;
            for (int64_t c = first; c < first + count; ++c) {
                const Row &r = ctors[c];
                int64_t tag = at(r, 0);
                std::string name = ctorName(r);
                if (tag < 0 || tag >= ReservedTagMin || !tags.insert(tag).second ||
                    (name.size() >= 12 && name.compare(name.size() - 12, 12, "_elm_builtin") == 0)) {
                    return in;
                }
                in.max_tag = std::max(in.max_tag, tag);
                if (at(r, 3) == 0) {
                    continue; // Nullary: a constant, never a Custom.
                }
                Ctor ct;
                ct.tag = tag;
                if (!fieldRange(at(r, 2), at(r, 3), ct.fields)) {
                    return in;
                }
                ct.letters = lettersOf(ct.fields);
                if (!hasClass(false, ct.letters)) {
                    return in; // Wide.
                }
                ct.cls = shapes::shapeClass(false, ct.letters);
                in.ctors.push_back(std::move(ct));
            }
            if (in.ctors.empty()) {
                return in;
            }
            std::sort(in.ctors.begin(), in.ctors.end(), [](const Ctor &a, const Ctor &b) { return a.tag < b.tag; });
            in.k = K::Custom;
            in.structural = true;
            size_t est = 70;
            for (const Ctor &c : in.ctors) {
                est += 24 + 16 * c.fields.size();
            }
            in.split = est > SplitBytes && in.ctors.size() > 1;
            return in;
        }
        case 6:
            return in; // Poly.
        default:
            in.k = K::Plain; // Function, Wrapper, Nullable, Tagged, unknown kinds.
            return in;
        }
    }

    // The structural children of `id` (field types, list element).
    std::vector<int64_t> kids(int64_t id) {
        const Info &in = info(id);
        std::vector<int64_t> out;
        if (in.k == K::Custom) {
            for (const Ctor &c : in.ctors) {
                out.insert(out.end(), c.fields.begin(), c.fields.end());
            }
        } else {
            out = in.fields;
        }
        return out;
    }

    // Marks the structural types reachable from `roots` that lie on a cycle as unspecialised (Plain),
    // then gives every remaining structural type reachable from a root a method.
    void plan(const std::vector<int64_t> &roots) {
        // Tarjan's SCC over the structural types reachable from the roots (iterative).
        std::map<int64_t, int> index, low;
        std::set<int64_t> on_stack, cyclic;
        std::vector<int64_t> stack;
        int counter = 0;
        struct Frame {
            int64_t v;
            std::vector<int64_t> ks;
            size_t i;
        };
        for (int64_t root : roots) {
            if (!info(root).structural || index.count(root)) {
                continue;
            }
            std::vector<Frame> work;
            auto enter = [&](int64_t v) {
                index[v] = low[v] = counter++;
                stack.push_back(v);
                on_stack.insert(v);
                std::vector<int64_t> ks;
                for (int64_t k : kids(v)) {
                    if (info(k).structural) {
                        ks.push_back(k);
                    }
                }
                work.push_back({v, std::move(ks), 0});
            };
            enter(root);
            while (!work.empty()) {
                Frame &f = work.back();
                if (f.i < f.ks.size()) {
                    int64_t w = f.ks[f.i++];
                    if (w == f.v) {
                        cyclic.insert(w); // Self-loop.
                    }
                    if (!index.count(w)) {
                        enter(w);
                    } else if (on_stack.count(w)) {
                        low[f.v] = std::min(low[f.v], index[w]);
                    }
                    continue;
                }
                int64_t v = f.v;
                work.pop_back();
                if (!work.empty()) {
                    low[work.back().v] = std::min(low[work.back().v], low[v]);
                }
                if (low[v] == index[v]) {
                    std::vector<int64_t> scc;
                    int64_t w;
                    do {
                        w = stack.back();
                        stack.pop_back();
                        on_stack.erase(w);
                        scc.push_back(w);
                    } while (w != v);
                    if (scc.size() > 1) {
                        cyclic.insert(scc.begin(), scc.end());
                    }
                }
            }
        }
        for (int64_t c : cyclic) {
            Info &in = infos[c];
            in.k = K::Plain;
            in.structural = false;
        }
        // Methods: closure from the roots over structural children.
        std::vector<int64_t> todo(roots.begin(), roots.end());
        std::set<int64_t> seen;
        while (!todo.empty()) {
            int64_t v = todo.back();
            todo.pop_back();
            if (!seen.insert(v).second || !info(v).structural) {
                continue;
            }
            infos[v].method = true;
            for (int64_t k : kids(v)) {
                todo.push_back(k);
            }
        }
        for (auto &[id, in] : infos) {
            if (in.method) {
                methods.push_back(id);
            }
        }
    }

    // ----- Emission -----

    // Compares the slot `field` (descriptor from `letter`) of the objects in x and y, both of class
    // `owner`; branches to `unequal` when they differ.
    void cmpSlot(MethodBuilder &cb, Local x, Local y, const std::string &owner, const std::string &field,
                 char letter, int64_t type, Label unequal, const std::string &eqcls) const {
        const char *desc = shapes::descOf(letter);
        cb.load(x);
        cb.getField(owner, field, desc);
        cb.load(y);
        cb.getField(owner, field, desc);
        switch (letter) {
        case 'J':
            cb.op(Op::LCmp);
            cb.ifZero(Cond::Ne, unequal);
            return;
        case 'D':
            // IEEE ==: NaN unequal (dcmpl gives -1), -0.0 equals 0.0.
            cb.op(Op::DCmpL);
            cb.ifZero(Cond::Ne, unequal);
            return;
        case 'C':
            cb.ifICmp(Cond::Ne, unequal);
            return;
        default:
            break;
        }
        auto it = infos.find(type);
        K k = it == infos.end() ? K::Poly : it->second.k;
        if (k == K::Str) {
            cb.invokeStatic(rt::Rt, "stringEq", "(Ljava/lang/Object;Ljava/lang/Object;)I");
        } else if (it != infos.end() && it->second.method) {
            cb.invokeStatic(eqcls, methodName(type), EqDesc);
        } else if (k == K::Poly) {
            uses_slot = true;
            cb.invokeStatic(eqcls, SlotHelper, EqDesc);
        } else {
            cb.invokeStatic(StructuralC, "equal", EqDesc);
        }
        cb.ifZero(Cond::Eq, unequal);
    }

    // `return Structural.equal(a, b)`.
    static void fallback(MethodBuilder &cb, Local a, Local b) {
        cb.load(a);
        cb.load(b);
        cb.invokeStatic(StructuralC, "equal", EqDesc);
        cb.returnValue();
    }

    static void retConst(MethodBuilder &cb, int v) {
        cb.iconst(v);
        cb.returnValue();
    }

    // if (a == b) return true;
    static void identity(MethodBuilder &cb, Local a, Local b) {
        Label ne = cb.newLabel();
        cb.load(a);
        cb.load(b);
        cb.ifACmp(Cond::Ne, ne);
        retConst(cb, 1);
        cb.bind(ne);
    }

    // Both a and b are instances of `cls`, else to `fb`; then x = (cls) a, y = (cls) b.
    static void guardCast(MethodBuilder &cb, Local a, Local b, const std::string &cls, Label fb, Local &x, Local &y) {
        cb.load(a);
        cb.instanceOf(cls);
        cb.ifZero(Cond::Eq, fb);
        cb.load(b);
        cb.instanceOf(cls);
        cb.ifZero(Cond::Eq, fb);
        x = cb.newLocal(JType::Ref, cls);
        y = cb.newLocal(JType::Ref, cls);
        cb.load(a);
        cb.checkcast(cls);
        cb.store(x);
        cb.load(b);
        cb.checkcast(cls);
        cb.store(y);
    }

    // The fields of one constructor / record / tuple: guard, compare, return.
    void slotsBody(MethodBuilder &cb, Local a, Local b, const std::string &cls, const std::string &letters,
                   const std::vector<int64_t> &types, bool tuple, Label fb, const std::string &eqcls) const {
        static const char *tupleFields[] = {"a", "b", "c"};
        Local x, y;
        guardCast(cb, a, b, cls, fb, x, y);
        Label unequal = cb.newLabel();
        for (size_t i = 0; i < letters.size(); ++i) {
            std::string f = tuple ? tupleFields[i] : "f" + std::to_string(i);
            cmpSlot(cb, x, y, cls, f, letters[i], types[i], unequal, eqcls);
        }
        retConst(cb, 1);
        cb.bind(unequal);
        retConst(cb, 0);
    }

    std::string finishMethod(ClassBuilder &cw, MethodBuilder &cb, const std::string &what) const {
        Result<MethodInfo> m = cb.finish();
        if (!m) {
            return what + ": " + m.error().message;
        }
        if (Status s = cw.addMethod(std::move(*m)); !s) {
            return what + ": " + s.error().message;
        }
        return "";
    }

    std::string emitMethod(ClassBuilder &cw, int64_t id, const std::string &eqcls) const {
        const Info &in = infos.at(id);
        std::string name = methodName(id);
        std::unique_ptr<MethodBuilder> owner = cw.method(Acc::Public | Acc::Static, name, EqDesc);
        MethodBuilder &cb = *owner;
        Local a = cb.newLocal(JType::Ref);
        Local b = cb.newLocal(JType::Ref);
        cb.load(cb.param(0));
        cb.store(a);
        cb.load(cb.param(1));
        cb.store(b);
        Label fb = cb.newLabel();
        switch (in.k) {
        case K::Tuple:
        case K::Record:
            identity(cb, a, b);
            slotsBody(cb, a, b, in.cls, in.letters, in.fields, in.k == K::Tuple, fb, eqcls);
            break;
        case K::List: {
            // Cells in step; a shared tail (or both ends Empty) is equal; anything that is not a
            // pair of element-class cells is the rest of the comparison, Structural's. So is a pair
            // in which either node is a chunk view whose run continues (its tail field null,
            // JVM_LIST_003): Structural.equal walks runs by index from there, where stepping with
            // Cons.tail() would make one view per element (plan 04 S5 task 1). The null tests read
            // the tail field (the form the chunk-views guard accepts: getfield tail; ifnull); a
            // pair of cells then steps with Cons.tail(), which reads the same field.
            Label loop = cb.newLabel();
            cb.bind(loop);
            identity(cb, a, b);
            Local x, y;
            guardCast(cb, a, b, in.cls, fb, x, y);
            Label unequal = cb.newLabel();
            cmpSlot(cb, x, y, in.cls, "head", in.letters[0], in.fields[0], unequal, eqcls);
            cb.load(x);
            cb.getField(rt::Cons, "tail", rt::ObjDesc);
            cb.ifNull(fb);
            cb.load(y);
            cb.getField(rt::Cons, "tail", rt::ObjDesc);
            cb.ifNull(fb);
            cb.load(x);
            cb.invokeVirtual(rt::Cons, "tail", "()Ljava/lang/Object;");
            cb.store(a);
            cb.load(y);
            cb.invokeVirtual(rt::Cons, "tail", "()Ljava/lang/Object;");
            cb.store(b);
            cb.goTo(loop);
            cb.bind(unequal);
            retConst(cb, 0);
            break;
        }
        case K::Custom: {
            identity(cb, a, b);
            cb.load(a);
            cb.instanceOf(rt::Custom);
            cb.ifZero(Cond::Eq, fb);
            cb.load(b);
            cb.instanceOf(rt::Custom);
            cb.ifZero(Cond::Eq, fb);
            Local t = cb.newLocal(JType::Int);
            Local u = cb.newLocal(JType::Int);
            cb.load(a);
            cb.checkcast(rt::Custom);
            cb.getField(rt::Custom, "tag", "I");
            cb.store(t);
            cb.load(b);
            cb.checkcast(rt::Custom);
            cb.getField(rt::Custom, "tag", "I");
            cb.store(u);
            Label diff = cb.newLabel();
            cb.load(t);
            cb.load(u);
            cb.ifICmp(Cond::Ne, diff);
            std::vector<Label> labels;
            if (in.ctors.size() == 1) {
                cb.load(t);
                cb.iconst(static_cast<i32>(in.ctors[0].tag));
                cb.ifICmp(Cond::Ne, fb);
                labels.push_back(cb.newLabel());
                cb.goTo(labels[0]);
            } else {
                std::vector<std::pair<i32, Label>> cases;
                for (const Ctor &c : in.ctors) {
                    labels.push_back(cb.newLabel());
                    cases.push_back({static_cast<i32>(c.tag), labels.back()});
                }
                cb.load(t);
                cb.intSwitch(cases, fb);
            }
            for (size_t i = 0; i < in.ctors.size(); ++i) {
                const Ctor &c = in.ctors[i];
                cb.bind(labels[i]);
                if (in.split) {
                    cb.load(a);
                    cb.load(b);
                    cb.invokeStatic(eqcls, name + "$" + std::to_string(c.tag), EqDesc);
                    cb.returnValue();
                } else {
                    slotsBody(cb, a, b, c.cls, c.letters, c.fields, false, fb, eqcls);
                }
            }
            // Different tags: unequal when both are tags of this type (below Structural's
            // specialTagMin, which is at least 0xFFF0), else Structural decides.
            cb.bind(diff);
            cb.load(t);
            cb.iconst(static_cast<i32>(in.max_tag));
            cb.ifICmp(Cond::Gt, fb);
            cb.load(u);
            cb.iconst(static_cast<i32>(in.max_tag));
            cb.ifICmp(Cond::Gt, fb);
            retConst(cb, 0);
            break;
        }
        default:
            break;
        }
        cb.bind(fb);
        fallback(cb, a, b);
        if (std::string e = finishMethod(cw, cb, cls(eqcls) + name); !e.empty()) {
            return e;
        }
        if (in.k == K::Custom && in.split) {
            for (const Ctor &c : in.ctors) {
                std::string hn = name + "$" + std::to_string(c.tag);
                std::unique_ptr<MethodBuilder> ho = cw.method(Acc::Public | Acc::Static, hn, EqDesc);
                MethodBuilder &hb = *ho;
                Local ha = hb.newLocal(JType::Ref);
                Local hbv = hb.newLocal(JType::Ref);
                hb.load(hb.param(0));
                hb.store(ha);
                hb.load(hb.param(1));
                hb.store(hbv);
                Label hfb = hb.newLabel();
                slotsBody(hb, ha, hbv, c.cls, c.letters, c.fields, false, hfb, eqcls);
                hb.bind(hfb);
                fallback(hb, ha, hbv);
                if (std::string e = finishMethod(cw, hb, cls(eqcls) + hn); !e.empty()) {
                    return e;
                }
            }
        }
        return "";
    }

    static std::string cls(const std::string &c) { return c + "."; }

    // slot$(p, q): Structural's nested pair: a Double pair by IEEE == (one object too), else
    // Structural.equal.
    std::string emitSlotHelper(ClassBuilder &cw, const std::string &eqcls) const {
        std::unique_ptr<MethodBuilder> owner = cw.method(Acc::Public | Acc::Static, SlotHelper, EqDesc);
        MethodBuilder &cb = *owner;
        Local p = cb.newLocal(JType::Ref);
        Local q = cb.newLocal(JType::Ref);
        cb.load(cb.param(0));
        cb.store(p);
        cb.load(cb.param(1));
        cb.store(q);
        Label gen = cb.newLabel(), no = cb.newLabel();
        cb.load(p);
        cb.instanceOf("java/lang/Double");
        cb.ifZero(Cond::Eq, gen);
        cb.load(q);
        cb.instanceOf("java/lang/Double");
        cb.ifZero(Cond::Eq, no);
        cb.load(p);
        cb.checkcast("java/lang/Double");
        cb.invokeVirtual("java/lang/Double", "doubleValue", "()D");
        cb.load(q);
        cb.checkcast("java/lang/Double");
        cb.invokeVirtual("java/lang/Double", "doubleValue", "()D");
        cb.op(Op::DCmpL);
        cb.ifZero(Cond::Ne, no);
        retConst(cb, 1);
        cb.bind(no);
        retConst(cb, 0);
        cb.bind(gen);
        fallback(cb, p, q);
        return finishMethod(cw, cb, cls(eqcls) + SlotHelper);
    }
};

EqPlan::EqPlan() : impl(std::make_unique<Impl>()) {}
EqPlan::~EqPlan() = default;

std::string EqPlan::methodName(int64_t id) { return "eq$" + std::to_string(id); }

void EqPlan::build(mlir::ModuleOp module, const std::string &package, const std::vector<std::string> &shape_keys) {
    cls = package + "Eq";
    Impl &m = *impl;
    m.keys.insert(shape_keys.begin(), shape_keys.end());
    for (mlir::Operation &top : module.getBody()->getOperations()) {
        if (top.getName().getStringRef() != "eco.type_table") {
            continue;
        }
        auto rows = [&](llvm::StringRef name) {
            std::vector<Row> out;
            if (auto arr = top.getAttrOfType<mlir::ArrayAttr>(name)) {
                for (mlir::Attribute row : arr) {
                    Row r;
                    if (auto inner = llvm::dyn_cast<mlir::ArrayAttr>(row)) {
                        for (mlir::Attribute e : inner) {
                            auto i = llvm::dyn_cast<mlir::IntegerAttr>(e);
                            r.push_back(i ? i.getInt() : 0);
                        }
                    }
                    out.push_back(std::move(r));
                }
            }
            return out;
        };
        m.types = rows("types");
        m.fields = rows("fields");
        m.ctors = rows("ctors");
        m.meta = rows("type_meta");
        if (auto arr = top.getAttrOfType<mlir::ArrayAttr>("strings")) {
            for (mlir::Attribute s : arr) {
                auto str = llvm::dyn_cast<mlir::StringAttr>(s);
                m.strings.push_back(str ? str.getValue().str() : "");
            }
        }
    }
    std::set<int64_t> roots;
    module.walk([&](mlir::Operation *op) {
        if (op->getName().getStringRef() != "eco.value.eq") {
            return;
        }
        ++m.sites;
        auto id = op->getAttrOfType<mlir::IntegerAttr>("type_id");
        if (!id) {
            ++m.site_untyped;
            return;
        }
        roots.insert(id.getInt());
    });
    if (roots.empty()) {
        return;
    }
    m.plan({roots.begin(), roots.end()});
    module.walk([&](mlir::Operation *op) {
        if (op->getName().getStringRef() != "eco.value.eq") {
            return;
        }
        if (auto id = op->getAttrOfType<mlir::IntegerAttr>("type_id")) {
            switch (site(id.getInt())) {
            case SiteKind::Method: ++m.site_method; break;
            case SiteKind::String: ++m.site_string; break;
            case SiteKind::Generic: ++m.site_generic; break;
            }
        }
    });
}

SiteKind EqPlan::site(int64_t id) const {
    auto it = impl->infos.find(id);
    if (it == impl->infos.end()) {
        return SiteKind::Generic;
    }
    if (it->second.k == K::Str) {
        return SiteKind::String;
    }
    return it->second.method ? SiteKind::Method : SiteKind::Generic;
}

std::string EqPlan::emitClass(ModuleBuilder &builder) const {
    const Impl &m = *impl;
    if (m.methods.empty()) {
        return "";
    }
    std::unique_ptr<ClassBuilder> owner = builder.newClass(cls);
    ClassBuilder &cw = *owner;
    cw.setSourceFile("eco-equality");
    for (int64_t id : m.methods) {
        if (std::string e = m.emitMethod(cw, id, cls); !e.empty()) {
            return e;
        }
    }
    if (m.uses_slot) {
        if (std::string e = m.emitSlotHelper(cw, cls); !e.empty()) {
            return e;
        }
    }
    if (Status s = cw.finish(); !s) {
        return "class " + cls + ": " + s.error().message;
    }
    return "";
}

std::string EqPlan::statsText() const {
    const Impl &m = *impl;
    if (m.site_untyped == m.sites) {
        return ""; // valueEqTypes off: nothing to report, the output is as before.
    }
    return "; eco.value.eq sites: " + std::to_string(m.sites) + " (" + std::to_string(m.site_method) + " typed method, " +
           std::to_string(m.site_string) + " String, " + std::to_string(m.site_generic) + " generic with type_id, " +
           std::to_string(m.site_untyped) + " without type_id); eq$ methods: " + std::to_string(m.methods.size());
}

} // namespace eco::jvm::equality
