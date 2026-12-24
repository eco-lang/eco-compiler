//===- FNVExports.cpp - C-linkage exports for eco/system's FNV kernel -----===//
//
// eco/system's `SeqDict`, `SeqSet` and `Kv` find a key of any type by a hash of it, and `Hash.Hashed` pairs a value
// with its hash so that the hash need not be worked out again. This file has the C functions behind the Elm modules
// `FNV` and `Hash` for native code: `hash`, `hashed` and `value`. The JVM and JavaScript outputs have their own.
//
// The hash is the runtime's value hash, which `ValueHash.hpp` defines. Compiled code does much of this work without
// these functions: it computes hashes, makes the `Hashed` of a constructor it has just built and reads the value of a
// `Hashed` inline where it can, so what is done here must agree with what it does.
//
// A `Hashed` has one of two forms, which its word alone tells apart:
//
//   - A *view* is the word of an object that has a hash slot, with `VIEW_BIT` set. The slot is a place in the object
//     for its hash or, in a String, for a number from which the hash is quickly computed. Making a view allocates
//     nothing on the Elm heap.
//   - A *wrapper* is an `ElmHashed`, a small object that holds the value and its hash. An Int, Float or Char is held
//     raw, with its slot kind (1 Int, 2 Float, 3 Char) in the header.
//
// When a value that contains a `Hashed` is hashed, the stored hash stands for the value inside, which is walked only
// if it is viewed and its slot is still empty.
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

/// Returns the value hash of `value`, any boxed value: a number in [1, 2^32). For a `Hashed` it is the stored hash.
///
/// It allocates nothing on the Elm heap, but may fill empty hash slots.
extern "C" int64_t Eco_Kernel_FNV_hash(Elm::HPtr value) {
    return eco_hash_value(value);
}

/// Returns a new wrapper with the hash `h` and the raw value `v`, whose slot kind is `kind`: 1 Int, 2 Float or 3 Char.
/// A GC point.
static Elm::HPtr makeRawHashed(u32 h, Unboxable v, u8 kind) {
    void* obj = eco_alloc_with_roots(Tag_Hashed, sizeof(ElmHashed), nullptr, 0, 0);
    ElmHashed* hd = static_cast<ElmHashed*>(obj);
    hd->header.unboxed = kind;   // the allocation set it to 0
    hd->hash = h;
    hd->reserved = 0;
    hd->value = v;
    return Elm::HPtr::fromBits(hpBits(Allocator::instance().wrap(hd)));
}

/// Returns a `Hashed` of `value`, any boxed value.
///
/// The result is a view if `value` is a `Custom`, a `Record` or a non-empty String that has a hash slot, and is not
/// itself a view. A constructor tag in the word of `value` stays in the view, but the stored hash of a String view
/// leaves it out. An empty slot of a String is filled here, as `stringRaw` describes. That of a `Custom` or `Record` is
/// left empty, and is filled when the hash is first read.
///
/// Otherwise the result is a new wrapper, and the call is a GC point. A view is wrapped because it has the view bit
/// already, so viewing it again would give back the same word. `value` need not be rooted by the caller.
extern "C" Elm::HPtr Eco_Kernel_FNV_hashed(Elm::HPtr value) {
    const u64 bits = value.toBits();
    if (!isConstantBits(bits) && !isViewBits(bits)) {
        void* obj = Allocator::resolveFast(hpFromBits(bits));
        if (hasHashSlot(static_cast<Header*>(obj))) return Elm::HPtr::fromBits(bits | VIEW_BIT);
        if (alloc::isString(obj) && stringHashSlot(obj) && StringOps::length(obj) > 0) {
            (void)stringRaw(obj);   // called to fill the slot
            return Elm::HPtr::fromBits(bits | VIEW_BIT);
        }
    }
    // Hashed before the allocation below, which may move the object. The hash itself moves nothing.
    const u32 h = static_cast<u32>(eco_hash_value(value));
    // A boxed Int, Float or Char is unpacked, because compiled code that knows the type reads the wrapper's value raw.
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

/// Returns a new wrapper that holds the Int `v` raw. Its hash is the one a boxed Int of the same value has. A GC point.
extern "C" Elm::HPtr Eco_Kernel_FNV_hashed_Int(int64_t v) {
    return makeRawHashed(static_cast<u32>(eco_hash_i64(v)), alloc::unboxedInt(v), 1);
}

/// Returns a new wrapper that holds the Float `v` raw. Its hash is the one a boxed Float of the same value has. A GC
/// point.
extern "C" Elm::HPtr Eco_Kernel_FNV_hashed_Float(double v) {
    return makeRawHashed(static_cast<u32>(eco_hash_f64(v)), alloc::unboxedFloat(v), 2);
}

/// Returns a new wrapper that holds a Char raw: the code point in the low 32 bits of `c_raw`, whose other bits are
/// ignored. Its hash is the one a boxed Char of the same value has. A GC point.
extern "C" Elm::HPtr Eco_Kernel_FNV_hashed_Char(uint64_t c_raw) {
    const uint32_t c = static_cast<uint32_t>(c_raw & 0xFFFFFFFFu);
    return makeRawHashed(static_cast<u32>(eco_hash_char(static_cast<int32_t>(c))), alloc::unboxedChar(c), 3);
}

/// Returns the value inside `hashedValue`, which must be a `Hashed`, as a boxed value.
///
/// For a view that is its word without the view bit, and for a wrapper of a boxed value the word it holds. If the
/// wrapper holds an Int, Float or Char raw, the value is boxed, which aborts the program unless boxes are permitted, as
/// `alloc::allocInt` describes. Only that last case is a GC point.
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
    if (kind != 0) return Elm::HPtr::fromBits(hpBits(alloc::boxElement(hd->value, kind)));
    return Elm::HPtr::fromBits(hpBits(hd->value.p));
}
