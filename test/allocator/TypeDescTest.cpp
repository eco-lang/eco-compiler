// Generated code can refer to a type by a type descriptor (`TypeDesc.hpp`), and `registerTypeDescs` numbers the
// descriptors at startup and builds the type graph that the printers and other readers use. A mistake there could make
// a program print its values with the wrong names or read them as the wrong type. Two of the tests here compare the
// graph that registration builds with one written out by hand.
//
// `Program` holds 16 descriptors of 15 types, with at least one type of each `EcoTypeKind`. Among them are a type that
// refers to itself, two that refer to each other, a Tagged type with a bare constructor, a record whose slot order
// differs from its name order, and an opaque type with a type argument. Registration accepts several copies of a type's
// descriptor, and Int has two. The descriptors are C++ objects filled in by the test, not output of the compiler.
// `Program` also builds the expected graph, of the same types in key order, with `FixtureGraph`.
//
// What the tests establish:
//
//   - `test_descs_build_the_table_graph`: for roots in no particular order, the graph equals the expected one, and each
//     of the 16 descriptors, both copies of Int included, gets the rank of its key as its id. `appendTypeName` gives
//     the expected text for five of the types, and `isOpaque` the expected answer for two. Registering the same array
//     again returns the same graph, and `eco_register_type_descs` leaves that graph registered.
//   - `test_sorted_roots_fast_path`: roots in key order that include every type they refer to give the expected graph,
//     and so do sorted roots that refer to two descriptors outside the list.
//   - `test_descs_without_metadata`: two descriptors without `kDescHasMeta` give a graph with no metadata and no
//     strings.
//   - `test_shape_mismatch_is_fatal`: two shape hashes under one key, and a layout version other than the current one,
//     each abort the process with a message. This test is not built on Windows.
//
// Among what is not tested: descriptors and tables that the compiler's lowerings emit, which of the two ways of
// numbering registration used, null roots, the other faults that registration reports, and calls from several threads.
//
// The registered graph is one per process. The tests that register a graph in this process put the earlier one back at
// their end, but not if an assertion fails first.

#include "TypeDescTest.hpp"
#include "../../runtime/src/allocator/TypeDesc.hpp"
#include "../../runtime/src/allocator/TypeGraph.hpp"
#include "TestHelpers.hpp"
#include "TypeGraphFixture.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <csignal>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

using namespace Elm;
using fixture::CtorSpec;
using fixture::FixtureGraph;

namespace {

/// The names that the compiler gives to a constructor's first three fields. No constructor here has more.
const char* const kFieldNames[] = {"field0", "field1", "field2"};

/// The storage of hand-built descriptors and of the arrays they point to.
///
/// Every pointer that its functions return stays valid for as long as the store exists, whatever is added later. A
/// `DescStore` must not be copied, because the descriptors in the copy would still point into the original. Names are
/// not copied into the store, so they must outlive it, and any graph built from its descriptors.
struct DescStore {
    std::deque<EcoTypeDesc> descs;
    std::deque<std::vector<EcoFieldDesc>> fieldArrays;
    std::deque<std::vector<EcoCtorDesc>> ctorArrays;
    std::deque<std::vector<const EcoTypeDesc*>> ptrArrays;
    std::deque<std::vector<uint32_t>> u32Arrays;
    std::deque<std::array<const char*, 2>> namePairs;

    /// Adds an unregistered descriptor of `kind` with the key (`a`, 1), the shape hash `a * 1000` and the flag
    /// `kDescHasMeta`, and returns it. The members that depend on the kind are left zero, for the caller to fill in.
    EcoTypeDesc* make(EcoTypeKind kind, uint64_t a) {
        EcoTypeDesc d{};
        d.runtime_id = kTypeDescUnregistered;
        d.kind = static_cast<uint8_t>(kind);
        d.flags = kDescHasMeta;
        d.version = kTypeDescVersion;
        d.key_a = a;
        d.key_b = 1;
        d.shape_hash = a * 1000;
        descs.push_back(d);
        return &descs.back();
    }
    /// Adds a descriptor of the primitive type `k` with the key (`a`, 1), and returns it.
    EcoTypeDesc* prim(uint64_t a, EcoPrimKind k) {
        EcoTypeDesc* d = make(EcoTypeKind::Primitive, a);
        d->n = static_cast<uint32_t>(k);
        return d;
    }
    /// Stores `v`, which must not be empty, and returns a pointer to its first element.
    const EcoFieldDesc* fields(std::vector<EcoFieldDesc> v) {
        fieldArrays.push_back(std::move(v));
        return fieldArrays.back().data();
    }
    /// Builds a constructor whose fields have the types `types`, at most three, and the names in `kFieldNames`. `bare`
    /// marks it as a bare constructor, which only a Tagged type may have.
    EcoCtorDesc ctor(uint32_t tag, const char* name, const std::vector<const EcoTypeDesc*>& types, bool bare = false) {
        std::vector<EcoFieldDesc> fs;
        for (size_t i = 0; i < types.size(); ++i) fs.push_back(EcoFieldDesc{kFieldNames[i], types[i]});
        return EcoCtorDesc{tag, static_cast<uint32_t>(types.size()) | (bare ? 0x80000000u : 0u), name,
                           types.empty() ? nullptr : fields(std::move(fs))};
    }
    /// Gives `d`, a descriptor of a Custom, Wrapper or Tagged type, the type name `name`, the constructors `cs` and the
    /// type arguments `args`.
    void setCtors(EcoTypeDesc* d, const char* name, std::vector<EcoCtorDesc> cs,
                  std::vector<const EcoTypeDesc*> args = {}) {
        d->name = name;
        d->n = static_cast<uint32_t>(cs.size());
        ctorArrays.push_back(std::move(cs));
        d->a = ctorArrays.back().data();
        d->n_items = static_cast<uint32_t>(args.size());
        if (!args.empty()) d->items = ptrs(std::move(args));
    }
    /// Stores `v`, which must not be empty, and returns a pointer to its first element.
    const EcoTypeDesc* const* ptrs(std::vector<const EcoTypeDesc*> v) {
        ptrArrays.push_back(std::move(v));
        return ptrArrays.back().data();
    }
    /// Stores `v`, which must not be empty, and returns a pointer to its first element.
    const uint32_t* u32s(std::vector<uint32_t> v) {
        u32Arrays.push_back(std::move(v));
        return u32Arrays.back().data();
    }
    /// Stores the pair `a`, `b` and returns a pointer to its first element, for the names of a Nullable type.
    const char* const* names(const char* a, const char* b) {
        namePairs.push_back({a, b});
        return namePairs.back().data();
    }
};

/// The 15 types that two of the tests register: their descriptors, and the graph that registration should build.
/// `roots`, `tInt`, `tIntCopy` and `tTree` point into `s`, and `table` into `fx`, so a `Program` must not be copied or
/// moved.
struct Program {
    DescStore s;
    /// Twelve of the descriptors, in no particular order. Both copies of Int, Float and Rose are missing, and are
    /// reached only through the types that refer to them.
    std::vector<const EcoTypeDesc*> roots;
    EcoTypeDesc* tInt = nullptr;
    EcoTypeDesc* tIntCopy = nullptr;  ///< A second copy of Int, which only `List Int` refers to.
    EcoTypeDesc* tTree = nullptr;
    FixtureGraph fx;
    const EcoTypeGraph* table = nullptr;  ///< The expected graph. It belongs to `fx`.

    /// Builds the descriptors and the expected graph. It registers neither.
    Program() {
        // The type with the key (a, 1) must be the one that `fx` gives the id a - 1 below.
        tInt = s.prim(1, EcoPrimKind::Int);
        EcoTypeDesc* tFloat = s.prim(2, EcoPrimKind::Float);
        EcoTypeDesc* tString = s.prim(3, EcoPrimKind::String);
        tIntCopy = s.prim(1, EcoPrimKind::Int);
        EcoTypeDesc* tList = s.make(EcoTypeKind::List, 4);
        tList->a = tIntCopy;
        tTree = s.make(EcoTypeKind::Custom, 5);  // Tree = Leaf | Node Tree Int Tree
        s.setCtors(tTree, "Main.Tree", {s.ctor(0, "Leaf", {}), s.ctor(1, "Node", {tTree, tInt, tTree})});
        EcoTypeDesc* tForest = s.make(EcoTypeKind::Custom, 6);  // Forest = Nil | Cons Rose Forest
        EcoTypeDesc* tRose = s.make(EcoTypeKind::Custom, 7);    // Rose = Rose Int Forest
        s.setCtors(tForest, "Main.Forest", {s.ctor(0, "Nil", {}), s.ctor(1, "Cons", {tRose, tForest})});
        s.setCtors(tRose, "Main.Rose", {s.ctor(0, "Rose", {tInt, tForest})});
        // Like Maybe Int, but with `Nothing` declared first; the null word is spare word 3.
        EcoTypeDesc* tNullable = s.make(EcoTypeKind::Nullable, 8);
        tNullable->a = tInt;
        tNullable->b = s.names("Nothing", "Just");
        tNullable->n = (3u << 1) | (1u << 11);
        EcoTypeDesc* tShape = s.make(EcoTypeKind::Tagged, 9);  // Shape = Circle Float (bare) | Square Float Float
        s.setCtors(tShape, "Main.Shape",
                   {s.ctor(0, "Circle", {tFloat}, /*bare=*/true), s.ctor(1, "Square", {tFloat, tFloat})});
        EcoTypeDesc* tRecord = s.make(EcoTypeKind::Record, 10);  // { a : String, x : Float }, slot order x, a
        tRecord->n = 2;
        tRecord->a = s.fields({{"x", tFloat}, {"a", tString}});
        tRecord->n_items = 2;
        tRecord->items = s.u32s({1, 0});
        EcoTypeDesc* tFn = s.make(EcoTypeKind::Function, 11);  // Int -> String -> Int
        tFn->n = 2;
        tFn->a = s.ptrs({tInt, tString});
        tFn->b = tInt;
        EcoTypeDesc* tTuple = s.make(EcoTypeKind::Tuple, 12);  // ( Int, String )
        tTuple->n = 2;
        tTuple->a = s.fields({{nullptr, tInt}, {nullptr, tString}});
        EcoTypeDesc* tVar = s.make(EcoTypeKind::Polymorphic, 13);
        tVar->n = static_cast<uint32_t>(EcoConstraintKind::EcoValue);
        EcoTypeDesc* tId = s.make(EcoTypeKind::Wrapper, 14);  // Id = Id Int, erased
        s.setCtors(tId, "Main.Id", {s.ctor(0, "Id", {tInt})});
        EcoTypeDesc* tBox = s.make(EcoTypeKind::Custom, 15);  // Box Int, opaque
        tBox->flags |= kTypeOpaque;
        s.setCtors(tBox, "Main.Box", {s.ctor(0, "Box", {tInt})}, {tInt});
        roots = {tBox, tFn, tTree, tShape, tList, tRecord, tForest, tNullable, tTuple, tVar, tId, tString};

        // The same types in key order. `FixtureGraph` numbers types as they are added or reserved.
        uint32_t i = fx.prim(EcoPrimKind::Int);
        uint32_t f = fx.prim(EcoPrimKind::Float);
        uint32_t str = fx.prim(EcoPrimKind::String);
        fx.list(i);
        uint32_t tree = fx.reserve();
        uint32_t forest = fx.reserve();
        uint32_t rose = fx.reserve();
        fx.customAt(tree, "Main.Tree", {CtorSpec{"Leaf", 0, {}}, CtorSpec{"Node", 1, {tree, i, tree}}});
        fx.customAt(forest, "Main.Forest", {CtorSpec{"Nil", 0, {}}, CtorSpec{"Cons", 1, {rose, forest}}});
        fx.customAt(rose, "Main.Rose", {CtorSpec{"Rose", 0, {i, forest}}});
        fx.nullable(i, "Nothing", "Just", /*nullCons=*/false, /*wordIndex=*/3, /*nullFirst=*/true);
        fx.custom("Main.Shape", {CtorSpec{"Circle", 0, {f}, true}, CtorSpec{"Square", 1, {f, f}}},
                  EcoTypeKind::Tagged);
        fx.record({{"x", f}, {"a", str}});
        fx.function({i, str}, i);
        fx.tuple({i, str});
        fx.var();
        fx.custom("Main.Id", {CtorSpec{"Id", 0, {i}}}, EcoTypeKind::Wrapper);
        fx.custom("Main.Box", {CtorSpec{"Box", 0, {i}}}, EcoTypeKind::Custom, EcoBuiltin::None, kTypeOpaque, {i});
        table = fx.finish();
    }
};

/// Returns whether two arrays, of `na` and `nb` elements, have equal lengths and equal bytes. `T` must have no padding,
/// whose bytes would be compared too. A pointer may be null if its array is empty.
template <class T>
bool sameArray(const T* a, uint32_t na, const T* b, uint32_t nb) {
    if (na != nb) return false;
    return na == 0 || std::memcmp(a, b, sizeof(T) * na) == 0;
}

/// Returns whether two entries have the same id, the same kind, and the same values in the members of `data` that the
/// kind uses. The bytes of `data` that the kind does not use are ignored, because `FixtureGraph` need not clear them.
bool sameType(const EcoTypeInfo& a, const EcoTypeInfo& b) {
    if (a.type_id != b.type_id || a.kind != b.kind) return false;
    const auto& x = a.data;
    const auto& y = b.data;
    switch (a.kind) {
    case EcoTypeKind::Primitive: return x.primitive.prim_kind == y.primitive.prim_kind;
    case EcoTypeKind::Polymorphic: return x.polymorphic.constraint == y.polymorphic.constraint;
    case EcoTypeKind::List: return x.list.elem_type_id == y.list.elem_type_id;
    case EcoTypeKind::Tuple: return x.tuple.arity == y.tuple.arity && x.tuple.first_field == y.tuple.first_field;
    case EcoTypeKind::Record:
        return x.record.first_field == y.record.first_field && x.record.field_count == y.record.field_count;
    case EcoTypeKind::Custom:
    case EcoTypeKind::Wrapper:
    case EcoTypeKind::Tagged:
        return x.custom.first_ctor == y.custom.first_ctor && x.custom.ctor_count == y.custom.ctor_count;
    case EcoTypeKind::Nullable:
        return x.nullable.field_type_id == y.nullable.field_type_id && x.nullable.null_name == y.nullable.null_name &&
               x.nullable.value_name == y.nullable.value_name;
    case EcoTypeKind::Function:
        return x.function.first_arg_type == y.function.first_arg_type && x.function.arg_count == y.function.arg_count &&
               x.function.result_type_id == y.function.result_type_id;
    }
    return false;
}

/// Returns whether `a` and `b` have equal entries, in the same order, in each of their seven arrays. Strings are
/// compared by their text, and types as `sameType` compares them. If the graphs differ, it writes the name of the first
/// array or count found to differ to `stderr`.
bool sameGraph(const EcoTypeGraph& a, const EcoTypeGraph& b) {
    auto differs = [](const char* what) {
        std::fprintf(stderr, "    type graphs differ in %s\n", what);
        return false;
    };
    if (a.type_count != b.type_count) return differs("type_count");
    for (uint32_t i = 0; i < a.type_count; ++i)
        if (!sameType(a.types[i], b.types[i])) return differs("types");
    if (!sameArray(a.fields, a.field_count, b.fields, b.field_count)) return differs("fields");
    if (!sameArray(a.ctors, a.ctor_count, b.ctors, b.ctor_count)) return differs("ctors");
    if (!sameArray(a.function_arg_type_ids, a.function_arg_type_count, b.function_arg_type_ids,
                   b.function_arg_type_count))
        return differs("function_arg_type_ids");
    if (!sameArray(a.meta, a.meta_count, b.meta, b.meta_count)) return differs("meta");
    if (!sameArray(a.meta_items, a.meta_item_count, b.meta_items, b.meta_item_count)) return differs("meta_items");
    if (a.string_count != b.string_count) return differs("string_count");
    for (uint32_t i = 0; i < a.string_count; ++i)
        if (std::strcmp(a.strings[i], b.strings[i]) != 0) return differs("strings");
    return true;
}

/// Returns the name of type `id` of the registered graph, as `tg::appendTypeName` writes it.
std::string nameOf(uint32_t id) {
    std::string out;
    tg::appendTypeName(id, out);
    return out;
}

/// Checks the graph, the ids and some of the names that come from registering `Program::roots`, and that registering
/// the same array twice more keeps the graph.
void test_descs_build_the_table_graph() {
    const EcoTypeGraph* prev = tg::graph();
    Program p;
    const EcoTypeGraph* g = tg::registerTypeDescs(p.roots.data(), static_cast<uint32_t>(p.roots.size()));
    TEST_ASSERT(g != nullptr && tg::graph() == g);
    TEST_ASSERT(g->type_count == 15);
    TEST_ASSERT(sameGraph(*g, *p.table));

    // The keys are (1, 1) to (15, 1), so the rank of a key is `key_a - 1`. The loop includes the second copy of Int.
    TEST_ASSERT(p.tInt->runtime_id == 0 && p.tIntCopy->runtime_id == 0);
    TEST_ASSERT(p.tTree->runtime_id == 4);
    for (const EcoTypeDesc& d : p.s.descs) TEST_ASSERT(d.runtime_id == d.key_a - 1);

    TEST_ASSERT(nameOf(3) == "List Int");
    TEST_ASSERT(nameOf(4) == "Main.Tree");
    TEST_ASSERT(nameOf(9) == "{ a : String, x : Float }");
    TEST_ASSERT(nameOf(10) == "Int -> String -> Int");
    TEST_ASSERT(nameOf(14) == "Main.Box Int");
    TEST_ASSERT(tg::isOpaque(14) && !tg::isOpaque(4));

    TEST_ASSERT(tg::registerTypeDescs(p.roots.data(), static_cast<uint32_t>(p.roots.size())) == g);
    eco_register_type_descs(reinterpret_cast<const void* const*>(p.roots.data()),
                            static_cast<uint32_t>(p.roots.size()));
    TEST_ASSERT(tg::graph() == g && p.tIntCopy->runtime_id == 0);
    tg::setGraph(prev);
}

/// Checks the graph for two lists of roots in ascending key order, and also every id for the first list, and the ids of
/// Tree and of the copy of Int for the second.
///
/// The first holds each type once and refers to nothing outside itself, which is the form in which the native lowering
/// passes its descriptors. Registration can number such a list by position. The second lacks Float, and its `List Int`
/// refers to a copy of Int that is not in the list, so registration has to find both through the types that refer to
/// them. The test sees only the results, not which way of numbering was used.
void test_sorted_roots_fast_path() {
    const EcoTypeGraph* prev = tg::graph();
    Program p;
    for (EcoTypeDesc& d : p.s.descs)
        if (d.kind == static_cast<uint8_t>(EcoTypeKind::List)) d.a = p.tInt;  // instead of the copy
    std::vector<const EcoTypeDesc*> sorted;
    for (const EcoTypeDesc& d : p.s.descs)
        if (&d != p.tIntCopy) sorted.push_back(&d);
    std::sort(sorted.begin(), sorted.end(), [](const EcoTypeDesc* a, const EcoTypeDesc* b) {
        return a->key_a != b->key_a ? a->key_a < b->key_a : a->key_b < b->key_b;
    });
    TEST_ASSERT(sorted.size() == 15);
    const EcoTypeGraph* g = tg::registerTypeDescs(sorted.data(), static_cast<uint32_t>(sorted.size()));
    TEST_ASSERT(sameGraph(*g, *p.table));
    for (uint32_t i = 0; i < sorted.size(); ++i) TEST_ASSERT(sorted[i]->runtime_id == i);

    // `key_a` 2 is Float.
    Program q;
    std::vector<const EcoTypeDesc*> open;
    for (const EcoTypeDesc& d : q.s.descs)
        if (&d != q.tIntCopy && d.key_a != 2) open.push_back(&d);
    std::sort(open.begin(), open.end(),
              [](const EcoTypeDesc* a, const EcoTypeDesc* b) { return a->key_a < b->key_a; });
    const EcoTypeGraph* g2 = tg::registerTypeDescs(open.data(), static_cast<uint32_t>(open.size()));
    TEST_ASSERT(g2->type_count == 15 && sameGraph(*g2, *q.table));
    TEST_ASSERT(q.tIntCopy->runtime_id == 0 && q.tTree->runtime_id == 4);
    tg::setGraph(prev);
}

/// Checks that `List Int` and Int, both described without `kDescHasMeta`, give a graph of two types, the second
/// a list of the first, with no metadata array and no strings.
void test_descs_without_metadata() {
    const EcoTypeGraph* prev = tg::graph();
    DescStore s;
    EcoTypeDesc* i = s.prim(1, EcoPrimKind::Int);
    EcoTypeDesc* l = s.make(EcoTypeKind::List, 2);
    l->a = i;
    i->flags = 0;
    l->flags = 0;
    const EcoTypeDesc* roots[] = {l};
    const EcoTypeGraph* g = tg::registerTypeDescs(roots, 1);
    TEST_ASSERT(g->type_count == 2 && g->meta == nullptr && g->meta_count == 0 && g->string_count == 0);
    TEST_ASSERT(g->types[1].kind == EcoTypeKind::List && g->types[1].data.list.elem_type_id == 0);
    tg::setGraph(prev);
}

#if !defined(_WIN32)
/// Runs `f` in a forked child process, appends what the child writes to `stderr` to `err`, and returns the child's
/// status as `waitpid` gives it, or -1 if no pipe could be made. A failed `fork` is not detected.
///
/// The child writes no core file, and exits with 0 if `f` returns. `f` must not throw, because the exception would
/// leave this function in the child, which would go on as a second test run. `StackMapTest.cpp` has a copy of this
/// function.
template <class F>
int runDeathChild(F f, std::string& err) {
    int fds[2];
    if (pipe(fds) != 0) return -1;
    pid_t pid = fork();
    if (pid == 0) {
        struct rlimit rl{0, 0};
        setrlimit(RLIMIT_CORE, &rl);
        close(fds[0]);
        dup2(fds[1], 2);
        close(fds[1]);
        f();
        _exit(0);
    }
    close(fds[1]);
    char buf[4096];
    ssize_t r;
    while ((r = read(fds[0], buf, sizeof buf)) > 0) err.append(buf, static_cast<size_t>(r));
    close(fds[0]);
    int st = 0;
    waitpid(pid, &st, 0);
    return st;
}

/// Checks that registration ends in `SIGABRT`, with the expected text on `stderr`, in two cases: two descriptors with
/// one key and different shape hashes, where the text includes the descriptor's symbol name, and a descriptor whose
/// layout version is 2.
void test_shape_mismatch_is_fatal() {
    DescStore s;
    EcoTypeDesc* a = s.prim(1, EcoPrimKind::Int);
    EcoTypeDesc* b = s.prim(1, EcoPrimKind::Float);  // the key of `a`, but another type
    b->shape_hash = 4242;
    const EcoTypeDesc* roots[] = {a, b};
    std::string err;
    int st = runDeathChild([&] { tg::registerTypeDescs(roots, 2); }, err);
    TEST_ASSERT(WIFSIGNALED(st) && WTERMSIG(st) == SIGABRT);
    TEST_ASSERT(err.find("type descriptor ODR clash") != std::string::npos);
    TEST_ASSERT(err.find("__eco_type_0000000000001_0000000000001") != std::string::npos);

    EcoTypeDesc* v = s.prim(2, EcoPrimKind::Int);
    v->version = 2;
    const EcoTypeDesc* roots2[] = {v};
    std::string err2;
    int st2 = runDeathChild([&] { tg::registerTypeDescs(roots2, 1); }, err2);
    TEST_ASSERT(WIFSIGNALED(st2) && WTERMSIG(st2) == SIGABRT);
    TEST_ASSERT(err2.find("unknown layout version") != std::string::npos);
}
#endif

}  // namespace

void registerTypeDescTests(Testing::TestSuite& suite) {
    suite.add(Testing::TestCase("TypeDesc: registered descriptors give the table's graph; copies share an id",
                                test_descs_build_the_table_graph));
    suite.add(Testing::TestCase("TypeDesc: sorted closed roots (the compiled form) and other lists give the same graph",
                                test_sorted_roots_fast_path));
    suite.add(Testing::TestCase("TypeDesc: descriptors without metadata give a graph without a meta array",
                                test_descs_without_metadata));
#if !defined(_WIN32)
    suite.add(Testing::TestCase("TypeDesc: two shapes under one key, or an unknown version, are fatal",
                                test_shape_mismatch_is_fatal));
#endif
}
