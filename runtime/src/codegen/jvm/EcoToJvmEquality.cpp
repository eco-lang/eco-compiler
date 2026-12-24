//===- EcoToJvmEquality.cpp - typed equality methods for eco.value.eq -------===//
//
// A plan is made in two steps. `Impl::classify` looks at one type by itself and says
// how its values could be compared. `Impl::plan` then looks at the types together:
// it finds the ones that contain themselves and gives a method to the others that a
// site needs. After that the emitting functions change nothing in the plan but
// `uses_slot`.
//
// The methods must agree with `equal` in runtime/jvm/src/eco/runtime/Structural.java.
// Its function `leaf` has the rules for a pair of fields, which differ from those for
// the two operands of `==` in one way: two boxed Floats are compared by IEEE 754
// before identity is considered. Two fields held as primitives of one kind do not
// reach `leaf`. The loops over the fields, such as `customs` and `lists`, compare them.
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

/// The internal name of the Java class whose method `equal` compares any two Elm values.
constexpr const char *StructuralC = "eco/runtime/Structural";
/// The descriptor of `Structural.equal` and of every generated method. It is the same text as `EqPlan::Desc`.
constexpr const char *EqDesc = "(Ljava/lang/Object;Ljava/lang/Object;)Z";
/// The name of the generated method that compares two fields whose type is a type variable or is not in the table.
constexpr const char *SlotHelper = "slot$";
/// The lowest reserved constructor tag. The tags from here up mark values that the kernels know, such as JSON values
/// and the nodes of a `Dict`, and `Structural.equal` compares some of these by special rules. A type with such a tag
/// gets no method.
///
/// The generated methods do not look for special rules, so `Structural.registerCustomEquality` must not be given a
/// lower tag that a type with a method may have.
constexpr int64_t ReservedTagMin = 0xFFF0;
/// The estimated size of a custom type's method, in bytes of bytecode, above which the comparison of each constructor's
/// fields moves to a helper method, if at least two constructors have fields. It is below the largest size at which
/// HotSpot inlines a frequently called method, which is 325 by default on x86-64, because the estimate is rough.
constexpr size_t SplitBytes = 250;

/// One row of an array of the type table. The members of `EqPlan::Impl` say what the numbers mean.
using Row = std::vector<int64_t>;

/// Returns the number at position `i` of `r`, or 0 if the row is shorter.
int64_t at(const Row &r, size_t i) { return i < r.size() ? r[i] : 0; }

/// How two values of a type are compared.
enum class K {
    Int,
    Float,
    Char,
    Str,   ///< By `Rt.stringEq`.
    Plain, ///< By `Structural.equal`. Bool, `()`, functions and every structure without a method are compared so.
    Poly,  ///< A type variable, or a type id that is not in the table. In a field, the value may be a boxed Float.
    List,
    Tuple,
    Record,
    Custom,
};

/// A constructor that has fields.
struct Ctor {
    int64_t tag = 0;
    std::vector<int64_t> fields; ///< The type ids of the fields, in slot order.
    std::string letters;         ///< The slot letter of each field (EcoToJvmShapes.h).
    std::string cls;             ///< The internal name of the layout's class.
};

/// What is known about one type of the table.
///
/// `fields`, `letters` and `cls` have a meaning only if `k` is `Tuple`, `Record` or `List`, and `ctors`, `max_tag` and
/// `split` only if it is `Custom`.
struct Info {
    K k = K::Poly;
    bool structural = false; ///< Whether `k` is `List`, `Tuple`, `Record` or `Custom`. Others get no method.
    bool method = false;     ///< Whether the type has a method. Set by `plan`.
    std::vector<int64_t> fields; ///< The type ids of the fields, in slot order. A list has one, its element's.
    std::string letters;     ///< The slot letter of each of `fields`.
    std::string cls;         ///< The internal name of the class of the object, or of a list's cells.
    std::vector<Ctor> ctors; ///< The constructors that have fields, in the order of their tags.
    int64_t max_tag = 0;     ///< The largest tag of any constructor, those without fields included.
    bool split = false;      ///< Whether each of `ctors` has a helper method.
};

} // namespace

/// The contents of a plan: a copy of the type table, what was found out about the types, and the functions that work on
/// them.
struct EqPlan::Impl {
    // The type table. A type id is the position of a row in `types`. "First" stands for the position in `fields` or
    // `ctors` of the first of several rows. A name is a position in `strings`, except that it is -1 in `meta` for a
    // type without a name, and 0, with no meaning, in the fields of a tuple.
    //
    //   types    [type id, type kind, ...], where the rest depends on the kind:
    //              0 primitive   which one: 0 Int, 1 Float, 2 Char, 3 Bool, 4 String, 5 `()`
    //              1 list        the element's type id
    //              2 tuple       arity, first field, number of fields
    //              3 record      first field, number of fields
    //              4 custom      first constructor, number of constructors
    //            The rows of other kinds are not read further.
    //   fields   [name, type id]
    //   ctors    [tag, name, first field, number of fields]
    //   meta     [name, number of the built-in type or 0, ...], one row for each type
    std::vector<Row> types, fields, ctors, meta;
    std::vector<std::string> strings;

    /// The keys of the layouts for which the program has a generated class.
    std::set<std::string> keys;
    /// The types looked at so far, by id: those of the sites, and those reached from them.
    std::map<int64_t, Info> infos;
    /// The ids of the types that have a method, in ascending order.
    std::vector<int64_t> methods;
    /// Numbers of `eco.value.eq` operations: all, those lowered by a method, as Strings and generically, and those
    /// without a `type_id`. `site_generic` does not include the last.
    size_t sites = 0, site_method = 0, site_string = 0, site_generic = 0, site_untyped = 0;
    /// Whether an emitted method calls the helper `slot$`, which must then be emitted after it. Mutable because the
    /// emitting functions, which are `const`, find it out.
    mutable bool uses_slot = false;

    /// Returns whether `id` is the id of a type in the table.
    bool valid(int64_t id) const { return id >= 0 && static_cast<size_t>(id) < types.size(); }

    /// Returns the slot letter of a field of type `id`. The rule must be the one by which `shapes::collectLayoutKeys`
    /// reads the table, or `hasClass` would look for other keys than it returns.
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

    /// Returns the slot letters of fields that have the types `ids`.
    std::string lettersOf(const std::vector<int64_t> &ids) const {
        std::string s;
        for (int64_t f : ids) {
            s += letterOf(f);
        }
        return s;
    }

    /// Appends to `out` the type ids of the `count` fields from position `first` of the table. Returns false, and
    /// leaves `out` as it is, if the table does not have all of them.
    bool fieldRange(int64_t first, int64_t count, std::vector<int64_t> &out) const {
        if (first < 0 || count < 0 || static_cast<size_t>(first + count) > fields.size()) {
            return false;
        }
        for (int64_t f = first; f < first + count; ++f) {
            out.push_back(at(fields[f], 1));
        }
        return true;
    }

    /// Returns the name of the constructor in row `c`, or an empty string if the table does not have it.
    std::string ctorName(const Row &c) const {
        int64_t n = at(c, 1);
        return n >= 0 && static_cast<size_t>(n) < strings.size() ? strings[n] : "";
    }

    /// Returns whether there is a class for the layout of a record, or if `record` is false of a constructor, with the
    /// slots `letters`. An empty layout and a wide one have none. A small one has a class of the runtime, and any other
    /// needs a generated class.
    bool hasClass(bool record, const std::string &letters) const {
        if (letters.empty() || letters.size() > shapes::MaxTypedArity) {
            return false;
        }
        return letters.size() <= shapes::SmallFixedSlots || keys.count(shapes::layoutKey(record, letters)) != 0;
    }

    /// Returns what is known about type `id`, classifying it at the first call. The reference is valid as long as the
    /// plan, and shows later changes by `plan`.
    const Info &info(int64_t id) {
        auto it = infos.find(id);
        if (it != infos.end()) {
            return it->second;
        }
        Info in = classify(id);
        return infos.emplace(id, std::move(in)).first->second;
    }

    /// Works out how values of type `id` can be compared, without regard to whether the type contains itself.
    ///
    /// A structure is `Plain` if it cannot have a method, for one of the reasons in the header, because the table does
    /// not describe it as expected, or because there is no class for its layout. An id that is not in the table gives
    /// `Poly`.
    Info classify(int64_t id) const {
        Info in;
        if (!valid(id)) {
            return in;
        }
        const Row &t = types[id];
        if (t.size() < 3) {
            // `letterOf` takes so short a row for the type Int too.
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
                return in;
            }
            in.k = K::Record;
            in.cls = shapes::shapeClass(true, in.letters);
            in.structural = true;
            return in;
        }
        case 4: {
            in.k = K::Plain;
            if (id < static_cast<int64_t>(meta.size()) && meta[id].size() >= 3 && meta[id][1] >= 2) {
                return in; // A built-in type other than Maybe, which is number 1.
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
                    continue; // Its value is a constant, not a `Custom` object.
                }
                Ctor ct;
                ct.tag = tag;
                if (!fieldRange(at(r, 2), at(r, 3), ct.fields)) {
                    return in;
                }
                ct.letters = lettersOf(ct.fields);
                if (!hasClass(false, ct.letters)) {
                    return in;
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
            // An estimate of the method's bytecode with all fields compared inline, not a measurement.
            size_t est = 70;
            for (const Ctor &c : in.ctors) {
                est += 24 + 16 * c.fields.size();
            }
            in.split = est > SplitBytes && in.ctors.size() > 1;
            return in;
        }
        case 6:
            return in; // A type variable.
        default:
            in.k = K::Plain; // A function, an erased wrapper, a nullable type, a tagged union or an unknown kind.
            return in;
        }
    }

    /// Returns the type ids of the fields of type `id`, which must be structural: for a custom type those of all its
    /// constructors, and for a list that of its element. An id may occur several times. Types that cannot have a method
    /// are included.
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

    /// Decides which types have a method, given the type ids of the sites in `roots`, and fills `methods`.
    ///
    /// A structural type is linked to each structural type that one of its fields or its element has. A type on a cycle
    /// of such links becomes `Plain`. Then each type in `roots` that is still structural gets a method, and so does
    /// each structural type reached from one of these through structural types.
    void plan(const std::vector<int64_t> &roots) {
        // Tarjan's algorithm for strongly connected components, with a stack of frames in place of recursion. A type
        // is on a cycle if its component has several members or if it is linked to itself.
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
                        cyclic.insert(w);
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

    // Emission. In these functions `eqcls` is the internal name of the class that holds the methods. `plan` must have
    // run.

    /// Emits code that compares one field of the objects in `x` and `y`, and jumps to `unequal` if the values differ.
    /// Otherwise control goes on after the code.
    ///
    /// Both objects must be of the class `owner`. The field is called `field`, has the slot letter `letter` and is of
    /// the type `type`.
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
            // `dcmpl` gives -1 if an operand is NaN, and 0 for 0.0 and -0.0, which is what IEEE 754 equality needs.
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

    /// Emits code that returns the result of `Structural.equal` for the objects in `a` and `b`.
    static void fallback(MethodBuilder &cb, Local a, Local b) {
        cb.load(a);
        cb.load(b);
        cb.invokeStatic(StructuralC, "equal", EqDesc);
        cb.returnValue();
    }

    /// Emits code that returns the constant `v`, 1 for equal and 0 for unequal.
    static void retConst(MethodBuilder &cb, int v) {
        cb.iconst(v);
        cb.returnValue();
    }

    /// Emits code that returns 1 if `a` and `b` hold the same object, and otherwise goes on after the code.
    static void identity(MethodBuilder &cb, Local a, Local b) {
        Label ne = cb.newLabel();
        cb.load(a);
        cb.load(b);
        cb.ifACmp(Cond::Ne, ne);
        retConst(cb, 1);
        cb.bind(ne);
    }

    /// Emits code that jumps to `fb` unless the objects in `a` and `b` are both instances of the class `cls`. Sets `x`
    /// and `y` to new locals of that class, in which the code stores the two objects.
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

    /// Emits code that compares two objects field by field and returns the result. It jumps to `fb` if they are not
    /// both instances of `cls`.
    ///
    /// `letters` and `types` give the slot letter and the type id of each field. `tuple` says that `cls` is a tuple
    /// class, whose fields have other names. For a constructor, the code does not look at the tags.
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

    /// Finishes the method `cb` and adds it to the class `cw`. Returns an empty string, or a message that starts with
    /// `what` if either step fails.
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

    /// Emits the method of type `id`, which must be in `methods`, and its helper methods if it is split. Returns an
    /// empty string, or a message that names the method that failed.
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
            // The loop goes along both lists in step. Identity is tested for each pair of nodes, so it ends at a
            // shared rest as well as when both lists end.
            //
            // The field `tail` is null in a chunk view whose run continues. `Cons.tail()` would then create a view for
            // each element, so the comparison is left to `Structural.equal`, which walks runs by index. It starts at
            // the current pair, whose heads are compared a second time. The field is read only for this test:
            // test/scripts/check-jvm-chunk-views.sh can reject any read of it that no null test follows closely.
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
            // The tags differ. If neither is above the type's largest, both are below `ReservedTagMin`, and
            // `Structural.equal` would find the values unequal.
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

    /// Returns the class name `c` followed by a dot, to go before a method's name in a message.
    static std::string cls(const std::string &c) { return c + "."; }

    /// Emits the helper `slot$`, which compares the values of two fields whose type is a type variable or is not in the
    /// table. Returns an empty string, or a message that names the method if it fails.
    ///
    /// If the first value is a boxed Float, the result is whether the second is one too and equals it by IEEE 754. So a
    /// NaN is unequal to itself even if both fields hold the same object. Any other pair goes to `Structural.equal`.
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
        return "";
    }
    return "; eco.value.eq sites: " + std::to_string(m.sites) + " (" + std::to_string(m.site_method) + " typed method, " +
           std::to_string(m.site_string) + " String, " + std::to_string(m.site_generic) + " generic with type_id, " +
           std::to_string(m.site_untyped) + " without type_id); eq$ methods: " + std::to_string(m.methods.size());
}

} // namespace eco::jvm::equality
