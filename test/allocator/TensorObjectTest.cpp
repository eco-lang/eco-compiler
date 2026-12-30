// A tensor, `ElmTensor`, keeps its shape and its elements in one heap object that holds no HPointers. The collector,
// `==`, the value hash, the printer and the copiers must each handle that form, so a mistake in one of them can go
// unseen by tests that use other values. These tests build tensors directly with `alloc::allocTensorBlank` and put them
// through each of those.
//
// The fixture is a fresh heap for each test, made by `initAllocator()` with the default configuration
// (`ECO_TEST_MINOR_THREADS` can change its parallel minor settings), so the nursery is the region nursery and the
// large-object threshold is 8 KiB. A tensor of that size or more starts as a young large object: it is placed outside
// the nursery and does not move, and a minor collection can free it while it is young. Elements come from vectors of
// F64, I32 or Bool values, or from `pattern`, which gives bytes for any element type. The tensors made only to be freed
// are filled with one repeated byte. Each test opens a `G1SyntheticHeapScope`, so `validateListSlotKind` and
// `validateCanonicalKinds` check nothing on its thread.
//
// What the tests establish:
//
// - Layout: for seven shapes and each of the six element types, the footprint computed from the header word alone, the
//   header's fields, the dimensions, the elements and the zeroed padding are as expected.
// - Survival: for each element type, a small rooted tensor and one of 16,000 element bytes keep their contents over
//   three rounds of a minor and a major collection. The large one starts as a young large object and never moves.
// - Reclamation: after 100 unrooted 32,000-byte tensors, one minor collection brings the count of young large objects
//   and the bytes in use for large objects back to what they were.
// - Promotion: a small I64 tensor reaches the old generation, and is intact there and after a major collection.
// - Copying: a pair holding a tensor comes back from a snapshot as a different, equal pair, and `eco_caf_promote`
//   copies a tensor rather than declining it.
// - Equality: `==` on tensors alone depends on element type, dimensions and elements. A pair and a list holding tensors
//   are each compared with an equal one and with one that holds a tensor of other dimensions.
// - Hash: three pinned numbers, -0 hashing as 0, and hashes unchanged by collections.
// - Printing: the untyped printer's text for four tensors.
// - Limits: `allocTensorBlank` aborts with its message for a negative dimension, a rank of 9 and too many elements.
//   This test forks, so on Windows it checks nothing.
//
// Among what is not tested: equality, hashing and printing of F32, I64 and U8 tensors; equality of two I32 tensors; the
// typed printer; an invalid element type; an element count that overflows 64 bits; and allocating a tensor of the
// greatest size allowed.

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

/// Returns `p` as the word that the runtime's and the kernels' C functions take.
HPtr hp(HPointer p) { return HPtr::fromHPointer(p); }

/// Returns the value hash of `p`.
int64_t valueHash(HPointer p) { return eco_hash_value(hp(p)); }

/// Returns whether `a` and `b` are equal by Elm's `==`.
bool equal(HPointer a, HPointer b) { return boolValueBits(Elm_Kernel_Utils_equal(hp(a), hp(b)).toBits()) != 0; }

/// Returns the old generation of the calling thread's heap, which must exist. The reference is valid while that
/// heap lives; `initAllocator` destroys it.
OldGenSpace& oldGen(Allocator& a) { return AllocatorTestAccess::getThreadHeap(a)->getOldGen(); }

/// Every `TensorDType`.
const u8 kDTypes[] = {TDT_F64, TDT_F32, TDT_I64, TDT_I32, TDT_U8, TDT_Bool};

/// Returns `n` rounded up to a multiple of 8.
size_t round8(size_t n) { return (n + 7) & ~size_t{7}; }

/// Returns `n` element bytes for a tensor of type `dtype`. They vary with the position and with `seed`, and for
/// `TDT_Bool` each is 0 or 1. The bytes of a wider element are not chosen to make any particular number.
std::vector<u8> pattern(u8 dtype, size_t n, u32 seed) {
    std::vector<u8> v(n);
    for (size_t i = 0; i < n; ++i)
        v[i] = dtype == TDT_Bool ? static_cast<u8>((i + seed) & 1) : static_cast<u8>(i * 31 + seed * 7 + 5);
    return v;
}

/// Returns a new tensor with elements of type `dtype` and dimensions `dims`, whose element bytes are `bytes`.
///
/// `bytes` must have exactly as many bytes as the elements take, which is not checked. May collect. The result is not
/// rooted.
HPointer makeTensor(u8 dtype, std::vector<i64> dims, const std::vector<u8>& bytes) {
    alloc::BlankTensor b = alloc::allocTensorBlank(dtype, static_cast<u32>(dims.size()), dims.data());
    if (!bytes.empty()) std::memcpy(b.data, bytes.data(), bytes.size());
    return b.hp;
}

/// Returns a new F64 tensor with dimensions `dims` and elements `xs`, on the same terms as `makeTensor`.
HPointer f64Tensor(std::vector<i64> dims, const std::vector<double>& xs) {
    std::vector<u8> bytes(xs.size() * 8);
    if (!xs.empty()) std::memcpy(bytes.data(), xs.data(), bytes.size());
    return makeTensor(TDT_F64, std::move(dims), bytes);
}

/// Returns a new I32 tensor with dimensions `dims` and elements `xs`, on the same terms as `makeTensor`.
HPointer i32Tensor(std::vector<i64> dims, const std::vector<int32_t>& xs) {
    std::vector<u8> bytes(xs.size() * 4);
    if (!xs.empty()) std::memcpy(bytes.data(), xs.data(), bytes.size());
    return makeTensor(TDT_I32, std::move(dims), bytes);
}

/// Returns a new Bool tensor with dimensions `dims` and elements `xs`, each 0 or 1, on the same terms as `makeTensor`.
HPointer boolTensor(std::vector<i64> dims, const std::vector<u8>& xs) { return makeTensor(TDT_Bool, std::move(dims), xs); }

/// Fails the test unless the tensor `t` has element type `dtype`, dimensions `dims` and element bytes `bytes`, and
/// `flags` and `reserved` 0. `t` must refer to a tensor, which `alloc::tensorOf` asserts. `what` starts the failure
/// message and must not be null. The padding is not checked.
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

/// Returns the text the untyped printer gives for `v`. May collect.
std::string printed(HPointer v) {
    HPointer s = eco_value_to_string(hp(v)).toHPointer();
    return StringOps::toStdString(Allocator::instance().resolve(s));
}

// ---- Layout

/// Checks the size, header fields, contents and padding of new tensors of each element type, in seven shapes that
/// include rank 0, rank 8, an empty tensor and element counts that need padding.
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
            // A copy, with no tensor after it: the size must follow from the header word alone.
            const Header copy = *getHeader(obj);
            const size_t expected = 16 + 8 * dims.size() + round8(nbytes);
            TEST_ASSERT(getObjectSizeFromHeader(&copy) == expected);
            TEST_ASSERT(getObjectSize(obj) == expected);
            TEST_ASSERT(copy.size == dims.size() + round8(nbytes) / 8);
            TEST_ASSERT(copy.unboxed == 0 && copy.refcount == 0 && copy.builder == 0);
            TEST_ASSERT(expected >= 16);   // The least size of a heap object.
            checkTensor(t, dt, dims, bytes, "layout");
            // The padding after the last element is 0.
            const u8* data = tensorData(static_cast<const ElmTensor*>(obj));
            for (size_t i = nbytes; i < round8(nbytes); ++i) TEST_ASSERT(data[i] == 0);
            TEST_ASSERT(tensorTailWords(static_cast<u8>(dims.size()), count, dt) == copy.size);
        }
    }
}

// ---- Survival, placement, promotion

/// Checks, for each element type, that a small rooted tensor starts in the nursery and one of 16,000 element bytes as
/// a young large object, and that both keep their contents over three rounds of a minor and a major collection. The
/// large one must also keep its address. Where the small one is after each collection is not checked.
void test_survival() { G1SyntheticHeapScope g1Synthetic;
    Allocator& a = initAllocator();
    RootSet& roots = a.getRootSet();
    OldGenSpace& og = oldGen(a);
    for (u8 dt : kDTypes) {
        const u32 w = tensorElemWidth(dt);
        const std::vector<i64> smallDims = {3, 4};
        const std::vector<i64> largeDims = {static_cast<i64>(16000 / w)};   // 16,000 element bytes.
        const std::vector<u8> sb = pattern(dt, 12 * w, 1);
        const std::vector<u8> lb = pattern(dt, 16000, 2);
        HPointer small = makeTensor(dt, smallDims, sb);
        roots.addRoot(&small);
        HPointer large = makeTensor(dt, largeDims, lb);
        roots.addRoot(&large);
        TEST_ASSERT(a.isInNursery(a.resolve(small)));
        void* l0 = a.resolve(large);
        TEST_ASSERT(!a.isInNursery(l0));
        TEST_ASSERT(og.isYoungLarge(l0));
        for (int round = 0; round < 3; ++round) {
            for (int i = 0; i < 50; ++i) (void)alloc::allocInt(i);   // Garbage.
            a.minorGC();
            TEST_ASSERT(a.resolve(large) == l0);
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

/// Checks that a minor collection after 100 unrooted 32,000-byte tensors leaves as many young large objects, and as
/// many bytes in use in the large-object space, as there were before them. Some may be freed by an earlier collection
/// that an allocation starts. At least 100 allocations must have been made in that space meanwhile.
void test_reclamation() { G1SyntheticHeapScope g1Synthetic;
    Allocator& a = initAllocator();
    OldGenSpace& og = oldGen(a);
    a.minorGC();
    const size_t young0 = og.youngLargeCount();
    const auto st0 = og.largeObjectSpace().stats();
    const uint64_t live0 = st0.alloc_bytes - st0.free_bytes;
    const std::vector<i64> dims = {4000};   // 32,000 bytes of F64.
    for (int i = 0; i < 100; ++i) {
        alloc::BlankTensor b = alloc::allocTensorBlank(TDT_F64, 1, dims.data());
        std::memset(b.data, i, 32000);
    }
    a.minorGC();
    TEST_ASSERT(og.youngLargeCount() == young0);
    const auto st1 = og.largeObjectSpace().stats();
    TEST_ASSERT(st1.allocs >= st0.allocs + 100);
    TEST_ASSERT(st1.alloc_bytes - st1.free_bytes == live0);
}

/// Checks that a small I64 tensor moves from the nursery to the old generation with its contents intact, and that
/// they are still intact after a major collection.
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

// ---- Snapshot and permanent space

/// Checks that a tensor can be copied out of the collected heap in two ways.
///
/// A pair of a tensor and an Int goes through a snapshot and comes back as a different pair that equals the first.
/// That the tensor in it is a different object is not checked. Then `eco_caf_promote`, which copies the value of a
/// top-level constant to permanent space, must return a new word without counting a declined value, and the object
/// there must have the same size as the tensor and the same bytes after the header.
///
/// The second part fails if the environment variable `ECO_CAF_PERMANENT` starts with `0`, which turns promotion off.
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

    // Static, because a value that is not promoted has its slot registered as a root.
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

/// Checks `==` on tensors.
///
/// Tensors built separately from the same type, dimensions and elements are equal, and so are empty ones. A
/// difference in dimensions, in element type or in one element makes them unequal, even if the element count or the
/// numbers agree. Elements that are NaN are unequal, but a tensor equals itself even if it holds one, and -0 equals
/// 0. Pairs of tensors are equal if only the sign of a zero differs, and unequal if their second tensors have different
/// dimensions and elements. Lists of one tensor are equal if the tensors are, and unequal if the dimensions differ.
void test_equality() { G1SyntheticHeapScope g1Synthetic;
    Allocator& a = initAllocator();
    alloc::RootedSlots s;
    s.push(f64Tensor({2, 2}, {1, 2, 3, 4}));          // 0
    s.push(f64Tensor({2, 2}, {1, 2, 3, 4}));          // 1: the same contents as 0
    s.push(f64Tensor({4}, {1, 2, 3, 4}));             // 2: the elements of 0 in other dimensions
    s.push(i32Tensor({2, 2}, {1, 2, 3, 4}));          // 3: the numbers of 0 in another element type
    s.push(f64Tensor({2, 2}, {1, 2, 3, NAN}));        // 4: holds a NaN
    s.push(f64Tensor({2, 2}, {1, 2, 3, NAN}));        // 5
    s.push(f64Tensor({2}, {-0.0, 1}));                // 6: holds -0
    s.push(f64Tensor({2}, {0.0, 1}));                 // 7: holds 0 where 6 holds -0
    s.push(f64Tensor({2, 2}, {1, 2, 3, 5}));          // 8: differs from 0 in one element
    s.push(boolTensor({3}, {1, 0, 1}));               // 9
    s.push(boolTensor({3}, {1, 0, 1}));               // 10
    s.push(f64Tensor({3, 0}, {}));                    // 11: empty
    s.push(f64Tensor({3, 0}, {}));                    // 12
    s.push(f64Tensor({0, 3}, {}));                    // 13: empty, with other dimensions than 11
    TEST_ASSERT(equal(s[0], s[1]));
    TEST_ASSERT(!equal(s[0], s[2]));
    TEST_ASSERT(!equal(s[0], s[3]));
    TEST_ASSERT(!equal(s[4], s[5]));
    TEST_ASSERT(equal(s[4], s[4]));   // The same object.
    TEST_ASSERT(equal(s[6], s[7]));
    TEST_ASSERT(!equal(s[0], s[8]));
    TEST_ASSERT(equal(s[9], s[10]));
    TEST_ASSERT(equal(s[11], s[12]));
    TEST_ASSERT(!equal(s[11], s[13]));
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

// ---- Hash

/// Checks the value hash of tensors: pinned numbers for an F64, an I32 and a rank 0 Bool tensor, the same hash for
/// tensors that differ only in the sign of a zero, alone and inside a pair, and different hashes for the same
/// elements in different dimensions. The hashes of a small tensor, a young large one and a pair holding a tensor must
/// not change over a minor and a major collection. The hash of the large one is not pinned.
void test_hash() { G1SyntheticHeapScope g1Synthetic;
    Allocator& a = initAllocator();
    alloc::RootedSlots s;
    s.push(f64Tensor({2, 2}, {1.5, -0.0, 3.0, -4.25}));   // 0
    s.push(f64Tensor({2, 2}, {1.5, 0.0, 3.0, -4.25}));    // 1: equal to 0 by `==`
    s.push(i32Tensor({3}, {1, -2, 3}));                   // 2
    s.push(boolTensor({}, {1}));                          // 3: rank 0
    s.push(f64Tensor({4}, {1.5, 0.0, 3.0, -4.25}));       // 4: the elements of 1 in other dimensions
    s.push(f64Tensor({4000}, std::vector<double>(4000, 2.0)));   // 5: a young large object
    // The pinned numbers are a 32-bit FNV-1a hash that mixes in, word by word: 21, which marks a tensor; the element
    // type; the rank; each dimension as two words, low half first; and the CRC32C of the element bytes, started from
    // 0xFFFFFFFF, without the final inversion and with -0 taken as 0. The MurmurHash3 finalizer is then applied, and a
    // result of 0 would become 1.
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

// ---- Printing

/// Checks the exact text the untyped printer gives for two F64 tensors, one of them of rank 0, an I32 and a Bool one.
/// In that text -0 prints as `0`, and the element type of Bool as `Boolean`.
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
/// Fails the test unless allocating an F64 tensor with the first `rank` dimensions of `dims`, in a forked child, ends
/// in SIGABRT with both `HEAP_099`, which the tensor limit messages contain, and `text` in what the child wrote to
/// stderr. `dims` must have at least `rank` entries, and `text` must not be null.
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

/// Checks that `allocTensorBlank` aborts with its message for a negative dimension, for rank 9, for one element more
/// than `kTensorMaxElements`, and for two shapes whose dimensions multiply to more than that. The greatest count
/// allowed is only compared with its number, not allocated, since an F64 tensor of that size takes 16 GiB. On
/// Windows, which has no `fork`, the test checks nothing.
void test_limits() { G1SyntheticHeapScope g1Synthetic;
#if !defined(_WIN32)
    initAllocator();
    expectTensorAbort({3, -1}, 2, "tensor dimension -1 is invalid");
    expectTensorAbort(std::vector<i64>(9, 1), 9, "tensor rank 9 is invalid");
    expectTensorAbort({kTensorMaxElements + 1}, 1, "tensor of 2147483640 elements exceeds the limit");
    expectTensorAbort({65536, 65536}, 2, "tensor of 4294967296 elements exceeds the limit");
    expectTensorAbort({1LL << 40, 1LL << 40}, 2, "exceeds the limit");   // The first dimension alone is over the limit.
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
