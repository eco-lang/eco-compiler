/**
 * Tests for the `Tag_Tensor` heap object (`ElmTensor`, HEAP_099) and value-hash definition v7
 * (plans/eco-0.3.0-elm-explorations-02-tensor-heap-object.md, "Tests").
 *
 * Every case runs under the production heap configuration (`initAllocator()`, HEAP_082): the region
 * nursery and the default 8 KiB large-object threshold, so a tensor of 8 KiB or more is a YLOS object.
 */

#include "TensorObjectTest.hpp"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/AllocatorCommon.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../runtime/src/allocator/OldGenSpace.hpp"
#include "../../runtime/src/allocator/PermanentSpace.hpp"
#include "../../runtime/src/allocator/RootSet.hpp"
#include "../../runtime/src/allocator/RuntimeExports.h"
#include "../../runtime/src/allocator/SnapshotSpace.hpp"
#include "../../runtime/src/allocator/StringOps.hpp"
#include "../../runtime/src/allocator/ThreadLocalHeap.hpp"
#include "../../runtime/src/allocator/TypeGraph.hpp"
#include "../../runtime/src/allocator/ValueHash.hpp"
#include "../../elm-kernel/src/KernelExports.h"
#include "../ForkedChild.hpp"
#include "TestHelpers.hpp"

#include <cmath>
#include <csignal>
#include <cstring>
#include <string>
#include <vector>

using namespace Elm;
using namespace Elm::TestHelpers;

namespace {

HPtr hp(HPointer p) { return HPtr::fromHPointer(p); }

int64_t valueHash(HPointer p) { return eco_hash_value(hp(p)); }

bool equal(HPointer a, HPointer b) { return boolValueBits(Elm_Kernel_Utils_equal(hp(a), hp(b)).toBits()) != 0; }

OldGenSpace& oldGen(Allocator& a) { return AllocatorTestAccess::getThreadHeap(a)->getOldGen(); }

const u8 kDTypes[] = {TDT_F64, TDT_F32, TDT_I64, TDT_I32, TDT_U8, TDT_Bool};

size_t round8(size_t n) { return (n + 7) & ~size_t{7}; }

// The byte pattern a test fills `n` element bytes of a tensor of `dtype` with (Bool elements are 0 or 1).
std::vector<u8> pattern(u8 dtype, size_t n, u32 seed) {
    std::vector<u8> v(n);
    for (size_t i = 0; i < n; ++i)
        v[i] = dtype == TDT_Bool ? static_cast<u8>((i + seed) & 1) : static_cast<u8>(i * 31 + seed * 7 + 5);
    return v;
}

// A tensor of `dtype` and `dims` whose element bytes are `bytes` (count * width of them).
HPointer makeTensor(u8 dtype, std::vector<i64> dims, const std::vector<u8>& bytes) {
    alloc::BlankTensor b = alloc::allocTensorBlank(dtype, static_cast<u32>(dims.size()), dims.data());
    if (!bytes.empty()) std::memcpy(b.data, bytes.data(), bytes.size());
    return b.hp;
}

HPointer f64Tensor(std::vector<i64> dims, const std::vector<double>& xs) {
    std::vector<u8> bytes(xs.size() * 8);
    if (!xs.empty()) std::memcpy(bytes.data(), xs.data(), bytes.size());
    return makeTensor(TDT_F64, std::move(dims), bytes);
}

HPointer i32Tensor(std::vector<i64> dims, const std::vector<int32_t>& xs) {
    std::vector<u8> bytes(xs.size() * 4);
    if (!xs.empty()) std::memcpy(bytes.data(), xs.data(), bytes.size());
    return makeTensor(TDT_I32, std::move(dims), bytes);
}

HPointer boolTensor(std::vector<i64> dims, const std::vector<u8>& xs) { return makeTensor(TDT_Bool, std::move(dims), xs); }

// Checks that the tensor `t` has `dtype`, `dims` and element bytes `bytes`, and zero flags and reserved.
void checkTensor(HPointer t, u8 dtype, const std::vector<i64>& dims, const std::vector<u8>& bytes, const char* what) {
    const ElmTensor* o = alloc::tensorOf(t);
    if (o->header.tag != Tag_Tensor || o->dtype != dtype || o->rank != dims.size() || o->flags != 0 ||
        o->reserved != 0)
        TEST_FAIL(std::string(what) + ": fixed part");
    for (size_t i = 0; i < dims.size(); ++i)
        if (o->dims[i] != dims[i]) TEST_FAIL(std::string(what) + ": dims");
    if (static_cast<size_t>(tensorCount(o)) * tensorElemWidth(dtype) != bytes.size())
        TEST_FAIL(std::string(what) + ": count");
    if (!bytes.empty() && std::memcmp(tensorData(o), bytes.data(), bytes.size()) != 0)
        TEST_FAIL(std::string(what) + ": elements");
}

std::string printed(HPointer v) {
    HPointer s = eco_value_to_string(hp(v)).toHPointer();
    return StringOps::toStdString(Allocator::instance().resolve(s));
}

// ---- Layout

void test_layout() { G1SyntheticHeapScope g1Synthetic;
    Allocator& a = initAllocator();
    TEST_ASSERT(sizeof(ElmTensor) == 16);
    TEST_ASSERT(Tag_Tensor == 26 && Tag_Free == 27 && Tag_Forward == 28);
    const std::vector<std::vector<i64>> shapes = {
        {}, {3}, {5}, {2, 3}, {3, 0}, {2, 2, 2, 2, 2, 2, 2, 2}, {1, 1, 1, 1, 1, 1, 1, 3}};
    for (u8 dt : kDTypes) {
        for (const auto& dims : shapes) {
            i64 count = 1;
            for (i64 d : dims) count *= d;
            const size_t nbytes = static_cast<size_t>(count) * tensorElemWidth(dt);
            const std::vector<u8> bytes = pattern(dt, nbytes, 3);
            HPointer t = makeTensor(dt, dims, bytes);
            void* obj = a.resolve(t);
            const Header copy = *getHeader(obj);   // the size must follow from the header word alone
            const size_t expected = 16 + 8 * dims.size() + round8(nbytes);
            TEST_ASSERT(getObjectSizeFromHeader(&copy) == expected);
            TEST_ASSERT(getObjectSize(obj) == expected);
            TEST_ASSERT(copy.size == dims.size() + round8(nbytes) / 8);
            TEST_ASSERT(copy.unboxed == 0 && copy.refcount == 0 && copy.builder == 0);
            TEST_ASSERT(expected >= 16);   // HEAP_071
            checkTensor(t, dt, dims, bytes, "layout");
            // The padding after the last element is 0 (the last word was zeroed).
            const u8* data = tensorData(static_cast<const ElmTensor*>(obj));
            for (size_t i = nbytes; i < round8(nbytes); ++i) TEST_ASSERT(data[i] == 0);
            TEST_ASSERT(tensorTailWords(static_cast<u8>(dims.size()), count, dt) == copy.size);
        }
    }
}

// ---- Survival, placement, promotion

void test_survival() { G1SyntheticHeapScope g1Synthetic;
    Allocator& a = initAllocator();
    RootSet& roots = a.getRootSet();
    OldGenSpace& og = oldGen(a);
    for (u8 dt : kDTypes) {
        const u32 w = tensorElemWidth(dt);
        const std::vector<i64> smallDims = {3, 4};
        const std::vector<i64> largeDims = {static_cast<i64>(16000 / w)};   // 16,000 element bytes
        const std::vector<u8> sb = pattern(dt, 12 * w, 1);
        const std::vector<u8> lb = pattern(dt, 16000, 2);
        HPointer small = makeTensor(dt, smallDims, sb);
        roots.addRoot(&small);
        HPointer large = makeTensor(dt, largeDims, lb);
        roots.addRoot(&large);
        TEST_ASSERT(a.isInNursery(a.resolve(small)));
        void* l0 = a.resolve(large);
        TEST_ASSERT(!a.isInNursery(l0));
        TEST_ASSERT(og.isYoungLarge(l0));   // at or above 8 KiB: the YLOS (HEAP_062, HEAP_099)
        for (int round = 0; round < 3; ++round) {
            for (int i = 0; i < 50; ++i) (void)alloc::allocInt(i);   // garbage
            a.minorGC();
            TEST_ASSERT(a.resolve(large) == l0);   // never copied
            checkTensor(small, dt, smallDims, sb, "small after minor");
            checkTensor(large, dt, largeDims, lb, "large after minor");
            a.majorGC();
            TEST_ASSERT(a.resolve(large) == l0);
            checkTensor(small, dt, smallDims, sb, "small after major");
            checkTensor(large, dt, largeDims, lb, "large after major");
        }
        roots.removeRoot(&large);
        roots.removeRoot(&small);
    }
}

void test_reclamation() { G1SyntheticHeapScope g1Synthetic;
    Allocator& a = initAllocator();
    OldGenSpace& og = oldGen(a);
    a.minorGC();
    const size_t young0 = og.youngLargeCount();
    const auto st0 = og.largeObjectSpace().stats();
    const uint64_t live0 = st0.alloc_bytes - st0.free_bytes;
    const std::vector<i64> dims = {4000};   // 32,000 bytes of F64
    for (int i = 0; i < 100; ++i) {
        alloc::BlankTensor b = alloc::allocTensorBlank(TDT_F64, 1, dims.data());
        std::memset(b.data, i, 32000);
    }
    a.minorGC();
    TEST_ASSERT(og.youngLargeCount() == young0);   // every dead YLOS cell freed at the minor's end
    const auto st1 = og.largeObjectSpace().stats();
    TEST_ASSERT(st1.allocs >= st0.allocs + 100);
    TEST_ASSERT(st1.alloc_bytes - st1.free_bytes == live0);
}

void test_promotion() { G1SyntheticHeapScope g1Synthetic;
    Allocator& a = initAllocator();
    RootSet& roots = a.getRootSet();
    const std::vector<i64> dims = {2, 5};
    const std::vector<u8> bytes = pattern(TDT_I64, 80, 9);
    HPointer t = makeTensor(TDT_I64, dims, bytes);
    roots.addRoot(&t);
    TEST_ASSERT(a.isInNursery(a.resolve(t)));
    promoteToOldGen(a);
    tenureMerge(a);
    TEST_ASSERT(!a.isInNursery(a.resolve(t)));
    TEST_ASSERT(a.isInOldGen(a.resolve(t)));
    checkTensor(t, TDT_I64, dims, bytes, "promoted");
    a.majorGC();
    checkTensor(t, TDT_I64, dims, bytes, "promoted, after major");
    roots.removeRoot(&t);
}

// ---- Snapshot and permanent space (HeapChildWalk)

void test_snapshot_and_permanent() { G1SyntheticHeapScope g1Synthetic;
    Allocator& a = initAllocator();
    RootSet& roots = a.getRootSet();
    const std::vector<i64> dims = {3};
    HPointer t = f64Tensor(dims, {1.0, 2.5, -3.0});
    roots.addRoot(&t);
    HPointer pair = alloc::tuple2(alloc::boxed(t), alloc::unboxedInt(7), 0x4);
    roots.addRoot(&pair);
    std::string err;
    snapshot::Snapshot* s = snapshot::retain(tg::Slot{hpBits(pair), 0, tg::kNoType}, &err);
    TEST_ASSERT(s != nullptr);
    HPointer copy = hpFromBits(snapshot::materialize(*s).bits);
    snapshot::unref(s);
    roots.addRoot(&copy);
    TEST_ASSERT(hpBits(copy) != hpBits(pair));
    TEST_ASSERT(equal(copy, pair));

    // A tensor CAF is copied into permanent space, not declined.
    static uint64_t slot = 0;
    const uint64_t declined0 = PermanentSpace::instance().stats.values_declined.load();
    const uint64_t bits = hpBits(t);
    const uint64_t out = eco_caf_promote(bits, &slot);
    TEST_ASSERT(out != bits);
    TEST_ASSERT(PermanentSpace::instance().stats.values_declined.load() == declined0);
    const void* orig = a.resolve(t);
    const void* perm = reinterpret_cast<const void*>(out);
    TEST_ASSERT(getObjectSize(const_cast<void*>(perm)) == getObjectSize(const_cast<void*>(orig)));
    TEST_ASSERT(std::memcmp(static_cast<const char*>(perm) + 8, static_cast<const char*>(orig) + 8,
                            getObjectSize(const_cast<void*>(orig)) - 8) == 0);
    for (HPointer* r : {&copy, &pair, &t}) roots.removeRoot(r);
}

// ---- Equality

void test_equality() { G1SyntheticHeapScope g1Synthetic;
    Allocator& a = initAllocator();
    alloc::RootedSlots s;
    s.push(f64Tensor({2, 2}, {1, 2, 3, 4}));          // 0
    s.push(f64Tensor({2, 2}, {1, 2, 3, 4}));          // 1: equal, built separately
    s.push(f64Tensor({4}, {1, 2, 3, 4}));             // 2: same count, other dims
    s.push(i32Tensor({2, 2}, {1, 2, 3, 4}));          // 3: other dtype, same values
    s.push(f64Tensor({2, 2}, {1, 2, 3, NAN}));        // 4: a NaN
    s.push(f64Tensor({2, 2}, {1, 2, 3, NAN}));        // 5
    s.push(f64Tensor({2}, {-0.0, 1}));                // 6: -0
    s.push(f64Tensor({2}, {0.0, 1}));                 // 7: +0
    s.push(f64Tensor({2, 2}, {1, 2, 3, 5}));          // 8: one element differs
    s.push(boolTensor({3}, {1, 0, 1}));               // 9
    s.push(boolTensor({3}, {1, 0, 1}));               // 10
    s.push(f64Tensor({3, 0}, {}));                    // 11: empty
    s.push(f64Tensor({3, 0}, {}));                    // 12
    s.push(f64Tensor({0, 3}, {}));                    // 13: empty, other dims
    TEST_ASSERT(equal(s[0], s[1]));
    TEST_ASSERT(!equal(s[0], s[2]));
    TEST_ASSERT(!equal(s[0], s[3]));
    TEST_ASSERT(!equal(s[4], s[5]));
    TEST_ASSERT(equal(s[4], s[4]));   // the same object
    TEST_ASSERT(equal(s[6], s[7]));
    TEST_ASSERT(!equal(s[0], s[8]));
    TEST_ASSERT(equal(s[9], s[10]));
    TEST_ASSERT(equal(s[11], s[12]));
    TEST_ASSERT(!equal(s[11], s[13]));
    // Nested in a tuple and a list.
    s.push(alloc::tuple2(alloc::boxed(s[0]), alloc::boxed(s[6]), 0));   // 14
    s.push(alloc::tuple2(alloc::boxed(s[1]), alloc::boxed(s[7]), 0));   // 15
    s.push(alloc::tuple2(alloc::boxed(s[1]), alloc::boxed(s[8]), 0));   // 16
    TEST_ASSERT(equal(s[14], s[15]));
    TEST_ASSERT(!equal(s[14], s[16]));
    s.push(alloc::cons(alloc::boxed(s[0]), alloc::listNil(), u8{0}));   // 17
    s.push(alloc::cons(alloc::boxed(s[1]), alloc::listNil(), u8{0}));   // 18
    s.push(alloc::cons(alloc::boxed(s[2]), alloc::listNil(), u8{0}));   // 19
    TEST_ASSERT(equal(s[17], s[18]));
    TEST_ASSERT(!equal(s[17], s[19]));
    (void)a;
}

// ---- Hash (definition v7)

void test_hash() { G1SyntheticHeapScope g1Synthetic;
    Allocator& a = initAllocator();
    alloc::RootedSlots s;
    s.push(f64Tensor({2, 2}, {1.5, -0.0, 3.0, -4.25}));   // 0
    s.push(f64Tensor({2, 2}, {1.5, 0.0, 3.0, -4.25}));    // 1: == to 0
    s.push(i32Tensor({3}, {1, -2, 3}));                   // 2
    s.push(boolTensor({}, {1}));                          // 3: rank 0
    s.push(f64Tensor({4}, {1.5, 0.0, 3.0, -4.25}));       // 4: other dims
    s.push(f64Tensor({4000}, std::vector<double>(4000, 2.0)));   // 5: a YLOS tensor
    // Pinned numbers, computed from the definition text (value-hash.md v7) by an independent script:
    // FNV-1a mixes of kTensor = 21, dtype, rank, each dim as two words, the raw CRC32C register (from
    // 0xFFFFFFFF, no final inversion) of the element bytes with -0 fed as +0, then fmix32 and nonZero.
    TEST_ASSERT(valueHash(s[0]) == 884222966);
    TEST_ASSERT(valueHash(s[2]) == 3654286446LL);
    TEST_ASSERT(valueHash(s[3]) == 3357911656LL);
    TEST_ASSERT(valueHash(s[0]) == valueHash(s[1]));
    TEST_ASSERT(valueHash(s[0]) != valueHash(s[4]));
    const int64_t h0 = valueHash(s[0]), h5 = valueHash(s[5]);
    s.push(alloc::tuple2(alloc::boxed(s[0]), alloc::unboxedInt(1), 0x4));   // 6
    s.push(alloc::tuple2(alloc::boxed(s[1]), alloc::unboxedInt(1), 0x4));   // 7
    TEST_ASSERT(valueHash(s[6]) == valueHash(s[7]));
    const int64_t h6 = valueHash(s[6]);
    a.minorGC();
    TEST_ASSERT(valueHash(s[0]) == h0 && valueHash(s[5]) == h5 && valueHash(s[6]) == h6);
    a.majorGC();
    TEST_ASSERT(valueHash(s[0]) == h0 && valueHash(s[5]) == h5 && valueHash(s[6]) == h6);
}

// ---- Printing (the untyped printer: the Tensor form)

void test_printing() { G1SyntheticHeapScope g1Synthetic;
    initAllocator();
    alloc::RootedSlots s;
    s.push(f64Tensor({2, 2}, {1.5, -0.0, 3.0, -4.25}));
    s.push(i32Tensor({3}, {1, -2, 3}));
    s.push(boolTensor({2}, {1, 0}));
    s.push(f64Tensor({}, {0.1}));
    TEST_ASSERT(printed(s[0]) == "<tensor F64 [2,2] [1.5,0,3,-4.25]>");
    TEST_ASSERT(printed(s[1]) == "<tensor I32 [3] [1,-2,3]>");
    TEST_ASSERT(printed(s[2]) == "<tensor Boolean [2] [True,False]>");
    TEST_ASSERT(printed(s[3]) == "<tensor F64 [] [0.1]>");
}

// ---- Limits (death tests)

#if !defined(_WIN32)
void expectTensorAbort(std::vector<i64> dims, u32 rank, const char* text) {
    ForkedChild::ChildResult r = ForkedChild::runInChild([&]() {
        (void)alloc::allocTensorBlank(TDT_F64, rank, dims.data());
        return 0;
    });
    if (!WIFSIGNALED(r.status) || WTERMSIG(r.status) != SIGABRT)
        TEST_FAIL(std::string("tensor limit did not abort: ") + text);
    if (r.stderrText.find("HEAP_099") == std::string::npos || r.stderrText.find(text) == std::string::npos)
        TEST_FAIL("tensor limit message: " + r.stderrText);
}
#endif

void test_limits() { G1SyntheticHeapScope g1Synthetic;
#if !defined(_WIN32)
    initAllocator();
    expectTensorAbort({3, -1}, 2, "tensor dimension -1 is invalid");
    expectTensorAbort(std::vector<i64>(9, 1), 9, "tensor rank 9 is invalid");
    expectTensorAbort({kTensorMaxElements + 1}, 1, "tensor of 2147483640 elements exceeds the limit");
    expectTensorAbort({65536, 65536}, 2, "tensor of 4294967296 elements exceeds the limit");
    expectTensorAbort({1LL << 40, 1LL << 40}, 2, "exceeds the limit");   // an overflowing product
    // The limit itself is accepted by the checks (not allocated here: 16 GiB).
    TEST_ASSERT(kTensorMaxElements == 2147483639);
#endif
}

} // namespace

void registerTensorObjectTests(Testing::TestSuite& suite) {
    suite.add(Testing::TestCase("TensorObject: HEAP_099 layout: the footprint follows from the header word", test_layout));
    suite.add(Testing::TestCase("TensorObject: HEAP_099 small and YLOS tensors survive minors and majors", test_survival));
    suite.add(Testing::TestCase("TensorObject: HEAP_099 dead YLOS tensors are freed at the next minor", test_reclamation));
    suite.add(Testing::TestCase("TensorObject: HEAP_099 a small tensor is promoted intact", test_promotion));
    suite.add(Testing::TestCase("TensorObject: HEAP_099 snapshot and CAF promotion copy a tensor", test_snapshot_and_permanent));
    suite.add(Testing::TestCase("TensorObject: HEAP_099 == on tensors: dtype, dims, elements (NaN, -0)", test_equality));
    suite.add(Testing::TestCase("TensorObject: hash v7 tensors: pinned numbers, -0, stable across GC", test_hash));
    suite.add(Testing::TestCase("TensorObject: HEAP_099 Debug.toString prints the Tensor form", test_printing));
    suite.add(Testing::TestCase("TensorObject: HEAP_099 allocTensorBlank aborts past the limits", test_limits));
}
