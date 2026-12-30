// The compiler stores some types in compact forms, and a heap object does not say what its Elm type is. Printing,
// building and inspecting a value at run time therefore rest on the program's type graph, the runtime's table of its
// types, and on several pieces of C++ that must agree about the forms. If they disagreed, a value would be read as
// something else, or an Array or Dict made in C++ would be misread by Elm code, often without a crash. These tests
// check the pieces against each other and against values laid out by hand:
//
//   - the walker, `tg::view` with its cursors (`TypeGraph.hpp`), which reads a value one level at a time;
//   - `alloc::buildElmArray`, `alloc::dictFromSorted` and `alloc::compareComparable` (`ElmCoreContainers.hpp`);
//   - `dyn::Builder` (`DynamicBuilder.hpp`), which builds a value from a stream of parts;
//   - the `Dynamic` object, a value kept with its type id (`DynamicHeap.hpp`), and the kernels that read it.
//
// Each test starts a new heap and registers the graph that `Common` describes by hand, so no compiled program is
// needed. Some terms used below:
//
//   - A *slot kind* says how a field is stored: 0 for a heap word, 1 for a raw Int, 2 for a raw Float, 3 for a raw
//     Char.
//   - A *null-cons word* is a constant that holds an index. In these tests it stands for a constructor without fields
//     and holds that constructor's index. Some such constructors have another constant: `Nothing` of an ordinary
//     `Maybe` is the Empty constant.
//   - An *erased* type has one constructor of one field, and its value is stored as that field.
//   - A *nullable* type has a constructor without fields, stored as a constant, the *null word*, and one with a single
//     field, stored as that field.
//   - In a *tagged union* the heap word itself carries the constructor's index, in bits 43-52. A *bare* constructor is
//     its field's word with the index added, and has no object of its own.
//
// What the tests establish:
//
//   - The walker reads a record, `Maybe Int`, a type with one constructor without fields, and the metadata of a few
//     types; it reports a Json.Value as opaque and a function as a function.
//   - The walker reads an erased type in a record, both constructors of a tagged union, and both of a nullable type.
//   - The cursors give back, in order, the elements of a List, of Arrays of 0 to 1,100 Ints and of Dicts of 0 to 1,000
//     entries. Those Dicts satisfy the two red-black rules, and the root of each one with entries is Black.
//   - `compareComparable` orders Ints, Floats with NaN and the zeros, Strings, Lists of Int and an (Int, String) tuple.
//   - Dynamics are compared by `==`, two equal ones hash alike, and a tagged payload keeps its tag through collections.
//   - The builder makes records, Lists, Dicts, Sets, Arrays, tuples and constructors, 10,000 nested constructors and a
//     List of 1,000,000 Ints, and refuses six wrong inputs.
//   - The builder makes the erased, nullable and tagged forms that the walker reads.
//   - The Dynamic kernels declared below give the expected answers for a record, a constructor and some of the types of
//     `Common`.
//
// Among what is not tested: a type id outside the graph, except in one call of the `typeKind` kernel; type variables;
// `Char`; `Hash.Hashed` values; a nullable type whose null word is a null-cons or spare word; the `startShift` field of
// an Array; whether a Red node of a Dict is a right child, which a tree made by elm/core's `Dict.insert` never has and
// which can make `Dict.remove` lose entries; the builder's JSON, Bytes and `Dynamic` parts; and its other two stores.

#include "TypeGraphTest.hpp"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/DynamicBuilder.hpp"
#include "../../runtime/src/allocator/DynamicHeap.hpp"
#include "../../runtime/src/allocator/ElmCoreContainers.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../runtime/src/allocator/RuntimeExports.h"
#include "../../runtime/src/allocator/TypeGraph.hpp"
#include "../../runtime/src/allocator/ValueHash.hpp"
#include "../../elm-kernel/src/KernelExports.h"
#include "TestHelpers.hpp"
#include "TypeGraphFixture.hpp"

#include <cmath>
#include <cstring>
#include <string>
#include <vector>

// The kernels under test, which no header declares. Each heap word is passed and returned as its 64 bits. Their
// contracts are at their definitions in `DynamicExports.cpp`.
extern "C" {
uint64_t Eco_Kernel_Dynamic_from_typed(uint64_t v, int64_t typeId);
uint64_t Eco_Kernel_Dynamic_witnessFor_typed(uint64_t unit, int64_t typeId);
int64_t Eco_Kernel_Dynamic_typeIdOf(uint64_t d);
uint64_t Eco_Kernel_Dynamic_unsafeValue(uint64_t d);
uint64_t Eco_Kernel_Dynamic_children(uint64_t d);
uint64_t Eco_Kernel_Dynamic_childAt(int64_t i, uint64_t d);
int64_t Eco_Kernel_Dynamic_fieldIndex(uint64_t name, uint64_t d);
uint64_t Eco_Kernel_Dynamic_ctorNameOf(uint64_t d);
uint64_t Eco_Kernel_Dynamic_toString(uint64_t d);
int64_t Eco_Kernel_Dynamic_typeKind(int64_t id);
uint64_t Eco_Kernel_Dynamic_typeName(int64_t id);
uint64_t Eco_Kernel_Dynamic_typeArgs(int64_t id);
uint64_t Eco_Kernel_Dynamic_fieldNames(int64_t id);
uint64_t Eco_Kernel_Dynamic_ctorNames(int64_t id);
uint64_t Eco_Kernel_Dynamic_ctorArgs(int64_t id, int64_t ctor);
uint64_t Eco_Kernel_Dynamic_isSupported();
}

using namespace Elm;
using fixture::CtorSpec;
using fixture::FixtureGraph;
using fixture::ScopedGraph;

namespace {

/// Returns `p` in the type that the runtime's exported functions take. Its bits are unchanged.
HPtr hp(HPointer p) { return HPtr::fromHPointer(p); }
/// Returns whether `a` and `b` are equal by the kernel function behind Elm's `==`.
bool equal(HPointer a, HPointer b) { return boolValueBits(Elm_Kernel_Utils_equal(hp(a), hp(b)).toBits()) != 0; }

/// Returns the text of `v` printed as a value of the type `type`, which is a type id of the registered graph.
///
/// A GC point, which is a call that may collect. Each UTF-16 unit is cut to its low 8 bits, so only ASCII text is
/// right.
std::string toStringTyped(HPointer v, uint32_t type) {
    HPointer s = eco_value_to_string_typed(hp(v), static_cast<int64_t>(type)).toHPointer();
    std::string out;
    if (isConstantBits(hpBits(s))) return out;
    void* obj = Allocator::instance().resolve(s);
    StringOps::forEachSegment(obj, [&](const u16* p, u32 n) {
        for (u32 i = 0; i < n; ++i) out.push_back(static_cast<char>(p[i]));
    });
    return out;
}

/// Returns a new Elm String of the UTF-8 text `s`, or the Empty constant for "". The word is not rooted. A GC point.
HPointer str(const char* s) { return alloc::allocStringFromUTF8(s); }

/// Returns the text of the Elm String that the heap word `bits` refers to, each UTF-16 unit cut to its low 8 bits.
///
/// Any embedded constant gives "". Any other `bits` must be a current word that refers to a String; a constructor index
/// in it is ignored.
std::string strOf(uint64_t bits) {
    std::string out;
    if (isConstantBits(bits)) return out;
    void* obj = Allocator::instance().resolve(hpFromBits(bits));
    StringOps::forEachSegment(obj, [&](const u16* p, u32 n) {
        for (u32 i = 0; i < n; ++i) out.push_back(static_cast<char>(p[i]));
    });
    return out;
}

/// The types that the tests use, described by hand in one type graph.
///
/// Each `t` member is the type id of one type. The constructor adds every type but does not lay the graph out: a test
/// calls `fg.finish()` once and registers the result with a `ScopedGraph`. The graph points into `fg`, so the `Common`
/// must outlive its registration and must not be moved while registered.
struct Common {
    FixtureGraph fg;  ///< Owns the graph's arrays and strings.
    uint32_t tInt, tFloat, tString, tUnit, tListInt, tRecord, tMaybeInt, tShape, tColour, tDictIntInt, tSetInt,
        tJsArrayInt, tNode, tJsArrayNode, tArrayInt, tQ, tRecQ, tTagged, tNullable, tTupleIS, tValue, tFn;

    /// Adds the types to `fg` and records their ids.
    Common() {
        tInt = fg.prim(EcoPrimKind::Int);
        tFloat = fg.prim(EcoPrimKind::Float);
        tString = fg.prim(EcoPrimKind::String);
        tUnit = fg.prim(EcoPrimKind::Unit);
        tListInt = fg.list(tInt);
        // { name : String, age : Int }, with the fields given in layout order: the raw Int comes first.
        tRecord = fg.record({{"age", tInt}, {"name", tString}});
        tMaybeInt = fg.custom("Maybe.Maybe", {{"Just", 0, {tInt}}, {"Nothing", 1, {}}}, EcoTypeKind::Custom,
                              EcoBuiltin::Maybe, 0, {tInt});
        tShape = fg.custom("Main.Shape", {{"Circle", 0, {tFloat}}, {"Square", 1, {}}});
        tColour = fg.custom("Dict.NColor", {{"Red", 0, {}}, {"Black", 1, {}}});
        tDictIntInt = fg.reserve();
        fg.customAt(tDictIntInt, "Dict.Dict",
                    {{"RBNode_elm_builtin", 0xFFFF, {tColour, tInt, tInt, tDictIntInt, tDictIntInt}},
                     {"RBEmpty_elm_builtin", 1, {}}},
                    EcoTypeKind::Custom, EcoBuiltin::Dict, 0, {tInt, tInt});
        uint32_t tDictIntUnit = fg.reserve();
        fg.customAt(tDictIntUnit, "Dict.Dict",
                    {{"RBNode_elm_builtin", 0xFFFF, {tColour, tInt, tUnit, tDictIntUnit, tDictIntUnit}},
                     {"RBEmpty_elm_builtin", 1, {}}},
                    EcoTypeKind::Custom, EcoBuiltin::Dict, 0, {tInt, tUnit});
        tSetInt = fg.custom("Set.Set", {{"Set_elm_builtin", 0, {tDictIntUnit}}}, EcoTypeKind::Custom,
                            EcoBuiltin::Set, 0, {tInt});
        tJsArrayInt = fg.custom("Elm.JsArray.JsArray", {{"JsArray", 0, {tInt}}});
        tNode = fg.reserve();
        tJsArrayNode = fg.custom("Elm.JsArray.JsArray", {{"JsArray", 0, {tNode}}});
        fg.customAt(tNode, "Array.Node", {{"SubTree", 0, {tJsArrayNode}}, {"Leaf", 1, {tJsArrayInt}}});
        tArrayInt = fg.custom("Array.Array", {{"Array_elm_builtin", 0, {tInt, tInt, tJsArrayNode, tJsArrayInt}}},
                              EcoTypeKind::Custom, EcoBuiltin::Array, 0, {tInt});
        tQ = fg.custom("Main.Q", {{"Q", 0, {tFloat}}}, EcoTypeKind::Wrapper);
        // { a : String, q : Q } with `type Q = Q Float` erased, so `q` is a raw Float and comes first.
        tRecQ = fg.record({{"q", tQ}, {"a", tString}});
        // type T = B | A String, a tagged union whose A is bare.
        tTagged = fg.custom("Main.T", {{"B", 0, {}}, {"A", 1, {tString}, true}}, EcoTypeKind::Tagged);
        // Maybe String made nullable with Empty as its null word. Empty is also the word of "", so this graph cannot
        // tell `Just ""` from `Nothing`, and no test uses `Just ""`.
        tNullable = fg.nullable(tString, "Nothing", "Just", false, 0);
        tTupleIS = fg.tuple({tInt, tString});
        tValue = fg.custom("Json.Encode.Value", {{"Value", 0, {}}}, EcoTypeKind::Custom, EcoBuiltin::JsonValue);
        tFn = fg.function({tInt}, tInt);
        tListMaybeInt = fg.list(tMaybeInt);
        tTree = fg.reserve();
        fg.customAt(tTree, "Main.Tree", {{"Leaf", 0, {}}, {"Node", 1, {tTree, tInt, tTree}}});
        // type U = P Int Int | R String Int | S, a tagged union in which P and R have objects of their own.
        tTaggedBoxed = fg.custom("Main.U", {{"P", 0, {tInt, tInt}}, {"R", 1, {tString, tInt}}, {"S", 2, {}}},
                                 EcoTypeKind::Tagged);
        tListTagged = fg.list(tTagged);
    }
    uint32_t tListMaybeInt, tTree, tTaggedBoxed, tListTagged;
};

/// Checks how the walker reads a record, `Maybe Int` and `Main.Shape`, and what it reports for their metadata.
///
/// Children are checked by slot kind, and by value except for the Float in `Circle`. The metadata checked is the
/// name of `Main.Shape`, that a record type has none, and the type argument and builtin of `Maybe Int`.
/// A value at the Json.Value type must be `Opaque`, and one at a function type `Function`.
void test_walker_record_and_custom() {
    initAllocator();
    Common c;
    ScopedGraph scope(c.fg.finish());

    std::vector<Unboxable> vals(2);
    vals[0].i = 42;
    vals[1].p = str("Ann");
    HPointer rec = alloc::record(vals, std::vector<u8>{1, 0});
    tg::View v = tg::view(tg::Slot{hpBits(rec), 0, c.tRecord});
    TEST_ASSERT(v.form == tg::Form::Record);
    TEST_ASSERT(v.count == 2);
    TEST_ASSERT(std::string(tg::childName(v, 0)) == "age");
    TEST_ASSERT(std::string(tg::childName(v, 1)) == "name");
    tg::Slot age = tg::child(v, 0);
    TEST_ASSERT(age.kind == 1 && static_cast<i64>(age.bits) == 42 && age.type == c.tInt);
    tg::Slot name = tg::child(v, 1);
    TEST_ASSERT(name.kind == 0 && name.type == c.tString && strOf(name.bits) == "Ann");
    TEST_ASSERT(toStringTyped(rec, c.tRecord) == "{ age = 42, name = \"Ann\" }");

    // Maybe: Nothing is the Empty constant; Just holds a raw Int.
    tg::View nothing = tg::view(tg::Slot{hpBits(alloc::nothing()), 0, c.tMaybeInt});
    TEST_ASSERT(nothing.form == tg::Form::Ctor && std::string(nothing.ctorName) == "Nothing" && nothing.count == 0);
    HPointer just = alloc::justKind(alloc::unboxedInt(5), 1);
    tg::View jv = tg::view(tg::Slot{hpBits(just), 0, c.tMaybeInt});
    TEST_ASSERT(jv.form == tg::Form::Ctor && std::string(jv.ctorName) == "Just" && jv.count == 1);
    tg::Slot j0 = tg::child(jv, 0);
    TEST_ASSERT(j0.kind == 1 && static_cast<i64>(j0.bits) == 5);

    // Square is a null-cons word, although Circle has an object.
    tg::View sq = tg::view(tg::Slot{nullConsWordFor(1), 0, c.tShape});
    TEST_ASSERT(sq.form == tg::Form::Ctor && std::string(sq.ctorName) == "Square");
    HPointer circle = alloc::custom1(0, Unboxable{.f = 1.5}, 2);
    tg::View cv = tg::view(tg::Slot{hpBits(circle), 0, c.tShape});
    TEST_ASSERT(cv.form == tg::Form::Ctor && std::string(cv.ctorName) == "Circle");
    TEST_ASSERT(tg::child(cv, 0).kind == 2);

    TEST_ASSERT(std::string(tg::typeName(c.tShape)) == "Main.Shape");
    TEST_ASSERT(tg::typeName(c.tRecord) == nullptr);
    TEST_ASSERT(tg::typeArgCount(c.tMaybeInt) == 1 && tg::typeArg(c.tMaybeInt, 0) == c.tInt);
    TEST_ASSERT(tg::builtinOf(c.tMaybeInt) == EcoBuiltin::Maybe);
    TEST_ASSERT(tg::view(tg::Slot{hpBits(alloc::nothing()), 0, c.tValue}).form == tg::Form::Opaque);
    TEST_ASSERT(tg::view(tg::Slot{0, 0, c.tFn}).form == tg::Form::Function);
}

/// Checks that the walker reports the declared constructors of an erased, a tagged and a nullable type, for words made
/// by hand in those forms.
///
/// The erased type is a field of a record, whose children must come in the order of the field names and not of the
/// slots. The typed printer must also show it.
void test_walker_optimised_forms() {
    initAllocator();
    Common c;
    ScopedGraph scope(c.fg.finish());

    // An erased type in a record: the slot of `q` holds a raw Float, which is read as `Q 2.5`.
    std::vector<Unboxable> vals(2);
    vals[0].f = 2.5;
    vals[1].p = str("x");
    HPointer rec = alloc::record(vals, std::vector<u8>{2, 0});
    tg::View rv = tg::view(tg::Slot{hpBits(rec), 0, c.tRecQ});
    TEST_ASSERT(std::string(tg::childName(rv, 0)) == "a");
    tg::Slot q = tg::child(rv, 1);
    TEST_ASSERT(q.kind == 2 && q.type == c.tQ);
    tg::View qv = tg::view(q);
    TEST_ASSERT(qv.form == tg::Form::Ctor && std::string(qv.ctorName) == "Q" && qv.count == 1);
    tg::Slot qf = tg::child(qv, 0);
    double f;
    std::memcpy(&f, &qf.bits, sizeof f);
    TEST_ASSERT(qf.kind == 2 && f == 2.5 && qf.type == c.tFloat);
    TEST_ASSERT(toStringTyped(rec, c.tRecQ) == "{ a = \"x\", q = Q 2.5 }");

    // A tagged union: B is the null-cons word of index 0, and A "s" is the String's word with index 1 added.
    tg::View bv = tg::view(tg::Slot{nullConsWordFor(0), 0, c.tTagged});
    TEST_ASSERT(bv.form == tg::Form::Ctor && std::string(bv.ctorName) == "B" && bv.count == 0);
    HPointer s = str("s");
    uint64_t aWord = hpBits(s) | (1ULL << 43);
    tg::View av = tg::view(tg::Slot{aWord, 0, c.tTagged});
    TEST_ASSERT(av.form == tg::Form::Ctor && std::string(av.ctorName) == "A" && av.count == 1);
    TEST_ASSERT(strOf(tg::child(av, 0).bits) == "s");

    // A nullable Maybe String: Nothing is the null word, and Just "t" is the String itself.
    tg::View nn = tg::view(tg::Slot{hpBits(alloc::nothing()), 0, c.tNullable});
    TEST_ASSERT(nn.form == tg::Form::Ctor && std::string(nn.ctorName) == "Nothing" && nn.count == 0);
    tg::View nj = tg::view(tg::Slot{hpBits(str("t")), 0, c.tNullable});
    TEST_ASSERT(std::string(nj.ctorName) == "Just" && nj.count == 1 && strOf(tg::child(nj, 0).bits) == "t");
}

/// Checks that the cursors give back what `listFromInts`, `buildElmArray` and `dictFromSorted` were given, that the
/// Dicts satisfy the two red-black rules, and that the root of each one with entries is Black.
///
/// The elements, keys and values are Ints. The Array sizes include 31, 32 and 33, because one `Leaf` node holds 32
/// elements. Only 1,100 fills more than 32 such nodes and so needs a second level. The length field of each Array is
/// checked too, but not its `startShift`.
void test_cursors_and_builders() {
    initAllocator();
    Common c;
    ScopedGraph scope(c.fg.finish());

    HPointer list = alloc::listFromInts({3, 1, 4, 1, 5});
    tg::View lv = tg::view(tg::Slot{hpBits(list), 0, c.tListInt});
    TEST_ASSERT(lv.form == tg::Form::List);
    tg::ListCursor lc(lv);
    std::vector<i64> got;
    tg::Slot e;
    while (lc.next(e)) got.push_back(e.kind ? static_cast<i64>(e.bits) : 0);
    TEST_ASSERT((got == std::vector<i64>{3, 1, 4, 1, 5}));

    for (size_t n : {size_t{0}, size_t{1}, size_t{2}, size_t{31}, size_t{32}, size_t{33}, size_t{1000}, size_t{1100}}) {
        alloc::RootedElems elems;
        for (size_t i = 0; i < n; ++i) elems.push(alloc::unboxedInt(static_cast<i64>(i)), 1);
        HPointer arr = alloc::buildElmArray(elems, 1);
        tg::View av = tg::view(tg::Slot{hpBits(arr), 0, c.tArrayInt});
        TEST_ASSERT(av.form == tg::Form::Array && av.elemType == c.tInt);
        tg::ArrayCursor ac(av);
        size_t i = 0;
        tg::Slot x;
        while (ac.next(x)) {
            TEST_ASSERT(x.kind == 1 && static_cast<i64>(x.bits) == static_cast<i64>(i));
            ++i;
        }
        TEST_ASSERT(i == n);
        const Custom* ac2 = static_cast<const Custom*>(Allocator::instance().resolve(arr));
        TEST_ASSERT(ac2->values[0].i == static_cast<i64>(n));
    }

    for (size_t n : {size_t{0}, size_t{1}, size_t{2}, size_t{3}, size_t{7}, size_t{8}, size_t{100}, size_t{1000}}) {
        alloc::RootedElems kv;
        for (size_t i = 0; i < n; ++i) {
            kv.push(alloc::unboxedInt(static_cast<i64>(i * 2)), 1);
            kv.push(alloc::unboxedInt(static_cast<i64>(i * 10)), 1);
        }
        HPointer dict = alloc::dictFromSorted(kv, 0, n);
        tg::View dv = tg::view(tg::Slot{hpBits(dict), 0, c.tDictIntInt});
        TEST_ASSERT(dv.form == tg::Form::Dict && dv.keyType == c.tInt && dv.valueType == c.tInt);
        tg::DictCursor dc(dv);
        size_t i = 0;
        tg::Slot k, val;
        while (dc.next(k, val)) {
            TEST_ASSERT(static_cast<i64>(k.bits) == static_cast<i64>(i * 2));
            TEST_ASSERT(static_cast<i64>(val.bits) == static_cast<i64>(i * 10));
            ++i;
        }
        TEST_ASSERT(i == n);
        // Every path from the root to an empty subtree must have the same number of Black nodes, and no Red node may
        // have a Red child. An entry of `stack` is a subtree's word, the Black nodes above it, and whether its parent
        // is Red. A colour is a null-cons word, of index 0 for Red and 1 for Black.
        int blackHeight = -1;
        bool ok = true;
        std::vector<std::pair<uint64_t, std::pair<int, bool>>> stack{{hpBits(dict), {0, false}}};
        while (!stack.empty()) {
            auto [w, st] = stack.back();
            stack.pop_back();
            if (isConstantBits(w)) {
                if (blackHeight < 0) blackHeight = st.first;
                ok = ok && blackHeight == st.first;
                continue;
            }
            const Custom* node = static_cast<const Custom*>(Allocator::instance().resolve(hpFromBits(w)));
            bool red = nullConsTagBits(static_cast<uint64_t>(node->values[0].i)) == 0;
            ok = ok && !(red && st.second);
            int bh = st.first + (red ? 0 : 1);
            stack.push_back({static_cast<uint64_t>(node->values[3].i), {bh, red}});
            stack.push_back({static_cast<uint64_t>(node->values[4].i), {bh, red}});
        }
        TEST_ASSERT(ok);
        if (n > 0) {
            const Custom* root = static_cast<const Custom*>(Allocator::instance().resolve(dict));
            TEST_ASSERT(nullConsTagBits(static_cast<uint64_t>(root->values[0].i)) == 1);
        }
    }
}

/// Checks the order that `compareComparable` gives to Ints, Floats, Strings, Lists of Int and (Int, String) tuples.
///
/// A boxed Int must equal the raw one. -0 equals +0, and NaN equals NaN and is above 1e300. A String or List is above a
/// shorter one that it begins with. The tuples have equal first elements, so the second decides. The Strings, Lists and
/// tuples are not rooted, so the test relies on these few allocations not starting a collection.
void test_compare_comparable() {
    initAllocator();
    Common c;
    ScopedGraph scope(c.fg.finish());
    auto cmpI = [&](i64 a, i64 b) {
        return alloc::compareComparable(alloc::unboxedInt(a), 1, alloc::unboxedInt(b), 1, c.tInt);
    };
    TEST_ASSERT(cmpI(1, 2) == -1 && cmpI(2, 1) == 1 && cmpI(3, 3) == 0);
    Unboxable boxed;
    boxed.p = alloc::allocInt(7);
    TEST_ASSERT(alloc::compareComparable(boxed, 0, alloc::unboxedInt(7), 1, c.tInt) == 0);
    auto cmpF = [&](double a, double b) {
        return alloc::compareComparable(Unboxable{.f = a}, 2, Unboxable{.f = b}, 2, c.tFloat);
    };
    TEST_ASSERT(cmpF(-0.0, 0.0) == 0 && cmpF(NAN, NAN) == 0 && cmpF(NAN, 1e300) == 1 && cmpF(1.0, 2.0) == -1);
    Unboxable s1, s2, s3;
    s1.p = str("apple");
    s2.p = str("apples");
    s3.p = alloc::emptyString();
    TEST_ASSERT(alloc::compareComparable(s1, 0, s2, 0, c.tString) == -1);
    TEST_ASSERT(alloc::compareComparable(s3, 0, s1, 0, c.tString) == -1);
    TEST_ASSERT(alloc::compareComparable(s1, 0, s1, 0, c.tString) == 0);
    Unboxable l1, l2;
    l1.p = alloc::listFromInts({1, 2});
    l2.p = alloc::listFromInts({1, 2, 0});
    TEST_ASSERT(alloc::compareComparable(l1, 0, l2, 0, c.tListInt) == -1);
    TEST_ASSERT(alloc::compareComparable(l2, 0, l1, 0, c.tListInt) == 1);
    Unboxable t1, t2;
    t1.p = alloc::tuple2(alloc::unboxedInt(1), Unboxable{.p = str("b")}, 0x1);
    t2.p = alloc::tuple2(alloc::unboxedInt(1), Unboxable{.p = str("a")}, 0x1);
    TEST_ASSERT(alloc::compareComparable(t1, 0, t2, 0, c.tTupleIS) == 1);
}

/// Checks equality and hashing of Dynamics, that a Dynamic keeps the constructor index in its payload's word through
/// three minor collections and a major one, and the layout of a Witness.
///
/// Hashes are compared for one pair of equal Dynamics, before the collections. The two Dynamics of different types have
/// payloads that differ in kind and bits too.
void test_dynamic_heap() {
    Allocator& a = initAllocator();
    Common c;
    ScopedGraph scope(c.fg.finish());
    RootSet& roots = a.getRootSet();

    // Two Dynamics that hold the same raw Int, made by the two functions that take a payload in its own kind.
    HPointer d1 = dyn::makeDynamicSlot(c.tInt, alloc::unboxedInt(5), 1);
    roots.addRoot(&d1);
    HPointer d2 = dyn::dynamicOfSlot(tg::Slot{5, 1, c.tInt});
    roots.addRoot(&d2);
    TEST_ASSERT(dyn::typeIdOf(d1) == c.tInt);
    TEST_ASSERT(equal(d1, d2));
    TEST_ASSERT(eco_hash_value(hp(d1)) == eco_hash_value(hp(d2)));
    HPointer d3 = dyn::makeDynamicSlot(c.tFloat, alloc::unboxedFloat(5.0), 2);
    TEST_ASSERT(!equal(d1, d3));

    // `dt1` holds A "tagged". `dt0` holds the same address with index 0, which is no value of the type: it is there to
    // show that equality looks at the index.
    HPointer s = str("tagged");
    roots.addRoot(&s);
    HPointer tagged1 = hpFromBits(hpBits(s) | (1ULL << 43));
    HPointer dt1 = dyn::makeDynamic(c.tTagged, tagged1);
    roots.addRoot(&dt1);
    HPointer tagged0 = hpFromBits(hpBits(s));
    HPointer dt0 = dyn::makeDynamic(c.tTagged, tagged0);
    roots.addRoot(&dt0);
    for (int round = 0; round < 3; ++round) {
        for (int g = 0; g < 200; ++g) alloc::allocInt(g);
        a.minorGC();
    }
    a.majorGC();
    TEST_ASSERT(wordTag(hpBits(dyn::payloadBoxed(dt1))) == 1);
    TEST_ASSERT(strOf(hpBits(dyn::payloadBoxed(dt1)) & ~WORD_TAG_MASK) == "tagged");
    TEST_ASSERT(!equal(dt1, dt0));
    TEST_ASSERT(equal(d1, d2));

    // A spare word is Empty with a level in bits 43-52, and must not be equal to Empty itself.
    HPointer de = dyn::makeDynamic(c.tNullable, alloc::nothing());
    HPointer dsp = dyn::makeDynamic(c.tNullable, hpFromBits(hpBits(alloc::nothing()) | (1ULL << NULL_CONS_SHIFT)));
    TEST_ASSERT(!equal(de, dsp));

    // A Witness is a `Custom` with constructor tag 0 and its type id as a raw Int.
    HPointer w = dyn::makeWitness(c.tShape);
    const Custom* wc = static_cast<const Custom*>(a.resolve(w));
    TEST_ASSERT(wc->ctor == 0 && wc->header.size == 1 && customSlotKind(wc, 0) == 1 &&
                wc->values[0].i == static_cast<i64>(c.tShape));

    roots.removeRoot(&dt0);
    roots.removeRoot(&dt1);
    roots.removeRoot(&s);
    roots.removeRoot(&d2);
    roots.removeRoot(&d1);
}

/// Checks the values that `dyn::Builder` makes for types in their ordinary forms, and what it refuses.
///
/// Most results are checked by their printed text. The Array is checked with a cursor, and the 10,000 nested `Node`s
/// and the List of 1,000,000 Ints by walking them. A minor collection runs while the builder holds the String of the
/// first record. The collection among the nested `Node`s comes before any part has been given, so the builder then
/// holds no values.
void test_builder() {
    Allocator& a = initAllocator();
    Common c;
    ScopedGraph scope(c.fg.finish());

    {  // A record whose fields are not given in layout order, with a collection between them.
        dyn::Builder b;
        TEST_ASSERT(b.beginRecord(c.tRecord));
        TEST_ASSERT(b.selectField("name"));
        TEST_ASSERT(b.putString(str("Ann")));
        a.minorGC();
        TEST_ASSERT(b.selectField("age"));
        TEST_ASSERT(b.putInt(42));
        TEST_ASSERT(b.end());
        HPointer v;
        TEST_ASSERT(b.finish(&v));
        TEST_ASSERT(toStringTyped(v, c.tRecord) == "{ age = 42, name = \"Ann\" }");
    }
    {  // A List (Maybe Int), with Just begun by `beginMaybe` and by its name.
        dyn::Builder b;
        TEST_ASSERT(b.beginList(c.tListMaybeInt));
        TEST_ASSERT(b.beginMaybe(c.tMaybeInt, true) && b.putInt(1) && b.end());
        TEST_ASSERT(b.beginMaybe(c.tMaybeInt, false));
        TEST_ASSERT(b.beginCtor(c.tMaybeInt, "Just") && b.putInt(3) && b.end());
        TEST_ASSERT(b.end());
        HPointer v;
        TEST_ASSERT(b.finish(&v));
        TEST_ASSERT(toStringTyped(v, c.tListMaybeInt) == "[Just 1,Nothing,Just 3]");
    }
    {  // A Dict and a Set from unsorted keys with a duplicate. The last value given for a key is kept.
        dyn::Builder b;
        TEST_ASSERT(b.beginDict(c.tDictIntInt));
        for (auto [k, v] : std::vector<std::pair<i64, i64>>{{3, 30}, {1, 10}, {3, 33}, {2, 20}})
            TEST_ASSERT(b.putInt(k) && b.putInt(v));
        TEST_ASSERT(b.end());
        HPointer d;
        TEST_ASSERT(b.finish(&d));
        TEST_ASSERT(toStringTyped(d, c.tDictIntInt) == "Dict.fromList [(1,10),(2,20),(3,33)]");
        dyn::Builder s;
        TEST_ASSERT(s.beginSet(c.tSetInt));
        for (i64 k : {3, 1, 2, 1}) TEST_ASSERT(s.putInt(k));
        TEST_ASSERT(s.end());
        HPointer sv;
        TEST_ASSERT(s.finish(&sv));
        TEST_ASSERT(toStringTyped(sv, c.tSetInt) == "Set.fromList [1,2,3]");
    }
    {  // An Array, a tuple, the empty List and constructors.
        dyn::Builder b;
        TEST_ASSERT(b.beginArray(c.tArrayInt));
        for (i64 i = 0; i < 1000; ++i) TEST_ASSERT(b.putInt(i));
        TEST_ASSERT(b.end());
        HPointer arr;
        TEST_ASSERT(b.finish(&arr));
        tg::View av = tg::view(tg::Slot{hpBits(arr), 0, c.tArrayInt});
        tg::ArrayCursor ac(av);
        i64 i = 0;
        tg::Slot x;
        while (ac.next(x)) TEST_ASSERT(static_cast<i64>(x.bits) == i++);
        TEST_ASSERT(i == 1000);
        dyn::Builder t;
        TEST_ASSERT(t.beginTuple(c.tTupleIS) && t.putInt(7) && t.putString(str("s")) && t.end());
        HPointer tv;
        TEST_ASSERT(t.finish(&tv));
        TEST_ASSERT(toStringTyped(tv, c.tTupleIS) == "(7,\"s\")");
        dyn::Builder k;
        TEST_ASSERT(k.beginList(c.tListInt) && k.end());
        HPointer empty;
        TEST_ASSERT(k.finish(&empty) && isEmptyBits(hpBits(empty)));
        dyn::Builder sh;
        TEST_ASSERT(sh.beginCtor(c.tShape, "Circle") && sh.putFloat(1.5) && sh.end());
        HPointer circle;
        TEST_ASSERT(sh.finish(&circle));
        TEST_ASSERT(toStringTyped(circle, c.tShape) == "Circle 1.5");
        dyn::Builder sq;
        TEST_ASSERT(sq.beginCtor(c.tShape, "Square"));
        HPointer square;
        TEST_ASSERT(sq.finish(&square));
        TEST_ASSERT(hpBits(square) == nullConsWordFor(1));
    }
    {  // Deep nesting and a long List, neither of which may exhaust the C++ stack.
        dyn::Builder b;
        const int depth = 10000;
        for (int d = 0; d < depth; ++d) {
            TEST_ASSERT(b.beginCtor(c.tTree, "Node"));
            if (d == depth / 2) a.minorGC();
        }
        TEST_ASSERT(b.beginCtor(c.tTree, "Leaf"));
        for (int d = 0; d < depth; ++d) {
            TEST_ASSERT(b.putInt(d));
            TEST_ASSERT(b.beginCtor(c.tTree, "Leaf"));
            TEST_ASSERT(b.end());
        }
        HPointer tree;
        TEST_ASSERT(b.finish(&tree));
        int seen = 0;
        uint64_t w = hpBits(tree);
        while (!isConstantBits(w)) {
            const Custom* node = static_cast<const Custom*>(a.resolve(hpFromBits(w)));
            TEST_ASSERT(node->values[1].i == depth - 1 - seen);  // The innermost Node is closed first.
            ++seen;
            w = static_cast<uint64_t>(node->values[0].i);
        }
        TEST_ASSERT(seen == depth);
        dyn::Builder l;
        TEST_ASSERT(l.beginList(c.tListInt));
        for (i64 i = 0; i < 1000000; ++i) TEST_ASSERT(l.putInt(i));
        TEST_ASSERT(l.end());
        HPointer list;
        TEST_ASSERT(l.finish(&list));
        i64 n = 0, sum = 0;
        alloc::ListCursor lc(list);
        while (!lc.done()) {
            sum += lc.current().i;
            ++n;
            lc.next();
        }
        TEST_ASSERT(n == 1000000 && sum == 1000000LL * 999999 / 2);
    }
    {  // What is refused. The first failure spends a builder, so each case has its own.
        dyn::Builder b;
        TEST_ASSERT(b.beginRecord(c.tRecord) && b.selectField("age") && b.putInt(1));
        TEST_ASSERT(!b.end());
        TEST_ASSERT(b.error().find("`name` is missing") != std::string::npos);
        dyn::Builder w;
        TEST_ASSERT(w.beginRecord(c.tRecord) && w.selectField("age"));
        TEST_ASSERT(!w.putString(str("x")));
        dyn::Builder u;
        TEST_ASSERT(!u.beginCtor(c.tShape, "Triangle"));
        dyn::Builder o;
        TEST_ASSERT(!o.beginCtor(c.tTagged, "C"));
        dyn::Builder f;
        HPointer none;
        TEST_ASSERT(!f.finish(&none));
        dyn::Builder g;
        TEST_ASSERT(g.beginList(c.tListInt) && !g.finish(&none));
    }
}

/// Checks that `dyn::Builder` makes the erased, nullable and tagged forms. The record, `A`, `P`, `R` and the List are
/// read back through the walker or the printer, though of `P` only the second field is read. The other values are
/// checked by their words or by the objects they refer to.
///
/// The heap is the small one of `pressureHeapConfig`. Collections are forced while a value is being built. The one in
/// the first record comes when the builder holds only a raw Float and a constant; those in the `R` value and in the
/// List of 2,000 elements come when it holds Strings.
void test_builder_optimised_forms() {
    Allocator& a = initAllocator(pressureHeapConfig());
    Common c;
    ScopedGraph scope(c.fg.finish());
    // Runs `steps` on a new builder, which it must leave with one finished value, and returns that value, not rooted.
    auto build = [](auto&& steps) {
        dyn::Builder b;
        TEST_ASSERT(steps(b));
        HPointer v;
        TEST_ASSERT(b.finish(&v));
        return v;
    };

    // { a : String, q : Q } with Q erased must equal the same record laid out by hand.
    HPointer rec = build([&](dyn::Builder& b) {
        return b.beginRecord(c.tRecQ) && b.selectField("q") && b.beginCtor(c.tQ, "Q") && b.putFloat(2.5) && b.end() &&
               (a.minorGC(), true) && b.selectField("a") && b.putString(str("x")) && b.end();
    });
    StackRootGuard recRoot(&rec);
    TEST_ASSERT(toStringTyped(rec, c.tRecQ) == "{ a = \"x\", q = Q 2.5 }");
    std::vector<Unboxable> vals(2);
    vals[0].f = 2.5;
    vals[1].p = str("x");
    HPointer handMade = alloc::record(vals, std::vector<u8>{2, 0});
    TEST_ASSERT(equal(rec, handMade));
    // A Q on its own is its Float, which `finish` boxes. This process permits boxed primitives.
    HPointer q = build([&](dyn::Builder& b) { return b.beginCtor(c.tQ, "Q") && b.putFloat(1.5) && b.end(); });
    TEST_ASSERT(static_cast<ElmFloat*>(Allocator::instance().resolve(q))->value == 1.5);

    // A nullable Maybe String: Nothing is the null word, and Just "t" is the String itself.
    HPointer nothingN = build([&](dyn::Builder& b) { return b.beginCtor(c.tNullable, "Nothing"); });
    TEST_ASSERT(hpBits(nothingN) == hpBits(alloc::nothing()));
    HPointer justN = build([&](dyn::Builder& b) { return b.beginCtor(c.tNullable, "Just") && b.putString(str("t")) && b.end(); });
    TEST_ASSERT(alloc::isString(Allocator::instance().resolve(justN)) && strOf(hpBits(justN)) == "t");
    {
        dyn::Builder b;  // Refused because the argument must be a String.
        TEST_ASSERT(b.beginCtor(c.tNullable, "Just") && !b.putInt(1));
    }

    // A tagged union with a bare constructor: B is the null-cons word of index 0, and A "s" is the String's word with
    // index 1 added.
    HPointer bWord = build([&](dyn::Builder& b) { return b.beginCtor(c.tTagged, "B"); });
    TEST_ASSERT(hpBits(bWord) == nullConsWordFor(0));
    HPointer aWord = build([&](dyn::Builder& b) { return b.beginCtor(c.tTagged, "A") && b.putString(str("s")) && b.end(); });
    TEST_ASSERT(wordTag(hpBits(aWord)) == 1);
    tg::View av = tg::view(tg::Slot{hpBits(aWord), 0, c.tTagged});
    TEST_ASSERT(av.form == tg::Form::Ctor && std::string(av.ctorName) == "A" && strOf(tg::child(av, 0).bits) == "s");

    // Constructors with objects of their own. P has index 0, so its word is the plain pointer; the word of R carries
    // index 1. S is the null-cons word of index 2.
    HPointer p = build([&](dyn::Builder& b) { return b.beginCtor(c.tTaggedBoxed, "P") && b.putInt(1) && b.putInt(2) && b.end(); });
    TEST_ASSERT(wordTag(hpBits(p)) == 0);
    tg::View pv = tg::view(tg::Slot{hpBits(p), 0, c.tTaggedBoxed});
    TEST_ASSERT(pv.form == tg::Form::Ctor && std::string(pv.ctorName) == "P" && static_cast<i64>(tg::child(pv, 1).bits) == 2);
    HPointer r = build([&](dyn::Builder& b) {
        return b.beginCtor(c.tTaggedBoxed, "R") && b.putString(str("r")) && (a.minorGC(), true) && b.putInt(7) && b.end();
    });
    TEST_ASSERT(wordTag(hpBits(r)) == 1);
    tg::View rv = tg::view(tg::Slot{hpBits(r), 0, c.tTaggedBoxed});
    TEST_ASSERT(rv.form == tg::Form::Ctor && std::string(rv.ctorName) == "R" && strOf(tg::child(rv, 0).bits) == "r" &&
                static_cast<i64>(tg::child(rv, 1).bits) == 7);
    HPointer sWord = build([&](dyn::Builder& b) { return b.beginCtor(c.tTaggedBoxed, "S"); });
    TEST_ASSERT(hpBits(sWord) == nullConsWordFor(2));

    // A List of tagged values, with a collection at every 500th element.
    HPointer list = build([&](dyn::Builder& b) {
        bool ok = b.beginList(c.tListTagged);
        for (int i = 0; i < 2000 && ok; ++i) {
            ok = i % 2 ? b.beginCtor(c.tTagged, "B")
                       : (b.beginCtor(c.tTagged, "A") && b.putString(str(std::to_string(i).c_str())) && b.end());
            if (i % 500 == 0) a.minorGC();
        }
        return ok && b.end();
    });
    tg::View lv = tg::view(tg::Slot{hpBits(list), 0, c.tListTagged});
    tg::ListCursor lc(lv);
    tg::Slot e;
    int i = 0;
    while (lc.next(e)) {
        tg::View ev = tg::view(e);
        TEST_ASSERT(std::string(ev.ctorName) == (i % 2 ? "B" : "A"));
        if (i % 2 == 0) TEST_ASSERT(strOf(tg::child(ev, 0).bits) == std::to_string(i));
        ++i;
    }
    TEST_ASSERT(i == 2000);
}

/// Returns the texts of the Elm List of Strings `list`, a current heap word, each as `strOf` gives it.
std::vector<std::string> strings(uint64_t list) {
    std::vector<std::string> out;
    alloc::ListCursor c(hpFromBits(list));
    while (!c.done()) {
        out.push_back(strOf(hpBits(c.current().p)));
        c.next();
    }
    return out;
}

/// Returns the elements of the Elm List of Ints `list`, a current heap word, whether they are raw or boxed.
std::vector<i64> intsOf(uint64_t list) {
    std::vector<i64> out;
    alloc::ListCursor c(hpFromBits(list));
    while (!c.done()) {
        out.push_back(c.currentKind() ? c.current().i : static_cast<const ElmInt*>(Allocator::instance().resolve(c.current().p))->value);
        c.next();
    }
    return out;
}

/// Checks the Dynamic kernels on a record, on the constructor `Circle`, and on some of the type ids of `Common`.
///
/// The record's children are read after a collection. For the child that `childAt` gives, only the type is checked. The
/// kind codes checked are those of Int, String, Array, Dict, Set, record, custom, function and opaque types, and of an
/// id that is not in the graph. The variants of `from` and `unsafeValue` for raw values, `fieldTypes` and
/// `functionArgs` are not called.
void test_dynamic_kernels() {
    Allocator& a = initAllocator();
    Common c;
    ScopedGraph scope(c.fg.finish());
    RootSet& roots = a.getRootSet();

    TEST_ASSERT(Eco_Kernel_Dynamic_isSupported() == hpBits(alloc::elmTrue()));

    std::vector<Unboxable> vals(2);
    vals[0].i = 42;
    vals[1].p = str("Ann");
    HPointer rec = alloc::record(vals, std::vector<u8>{1, 0});
    HPointer d = hpFromBits(Eco_Kernel_Dynamic_from_typed(hpBits(rec), c.tRecord));
    roots.addRoot(&d);
    TEST_ASSERT(Eco_Kernel_Dynamic_typeIdOf(hpBits(d)) == static_cast<int64_t>(c.tRecord));
    TEST_ASSERT(Eco_Kernel_Dynamic_unsafeValue(hpBits(d)) == hpBits(rec));
    TEST_ASSERT(Eco_Kernel_Dynamic_fieldIndex(hpBits(str("name")), hpBits(d)) == 1);
    TEST_ASSERT(Eco_Kernel_Dynamic_fieldIndex(hpBits(str("nope")), hpBits(d)) == -1);
    HPointer kids = hpFromBits(Eco_Kernel_Dynamic_children(hpBits(d)));
    roots.addRoot(&kids);
    a.minorGC();
    std::vector<uint64_t> kidWords;
    for (alloc::ListCursor lc(kids); !lc.done(); lc.next()) kidWords.push_back(hpBits(lc.current().p));
    TEST_ASSERT(kidWords.size() == 2);
    TEST_ASSERT(Eco_Kernel_Dynamic_typeIdOf(kidWords[0]) == static_cast<int64_t>(c.tInt));
    // The child holds its Int raw, and `unsafeValue` boxes it to return a heap word. This process permits that.
    TEST_ASSERT(static_cast<const ElmInt*>(a.resolve(hpFromBits(Eco_Kernel_Dynamic_unsafeValue(kidWords[0]))))->value == 42);
    TEST_ASSERT(strOf(Eco_Kernel_Dynamic_unsafeValue(kidWords[1])) == "Ann");
    uint64_t age = Eco_Kernel_Dynamic_childAt(0, hpBits(d));
    TEST_ASSERT(Eco_Kernel_Dynamic_typeIdOf(age) == static_cast<int64_t>(c.tInt));
    TEST_ASSERT(Eco_Kernel_Dynamic_childAt(5, hpBits(d)) == hpBits(d));
    TEST_ASSERT(strOf(Eco_Kernel_Dynamic_toString(hpBits(d))) == "{ age = 42, name = \"Ann\" }");
    TEST_ASSERT(strOf(Eco_Kernel_Dynamic_ctorNameOf(hpBits(d))) == "");

    HPointer circle = alloc::custom1(0, Unboxable{.f = 1.5}, 2);
    uint64_t dc = Eco_Kernel_Dynamic_from_typed(hpBits(circle), c.tShape);
    TEST_ASSERT(strOf(Eco_Kernel_Dynamic_ctorNameOf(dc)) == "Circle");

    TEST_ASSERT(Eco_Kernel_Dynamic_typeKind(c.tInt) == 0 && Eco_Kernel_Dynamic_typeKind(c.tString) == 3);
    TEST_ASSERT(Eco_Kernel_Dynamic_typeKind(c.tDictIntInt) == 8 && Eco_Kernel_Dynamic_typeKind(c.tSetInt) == 9);
    TEST_ASSERT(Eco_Kernel_Dynamic_typeKind(c.tArrayInt) == 7 && Eco_Kernel_Dynamic_typeKind(c.tRecord) == 11);
    TEST_ASSERT(Eco_Kernel_Dynamic_typeKind(c.tShape) == 12 && Eco_Kernel_Dynamic_typeKind(c.tValue) == 14);
    TEST_ASSERT(Eco_Kernel_Dynamic_typeKind(c.tFn) == 13 && Eco_Kernel_Dynamic_typeKind(999999) == 15);
    TEST_ASSERT(strOf(Eco_Kernel_Dynamic_typeName(c.tRecord)) == "{ age : Int, name : String }");
    TEST_ASSERT(strOf(Eco_Kernel_Dynamic_typeName(c.tMaybeInt)) == "Maybe.Maybe Int");
    TEST_ASSERT(strOf(Eco_Kernel_Dynamic_typeName(c.tListMaybeInt)) == "List (Maybe.Maybe Int)");
    TEST_ASSERT(strOf(Eco_Kernel_Dynamic_typeName(c.tFn)) == "Int -> Int");
    TEST_ASSERT((strings(Eco_Kernel_Dynamic_fieldNames(c.tRecord)) == std::vector<std::string>{"age", "name"}));
    TEST_ASSERT((strings(Eco_Kernel_Dynamic_ctorNames(c.tShape)) == std::vector<std::string>{"Circle", "Square"}));
    TEST_ASSERT((intsOf(Eco_Kernel_Dynamic_ctorArgs(c.tShape, 0)) == std::vector<i64>{static_cast<i64>(c.tFloat)}));
    TEST_ASSERT((intsOf(Eco_Kernel_Dynamic_typeArgs(c.tMaybeInt)) == std::vector<i64>{static_cast<i64>(c.tInt)}));
    TEST_ASSERT((strings(Eco_Kernel_Dynamic_ctorNames(c.tNullable)) == std::vector<std::string>{"Just", "Nothing"}));

    HPointer w = hpFromBits(Eco_Kernel_Dynamic_witnessFor_typed(hpBits(alloc::unit()), c.tShape));
    const Custom* wc = static_cast<const Custom*>(a.resolve(w));
    TEST_ASSERT(wc->ctor == 0 && wc->values[0].i == static_cast<i64>(c.tShape));
    roots.removeRoot(&kids);
    roots.removeRoot(&d);
}

}  // namespace

void registerTypeGraphTests(Testing::TestSuite& suite) {
    suite.add(Testing::TestCase("TypeGraph walker reads records, Maybe, constructors and metadata",
                                test_walker_record_and_custom));
    suite.add(Testing::TestCase("TypeGraph walker reads erased wrappers, tagged unions and nullable types",
                                test_walker_optimised_forms));
    suite.add(Testing::UnitTest("TypeGraph: the builder builds erased, nullable and tagged forms as the walker reads them",
                                test_builder_optimised_forms));
    suite.add(Testing::TestCase("TypeGraph cursors walk Lists, Arrays and Dicts the runtime builds",
                                test_cursors_and_builders));
    suite.add(Testing::TestCase("compareComparable orders Int, Float, String, List and tuples as Elm does",
                                test_compare_comparable));
    suite.add(Testing::TestCase("Dynamic objects compare and hash by id and payload, keeping tagged words",
                                test_dynamic_heap));
    suite.add(Testing::TestCase("Dynamic builder builds plain values of a type, deep and long, under collections",
                                test_builder));
    suite.add(Testing::TestCase("Dynamic kernels read values and types through the type graph",
                                test_dynamic_kernels));
}
