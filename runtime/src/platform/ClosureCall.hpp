//===- ClosureCall.hpp - Kind-aware closure calls from the runtime --------===//
//
// The runtime calls Elm closures (a program's `init`, `update` and `subscriptions`, a flags thunk, a port's
// tagger, a custom stream's step function) with values that may be Int, Float or Char. `Scheduler::callClosureN`
// takes and returns boxed HPointers only, so a primitive passed through it is boxed on the way in and the result on
// the way out, to be unboxed by the callee or the caller straight after. `callClosureK` passes each argument in its
// own kind and returns the result in the closure's own kind, so nothing is boxed that neither side needs boxed
// (plans/primitive-boxing-elimination.md step 5, REP_BOX_001). A closure slot of kind 0 given a raw value still
// gets a box: the callee's ABI.
//
// A `KSlot` is a word and its kind (0 boxed, an encoded HPointer; 1 Int; 2 Float, the bits of a double; 3 Char, a
// code point). A `KSlot` of kind 0 is a heap reference like any other: it is stale after a collection unless the
// holder roots it. One of another kind is plain data and must never be given to a root guard or a scanner.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_PLATFORM_CLOSURE_CALL_HPP
#define ECO_PLATFORM_CLOSURE_CALL_HPP

#include "../allocator/Allocator.hpp"
#include "../allocator/Heap.hpp"
#include "../allocator/HeapHelpers.hpp"
#include "../allocator/RuntimeExports.h"

#include <cstdint>
#include <cstring>
#include <memory>

namespace Elm::Platform {

// A value and its slot kind (0 boxed, 1 Int, 2 Float, 3 Char). For kind 0, `bits` is an encoded HPointer.
struct KSlot {
    uint64_t bits;
    uint8_t kind;
};

// Returns the encoded HPointer `hp` as a slot of kind 0.
inline KSlot boxedSlot(HPointer hp) {
    KSlot s{0, 0};
    std::memcpy(&s.bits, &hp, sizeof s.bits);
    return s;
}

// Returns `s` as an `Unboxable`: `.p` for kind 0, the raw value otherwise.
inline Unboxable unboxableOf(KSlot s) {
    Unboxable u;
    std::memcpy(&u, &s.bits, sizeof u);
    return u;
}

// Applies `closure` to the `n` arguments in `args`, each in its own kind, and returns the result in the closure's
// own result kind when the arguments exactly fill it, else boxed (a partial application, or an over-application
// whose last stage's kind is not known here). May collect: the caller's HPointer locals are stale after it, as
// with `Scheduler::callClosureN`; the arguments of kind 0 are rooted for the call and need no rooting by the
// caller beyond their own lifetime. An embedded-constant `closure` gives 0 of kind 0.
inline KSlot callClosureK(HPointer closure, const KSlot* args, uint32_t n) {
    constexpr uint32_t kInline = 8;
    struct Layout {
        unsigned short num_params;
        unsigned char result_kind;
        unsigned char _pad;
        unsigned char kinds[kInline];
    };
    static_assert(offsetof(Layout, kinds) == offsetof(EvalParamLayout, kinds), "Layout matches EvalParamLayout");
    Layout inlineLayout{};
    int64_t inlineArgs[kInline];
    std::unique_ptr<unsigned char[]> heapLayout;
    std::unique_ptr<int64_t[]> heapArgs;
    EvalParamLayout* layout;
    int64_t* tmp;
    if (n <= kInline) {
        layout = reinterpret_cast<EvalParamLayout*>(&inlineLayout);
        tmp = inlineArgs;
    } else {
        heapLayout.reset(new unsigned char[sizeof(EvalParamLayout) + n]());
        heapArgs.reset(new int64_t[n]);
        layout = reinterpret_cast<EvalParamLayout*>(heapLayout.get());
        tmp = heapArgs.get();
    }
    layout->num_params = static_cast<unsigned short>(n);
    for (uint32_t i = 0; i < n; ++i) {
        layout->kinds[i] = args[i].kind;
        tmp[i] = static_cast<int64_t>(args[i].bits);
    }
    uint8_t want = 0;
    if (const Closure* c = static_cast<const Closure*>(alloc::resolveOrNull(closure))) {
        if (c->max_values - c->n_values == n) want = static_cast<uint8_t>(c->result_kind);
    }
    uint64_t slot = 0;
    uint64_t closureBits;
    std::memcpy(&closureBits, &closure, sizeof closureBits);
    eco_apply_closure_eval(HPtr::fromBits(closureBits), tmp, n, layout, &slot, want);
    if (want == 3) slot &= 0xFFFFFFFFull;
    return KSlot{slot, want};
}

// As `callClosureK`, boxing a primitive result, for a caller whose contract is an HPointer (the box is that
// caller's ABI).
inline HPointer callClosureBoxed(HPointer closure, const KSlot* args, uint32_t n) {
    KSlot r = callClosureK(closure, args, n);
    if (r.kind == 0) return unboxableOf(r).p;
    return alloc::boxElement(unboxableOf(r), r.kind);
}

}  // namespace Elm::Platform

#endif  // ECO_PLATFORM_CLOSURE_CALL_HPP
