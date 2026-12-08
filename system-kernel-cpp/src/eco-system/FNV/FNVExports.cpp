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

// Returns a new wrapper of hash `h` holding the raw value `v` of slot kind `kind` (1 Int, 2 Float, 3 Char),
// which no collector traces (HEAP_089). Allocates; nothing needs rooting.
static Elm::HPtr makeRawHashed(u32 h, Unboxable v, u8 kind) {
    void* obj = eco_alloc_with_roots(Tag_Hashed, sizeof(ElmHashed), nullptr, 0, 0);
    ElmHashed* hd = static_cast<ElmHashed*>(obj);
    hd->header.unboxed = kind;   // after the allocation zeroed it
    hd->hash = h;
    hd->reserved = 0;
    hd->value = v;
    return Elm::HPtr::fromBits(hpBits(Allocator::instance().wrap(hd)));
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
        void* obj = Allocator::resolveFast(hpFromBits(bits));
        if (hasHashSlot(static_cast<Header*>(obj))) return Elm::HPtr::fromBits(bits | VIEW_BIT);
        if (alloc::isString(obj) && stringHashSlot(obj) && StringOps::length(obj) > 0) {
            (void)stringRaw(obj);   // fills the slot (HEAP_088 (b))
            return Elm::HPtr::fromBits(bits | VIEW_BIT);
        }
    }
    const u32 h = static_cast<u32>(eco_hash_value(value));
    // A boxed Int, Float or Char (from generic code) is stored raw with its kind, the canonical form a `Hashed
    // Int` has (HEAP_089), so that code reading it by its static type reads it raw. Sound by MONO_028: a value of
    // Mono type Int is an Int.
    if (!isConstantBits(bits) && !isViewBits(bits)) {
        const Header* hdr = static_cast<const Header*>(Allocator::resolveFast(hpFromBits(bits)));
        const u8 k = hdr->tag == Tag_Int ? 1 : hdr->tag == Tag_Float ? 2 : hdr->tag == Tag_Char ? 3 : 0;
        if (k != 0) {
            Unboxable raw;
            const char* base = reinterpret_cast<const char*>(hdr) + sizeof(Header);
            if (k == 3) {
                uint32_t c;
                std::memcpy(&c, base, sizeof c);
                raw = alloc::unboxedChar(c);
            } else {
                std::memcpy(&raw, base, sizeof raw);
            }
            return makeRawHashed(h, raw, k);
        }
    }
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

// `Hash.hashed` of an Int (Float, Char), which the compiler passes raw (plans/primitive-boxing-elimination.md
// step 6f): a wrapper holding it raw with its kind. Its hash is the boxed value's (`eco_hash_i64` and its kin
// hash as the walker hashes a boxed Int), so a raw and a boxed wrapper of one value are equal and hash alike.
extern "C" Elm::HPtr Eco_Kernel_FNV_hashed_Int(int64_t v) {
    return makeRawHashed(static_cast<u32>(eco_hash_i64(v)), alloc::unboxedInt(v), 1);
}

extern "C" Elm::HPtr Eco_Kernel_FNV_hashed_Float(double v) {
    return makeRawHashed(static_cast<u32>(eco_hash_f64(v)), alloc::unboxedFloat(v), 2);
}

// The Char (a code point) arrives as uint64_t, and only its low 32 bits are used.
extern "C" Elm::HPtr Eco_Kernel_FNV_hashed_Char(uint64_t c_raw) {
    const uint32_t c = static_cast<uint32_t>(c_raw & 0xFFFFFFFFu);
    return makeRawHashed(static_cast<u32>(eco_hash_char(static_cast<int32_t>(c))), alloc::unboxedChar(c), 3);
}

// Returns the value of the `Hashed` `hashedValue`, boxed: a view's word without the view bit (HEAP_091), or a
// wrapper's `value`, boxed when the wrapper holds a raw Int, Float or Char (this kernel's `a` result is boxed,
// its ABI; compiled code at a primitive type reads the raw value inline instead, `eco.hashed.value`).
extern "C" Elm::HPtr Eco_Kernel_FNV_value(Elm::HPtr hashedValue) {
    const u64 bits = hashedValue.toBits();
    if (isViewBits(bits)) {
        assert([&] {
            void* o = Allocator::resolveFast(hpFromBits(bits));
            return hasHashSlot(static_cast<Header*>(o)) || (alloc::isString(o) && stringHashSlot(o));
        }() && "a Hashed view refers to an object without a hash slot (HEAP_091)");
        return Elm::HPtr::fromBits(stripView(bits));
    }
    auto* hd = static_cast<ElmHashed*>(Allocator::resolveFast(hashedValue.toHPointer()));
    const u32 kind = hashedValueKind(hd);
    // REP_BOX_002 (plans/primitive-boxing-zero.md §6): the untyped root at a primitive type, which code generation
    // never selects (eco.hashed.value reads it raw). No program reaches this now (the corpus and self-build censuses
    // count 0); with ECO_FORBID_PRIMITIVE_BOXES at 1 a box made here aborts.
    if (kind != 0) return Elm::HPtr::fromBits(hpBits(alloc::boxElement(hd->value, kind)));
    return Elm::HPtr::fromBits(hpBits(hd->value.p));
}
