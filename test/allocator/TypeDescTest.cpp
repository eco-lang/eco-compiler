/**
 * Tests for the type descriptors and their registration (runtime TypeDesc.hpp, `eco_register_type_descs`,
 * HEAP_109).
 *
 * The descriptors are built by hand, as the native lowering of `eco.type_desc` lays them out, for every kind:
 * primitives, a list, a recursive custom type, two mutually recursive ones, a Nullable, a Tagged union with a
 * bare constructor, a record whose heap order differs from its name order, a function, a tuple, a type
 * variable, an erased Wrapper and a custom type with a type argument; one type also has a second copy (as two
 * JIT objects or units would each carry one). The registered graph must equal, array by array, the graph the
 * existing table form gives for the same types in key order (TypeGraphFixture.hpp builds it as the compiler's
 * `eco.type_table` lowering does), every copy of a key must get the same id, and two copies of one key with
 * different shapes must be fatal.
 */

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

const char* const kFieldNames[] = {"field0", "field1", "field2"};

// Stable storage for hand-built descriptors and the arrays they point to.
struct DescStore {
    std::deque<EcoTypeDesc> descs;
    std::deque<std::vector<EcoFieldDesc>> fieldArrays;
    std::deque<std::vector<EcoCtorDesc>> ctorArrays;
    std::deque<std::vector<const EcoTypeDesc*>> ptrArrays;
    std::deque<std::vector<uint32_t>> u32Arrays;
    std::deque<std::array<const char*, 2>> namePairs;

    // A descriptor of `kind` with key (`a`, 1) and shape `a * 1000`, with metadata and nothing else set.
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
    EcoTypeDesc* prim(uint64_t a, EcoPrimKind k) {
        EcoTypeDesc* d = make(EcoTypeKind::Primitive, a);
        d->n = static_cast<uint32_t>(k);
        return d;
    }
    const EcoFieldDesc* fields(std::vector<EcoFieldDesc> v) {
        fieldArrays.push_back(std::move(v));
        return fieldArrays.back().data();
    }
    // A constructor whose fields are named field0, field1, ... as the compiler names them.
    EcoCtorDesc ctor(uint32_t tag, const char* name, const std::vector<const EcoTypeDesc*>& types, bool bare = false) {
        std::vector<EcoFieldDesc> fs;
        for (size_t i = 0; i < types.size(); ++i) fs.push_back(EcoFieldDesc{kFieldNames[i], types[i]});
        return EcoCtorDesc{tag, static_cast<uint32_t>(types.size()) | (bare ? 0x80000000u : 0u), name,
                           types.empty() ? nullptr : fields(std::move(fs))};
    }
    void setCtors(EcoTypeDesc* d, const char* name, std::vector<EcoCtorDesc> cs,
                  std::vector<const EcoTypeDesc*> args = {}) {
        d->name = name;
        d->n = static_cast<uint32_t>(cs.size());
        ctorArrays.push_back(std::move(cs));
        d->a = ctorArrays.back().data();
        d->n_items = static_cast<uint32_t>(args.size());
        if (!args.empty()) d->items = ptrs(std::move(args));
    }
    const EcoTypeDesc* const* ptrs(std::vector<const EcoTypeDesc*> v) {
        ptrArrays.push_back(std::move(v));
        return ptrArrays.back().data();
    }
    const uint32_t* u32s(std::vector<uint32_t> v) {
        u32Arrays.push_back(std::move(v));
        return u32Arrays.back().data();
    }
    const char* const* names(const char* a, const char* b) {
        namePairs.push_back({a, b});
        return namePairs.back().data();
    }
};

// The descriptors of the test program, and the same types built the table way.
struct Program {
    DescStore s;
    std::vector<const EcoTypeDesc*> roots;
    EcoTypeDesc* tInt = nullptr;
    EcoTypeDesc* tIntCopy = nullptr;  // a second copy of Int, reached only as List Int's element
    EcoTypeDesc* tTree = nullptr;
    FixtureGraph fx;
    const EcoTypeGraph* table = nullptr;

    Program() {
        // Keys (a, 1): the key order is the fixture's id order below.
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
        EcoTypeDesc* tNullable = s.make(EcoTypeKind::Nullable, 8);  // a Maybe Int made nullable, spare word 3
        tNullable->a = tInt;
        tNullable->b = s.names("Nothing", "Just");
        tNullable->n = 3u << 1;
        EcoTypeDesc* tShape = s.make(EcoTypeKind::Tagged, 9);  // Shape = Circle Float (bare) | Square Float Float
        s.setCtors(tShape, "Main.Shape",
                   {s.ctor(0, "Circle", {tFloat}, /*bare=*/true), s.ctor(1, "Square", {tFloat, tFloat})});
        EcoTypeDesc* tRecord = s.make(EcoTypeKind::Record, 10);  // { a : String, x : Float }, heap order x, a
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
        // Roots in no particular order, some reached only as children (Rose, Float, the Int copy).
        roots = {tBox, tFn, tTree, tShape, tList, tRecord, tForest, tNullable, tTuple, tVar, tId, tString};

        // The same types, the table way, in key order.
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
        fx.nullable(i, "Nothing", "Just", /*nullCons=*/false, /*wordIndex=*/3);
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

template <class T>
bool sameArray(const T* a, uint32_t na, const T* b, uint32_t nb) {
    if (na != nb) return false;
    return na == 0 || std::memcmp(a, b, sizeof(T) * na) == 0;
}

// Whether two entries are equal in their id, kind and the part of `data` their kind uses (an aggregate `{}` leaves
// the rest of the union indeterminate in the fixture).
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

// Whether `a` and `b` hold the same types, fields, constructors, argument ids, strings (by content) and
// metadata, array by array and in order. Names the first array that differs on stderr.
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

std::string nameOf(uint32_t id) {
    std::string out;
    tg::appendTypeName(id, out);
    return out;
}

void test_descs_build_the_table_graph() {
    const EcoTypeGraph* prev = tg::graph();
    Program p;
    const EcoTypeGraph* g = tg::registerTypeDescs(p.roots.data(), static_cast<uint32_t>(p.roots.size()));
    TEST_ASSERT(g != nullptr && tg::graph() == g);
    TEST_ASSERT(g->type_count == 15);
    TEST_ASSERT(sameGraph(*g, *p.table));

    // Ids are ranks in key order; both copies of Int got Int's id.
    TEST_ASSERT(p.tInt->runtime_id == 0 && p.tIntCopy->runtime_id == 0);
    TEST_ASSERT(p.tTree->runtime_id == 4);
    for (const EcoTypeDesc& d : p.s.descs) TEST_ASSERT(d.runtime_id == d.key_a - 1);

    // The readers see the types.
    TEST_ASSERT(nameOf(3) == "List Int");
    TEST_ASSERT(nameOf(4) == "Main.Tree");
    TEST_ASSERT(nameOf(9) == "{ a : String, x : Float }");
    TEST_ASSERT(nameOf(10) == "Int -> String -> Int");
    TEST_ASSERT(nameOf(14) == "Main.Box Int");
    TEST_ASSERT(tg::isOpaque(14) && !tg::isOpaque(4));

    // Registering the same roots again changes nothing; the C entry point is the same function.
    TEST_ASSERT(tg::registerTypeDescs(p.roots.data(), static_cast<uint32_t>(p.roots.size())) == g);
    eco_register_type_descs(reinterpret_cast<const void* const*>(p.roots.data()),
                            static_cast<uint32_t>(p.roots.size()));
    TEST_ASSERT(tg::graph() == g && p.tIntCopy->runtime_id == 0);
    tg::setGraph(prev);
}

void test_sorted_roots_fast_path() {
    // Roots as compiled code passes them (CGEN_115): every type once, in ascending key order, closed over
    // children. Registration numbers them by position (its fast path) and gives the same graph.
    const EcoTypeGraph* prev = tg::graph();
    Program p;
    for (EcoTypeDesc& d : p.s.descs)
        if (d.kind == static_cast<uint8_t>(EcoTypeKind::List)) d.a = p.tInt;  // no second copy of Int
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

    // Sorted but not closed (Float only a child), or sorted with a child that is a second copy of a root's
    // key: the general path, the same graph, and the copy gets its key's id.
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

void test_descs_without_metadata() {
    // Hand-written descriptors without kDescHasMeta give a graph without a metadata array, as a table
    // without type_meta does.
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
// Runs `f` in a forked child (no core dump) with stderr captured; returns the wait status. A copy of the
// helper in StackMapTest.cpp.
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

void test_shape_mismatch_is_fatal() {
    DescStore s;
    EcoTypeDesc* a = s.prim(1, EcoPrimKind::Int);
    EcoTypeDesc* b = s.prim(1, EcoPrimKind::Float);  // the same key, another type
    b->shape_hash = 4242;
    const EcoTypeDesc* roots[] = {a, b};
    std::string err;
    int st = runDeathChild([&] { tg::registerTypeDescs(roots, 2); }, err);
    TEST_ASSERT(WIFSIGNALED(st) && WTERMSIG(st) == SIGABRT);
    TEST_ASSERT(err.find("type descriptor ODR clash") != std::string::npos);
    TEST_ASSERT(err.find("__eco_type_0000000000001_0000000000001") != std::string::npos);

    // A descriptor of another layout version is fatal too.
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
