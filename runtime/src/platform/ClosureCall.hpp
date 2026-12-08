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

// Returns the kind of the parameter `closure` takes next (the slot after its captured values): 1, 2 or 3 when an
// Int, Float or Char is passed there raw, 0 when boxed, and 0 for anything that is not a closure with a slot left.
inline uint8_t nextParamKind(HPointer closure) {
    const Closure* c = static_cast<const Closure*>(alloc::resolveOrNull(closure));
    if (!c || c->n_values >= c->max_values) return 0;
    ClosureKinds ks;
    snapshotClosureKinds(c, ks);
    return static_cast<uint8_t>(closureKindAt(ks, c->n_values));
}

// Returns the kind `callClosureK` gives the result of applying `closure` to `n` arguments: the closure's own result
// kind when they exactly fill it, else 0 (a partial or over-application returns boxed).
inline uint8_t appliedResultKind(HPointer closure, uint32_t n) {
    const Closure* c = static_cast<const Closure*>(alloc::resolveOrNull(closure));
    if (!c || c->max_values - c->n_values != n) return 0;
    return static_cast<uint8_t>(c->result_kind & 0x3);
}

// Returns the argument word `arg` of a runtime evaluator as a slot of kind `kind`: an encoded HPointer for kind 0,
// else the raw value (a Char's code point in the low 32 bits).
inline KSlot argSlot(void* arg, uint8_t kind) {
    uint64_t bits = reinterpret_cast<uint64_t>(arg);
    if (kind == 3) bits &= 0xFFFFFFFFull;
    return KSlot{bits, kind};
}

// Roots the HPointer `slot` holds across a GC point while it is of kind 0, and nothing otherwise: a raw Int, Float
// or Char is plain data (ClosureCall.hpp's header). `slot` must outlive the guard; a collection keeps its bits
// current.
class KSlotRoot {
public:
    explicit KSlotRoot(KSlot& slot) : saved_(ecoRootMark()) {
        // root-bounded: at most one push, popped by the destructor
        if (slot.kind == 0) ecoRoot1Push(reinterpret_cast<HPointer*>(&slot.bits));
    }
    ~KSlotRoot() { ecoRootRelease(saved_); }
    KSlotRoot(const KSlotRoot&) = delete;
    KSlotRoot& operator=(const KSlotRoot&) = delete;

private:
    EcoRootMark saved_;
};

// The C return type of a runtime evaluator whose closure has result kind `RK`: the generic apply calls an evaluator
// of result kind 1 as `int64_t (*)(void**)`, 2 as `double (*)(void**)`, 3 as `uint32_t (*)(void**)` and 0 as
// `void* (*)(void**)` (RuntimeExports.cpp), so an evaluator must be declared with the type its kind names.
template <uint8_t RK> struct KindReturn { using type = void*; };
template <> struct KindReturn<1> { using type = int64_t; };
template <> struct KindReturn<2> { using type = double; };
template <> struct KindReturn<3> { using type = uint32_t; };

// Returns `r` as an evaluator of result kind `RK` returns it. `r` should already be of kind `RK`; if it is not, it
// is converted (a raw value boxed for kind 0, a box read for a primitive kind), which is a defect upstream: a box
// made here is counted by the census and refused by the box assert (REP_BOX_002).
template <uint8_t RK>
inline typename KindReturn<RK>::type returnInKind(KSlot r) {
    if constexpr (RK == 0) {
        if (r.kind != 0) r = boxedSlot(alloc::boxElement(unboxableOf(r), r.kind));
        return reinterpret_cast<void*>(r.bits);
    } else {
        Unboxable u = unboxableOf(r);
        if (r.kind == 0) {
            const void* box = alloc::resolveOrNull(u.p);
            std::memcpy(&u, static_cast<const char*>(box) + sizeof(Header), sizeof u);
        }
        if constexpr (RK == 1) return u.i;
        else if constexpr (RK == 2) return u.f;
        else return static_cast<uint32_t>(u.c);
    }
}

// Returns `s` in kind `kind`: `s` itself when it is of that kind; for a primitive `kind`, the value a box of kind 0
// holds; for kind 0, a raw value boxed (a box the census counts and the box assert refuses, REP_BOX_002). For a
// boundary whose ABI is boxed and whose callee takes the value in its own kind.
inline KSlot toKind(KSlot s, uint8_t kind) {
    if (s.kind == kind) return s;
    if (kind == 0) return boxedSlot(alloc::boxElement(unboxableOf(s), s.kind));
    if (s.kind != 0) return s;  // two primitive kinds: passed through, as convertArgToSlotKind does
    uint64_t bits = 0;
    const void* box = alloc::resolveOrNull(unboxableOf(s).p);
    std::memcpy(&bits, static_cast<const char*>(box) + sizeof(Header), sizeof bits);
    if (kind == 3) bits &= 0xFFFFFFFFull;
    return KSlot{bits, kind};
}

// The runtime evaluator of result kind `RK` whose body is `Body`, which returns its result as a slot.
template <KSlot (*Body)(void**), uint8_t RK>
typename KindReturn<RK>::type kindedEval(void** args) {
    return returnInKind<RK>(Body(args));
}

// Returns the evaluator of result kind `rk` (0 to 3) for `Body`, for `allocClosureK(..., rk)`.
template <KSlot (*Body)(void**)>
inline EvalFunction kindedEvaluator(uint8_t rk) {
    switch (rk & 0x3) {
        case 1: return reinterpret_cast<EvalFunction>(&kindedEval<Body, 1>);
        case 2: return reinterpret_cast<EvalFunction>(&kindedEval<Body, 2>);
        case 3: return reinterpret_cast<EvalFunction>(&kindedEval<Body, 3>);
        default: return reinterpret_cast<EvalFunction>(&kindedEval<Body, 0>);
    }
}

// The body of the closure `composeTaggers` builds: `f (g x)`, with `f` and `g` captured in `args[0]` and `args[1]`
// and `x` in `args[2]`, in `g`'s parameter kind. Each call passes and returns its value in its own kind.
inline KSlot composedTaggerBody(void** args) {
    HPointer f = unboxableOf(argSlot(args[0], 0)).p;
    HPointer g = unboxableOf(argSlot(args[1], 0)).p;
    const KSlot x = argSlot(args[2], nextParamKind(g));
    Elm::StackRootGuard guard(&f);  // calling `g` may collect
    const KSlot mid = callClosureK(g, &x, 1);
    return callClosureK(f, &mid, 1);
}

// Returns the closure `\x -> f (g x)`, as a manager's `cmdMap` or `subMap` composes a new tagger `f` over the old
// one `g` (plans/primitive-boxing-zero.md §3.4). Its parameter has `g`'s parameter kind and its result `f`'s result
// kind, so an Int, Float or Char message or payload crosses it raw, the intermediate one included. A GC point.
inline HPointer composeTaggers(HPointer f, HPointer g) {
    const uint8_t rk = appliedResultKind(f, 1);
    const uint8_t pk = nextParamKind(g);
    Elm::StackRootGuard guard(&f, &g);
    HPointer cl = alloc::allocClosureK(kindedEvaluator<&composedTaggerBody>(rk), 3, rk);
    // Nothing allocates between resolving `cl` and the last write, so `p` stays valid.
    void* p = Allocator::resolveFast(cl);
    alloc::closureCapture(p, alloc::boxed(f), PK_Boxed);
    alloc::closureCapture(p, alloc::boxed(g), PK_Boxed);
    alloc::setClosureParamKind(p, 2, pk);
    return cl;
}

}  // namespace Elm::Platform

#endif  // ECO_PLATFORM_CLOSURE_CALL_HPP
