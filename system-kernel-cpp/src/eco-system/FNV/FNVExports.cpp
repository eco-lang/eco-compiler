//===- FNVExports.cpp - C-linkage exports for eco/system's FNV kernel -----===//
//
// `FNV.hash : a -> Int` (and `Hash.hash`, which is the same kernel) is eco's value hash, which SeqDict
// and SeqSet key their trie on. The function itself lives in the runtime
// (runtime/src/allocator/ValueHash.cpp, defined in design_docs/theory/runtime/value-hash.md), so that
// compiled code's `eco.hash` op can share it; this export serves the calls the compiler does not turn
// into that op, such as `FNV.hash` used as a function value.
//
// `hashed` and `value` are eco/system's `Hash.Hashed` (HEAP_089): a `Tag_Hashed` object
// (`ElmHashed`) holding a value and its hash, or a view (HEAP_091) of an object that carries its own hash. The value hash reads a `Hashed`'s stored hash instead of
// walking its value, so a structure built from `Hashed` parts hashes in O(1) per part, and `Hash.hash`
// of a `Hashed` is its stored hash.
//
//===----------------------------------------------------------------------===//

#include "KernelExports.h"
#include "allocator/Allocator.hpp"
#include "allocator/Heap.hpp"
#include "allocator/RuntimeExports.h"
#include "allocator/HeapHelpers.hpp"
#include "allocator/StringOps.hpp"
#include "allocator/ValueHash.hpp"

#include <cassert>
#include <cstring>

using namespace Elm;

extern "C" int64_t Eco_Kernel_FNV_hash(Elm::HPtr value) {
    return eco_hash_value(value);
}

// Returns a `Hashed` of `value`. A heap object with a hash slot (HEAP_090) is its own `Hashed`: the result is
// its view (HEAP_091), its word with the view bit, and nothing is allocated. So is a String with a HEAP_088
// slot (32 units or more, or a slice, rope, UTF-8 view or large String), whose slot is filled first, so that
// its value hash is a computation from the slot and the length. Otherwise the result is a new
// wrapper: the hash, computed first (the walk allocates nothing), then the object. The allocation is a GC
// point, so `value` is rooted across it and read back from the root. A view's value is never itself viewed
// (that would give the same word): a `Hashed` of a `Hashed` view is a wrapper.
extern "C" Elm::HPtr Eco_Kernel_FNV_hashed(Elm::HPtr value) {
    const u64 bits = value.toBits();
    if (!isConstantBits(bits) && !isViewBits(bits)) {
        void* obj = Allocator::instance().resolve(hpFromBits(bits));
        if (hasHashSlot(static_cast<Header*>(obj))) return Elm::HPtr::fromBits(bits | VIEW_BIT);
        if (alloc::isString(obj) && stringHashSlot(obj) != nullptr && StringOps::length(obj) > 0) {
            (void)stringRaw(obj);   // fills the slot (HEAP_088 (b))
            return Elm::HPtr::fromBits(bits | VIEW_BIT);
        }
    }
    const u32 h = static_cast<u32>(eco_hash_value(value));
    HPointer v = value.toHPointer();
    uint64_t roots[1];
    std::memcpy(&roots[0], &v, sizeof(v));
    void* obj = eco_alloc_with_roots(Tag_Hashed, sizeof(ElmHashed), roots, 1, 0x1);
    ElmHashed* hd = static_cast<ElmHashed*>(obj);
    hd->hash = h;
    hd->reserved = 0;
    std::memcpy(&hd->value, &roots[0], sizeof(hd->value));
    return Elm::HPtr::fromBits(hpBits(Allocator::instance().wrap(hd)));
}

// Returns the value of the `Hashed` `hashedValue`: a view's word without the view bit (HEAP_091), or a
// wrapper's `value`.
extern "C" Elm::HPtr Eco_Kernel_FNV_value(Elm::HPtr hashedValue) {
    const u64 bits = hashedValue.toBits();
    if (isViewBits(bits)) {
        assert([&] {
            void* o = Allocator::instance().resolve(hpFromBits(bits));
            return hasHashSlot(static_cast<Header*>(o)) || (alloc::isString(o) && stringHashSlot(o) != nullptr);
        }() && "a Hashed view refers to an object without a hash slot (HEAP_091)");
        return Elm::HPtr::fromBits(stripView(bits));
    }
    auto* hd = static_cast<ElmHashed*>(Allocator::instance().resolve(hashedValue.toHPointer()));
    return Elm::HPtr::fromBits(hpBits(hd->value));
}
