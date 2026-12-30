//===- ClosureCall.hpp - Kind-aware closure calls from the runtime --------===//
//
// C++ code in the runtime calls Elm closures with values, such as messages and models, whose Elm type may be Int, Float
// or Char, and a program must not make a heap object just to hold one of those (`BoxPolicy.hpp`). This header lets such
// a value go into a call and come out of it as a plain number. `Scheduler::callClosure1` and its siblings take and
// return `HPointer`s only.
//
// A value here is a `KSlot`: a 64-bit word and its kind, which says how to read the word. Kind 0 is *boxed*: the word
// is an `HPointer`. The other kinds are *raw*: 1 is an Int, 2 a Float, as the bits of a double, and 3 a Char, as a code
// point. These are the slot kinds of heap objects.
//
// The kind also decides what a collection means for the slot. A boxed one is a reference like any other, stale after a
// GC point unless it is rooted. A raw one is only a number, and must never be given to a root guard or a root scanner,
// which would follow it as a reference. `KSlotRoot` roots a slot of either sort correctly.
//
// A closure has a kind for each of its parameters and one for its result. `callClosureK` passes arguments in the kinds
// they have and, when they exactly fill the closure, returns the result in the closure's own kind.
// `eco_apply_closure_eval` reads a boxed Int, Float or Char out of its object for a raw parameter, and boxes a raw
// argument for a boxed parameter. It does not convert between two raw kinds. By default boxing a raw value aborts the
// program, here and in the functions below that do it, so a raw argument must have its parameter's kind.
// `nextParamKind` and `appliedResultKind` say what a closure expects and returns, and `toKind` converts a value
// beforehand, though not from one raw kind to another.
//
// The header also serves closures whose code is written in C++. The function a closure runs, its *evaluator*,
// takes an array of argument words, and is called through a C function type chosen by the closure's result kind.
// `argSlot` reads an argument, and `kindedEvaluator` makes evaluators of the right type from one body that returns a
// `KSlot`. `composeTaggers` is built from these.
//
// These functions use the calling thread's heap and roots, so they are for the thread that runs Elm code.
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

/// An Elm value as C++ code holds it: a word, and the kind that says how to read it.
///
/// Nothing checks that the two agree. If a raw value is marked as boxed, the collector may follow the number as a
/// reference; if a boxed one is marked as raw, the collector does not see the reference.
struct KSlot {
    uint64_t bits;  ///< An `HPointer` word, or a raw value. A Char should have bits 32-63 zero.
    uint8_t kind;   ///< 0 boxed, 1 Int, 2 Float, 3 Char.
};

/// Returns `hp` as a slot of kind 0. It allocates nothing and roots nothing.
inline KSlot boxedSlot(HPointer hp) {
    KSlot s{0, 0};
    std::memcpy(&s.bits, &hp, sizeof s.bits);
    return s;
}

/// Returns the word of `s` as an `Unboxable`, which has no kind: the caller must read the member that `s.kind` names.
inline Unboxable unboxableOf(KSlot s) {
    Unboxable u;
    std::memcpy(&u, &s.bits, sizeof u);
    return u;
}

/// Applies `closure` to the `n` arguments in `args` and returns the result. May collect.
///
/// The result has the closure's own result kind if the arguments exactly fill the closure. Otherwise it has kind 0.
/// With too few arguments it is a new closure that holds them, and with `n` of 0, for a closure that has a parameter
/// left, it is `closure` itself. With too many, the rest are applied to the closure that the first call returns, and an
/// Int, Float or Char that comes out at the end is boxed, because its kind is not known here beforehand.
///
/// `closure` and the boxed arguments must be current when the call is made. The call roots its own copies where it
/// needs them. The caller's, `args` included, are not updated, so those it has not rooted are stale afterwards. `args`
/// may be null if `n` is 0. If `closure` is an embedded constant, which is no closure, nothing is called and the result
/// is the null word with kind 0.
inline KSlot callClosureK(HPointer closure, const KSlot* args, uint32_t n) {
    // The most arguments that `inlineLayout` and `inlineArgs` have room for.
    constexpr uint32_t kInline = 8;
    // An `EvalParamLayout` with room for its kinds, since a variable of that type has none.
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

/// Calls `closure` as `callClosureK` does and returns the result as an `HPointer`. May collect.
///
/// It is for a result whose type is not Int, Float or Char: one of those is boxed, which by default aborts.
inline HPointer callClosureBoxed(HPointer closure, const KSlot* args, uint32_t n) {
    KSlot r = callClosureK(closure, args, n);
    if (r.kind == 0) return unboxableOf(r).p;
    return alloc::boxElement(unboxableOf(r), r.kind);
}

/// Returns the kind of the parameter that the next argument of `closure` goes to.
///
/// `closure` must be a closure or an embedded constant; another heap object is not detected. The result is 0 for an
/// embedded constant, and for a closure with no parameter left.
inline uint8_t nextParamKind(HPointer closure) {
    const Closure* c = static_cast<const Closure*>(alloc::resolveOrNull(closure));
    if (!c || c->n_values >= c->max_values) return 0;
    ClosureKinds ks;
    snapshotClosureKinds(c, ks);
    return static_cast<uint8_t>(closureKindAt(ks, c->n_values));
}

/// Returns the kind of the result that `callClosureK` gives for `closure` and `n` arguments: the closure's own result
/// kind if they exactly fill it, and otherwise 0.
///
/// `closure` must be a closure or an embedded constant, for which the result is 0; another heap object is not detected.
inline uint8_t appliedResultKind(HPointer closure, uint32_t n) {
    const Closure* c = static_cast<const Closure*>(alloc::resolveOrNull(closure));
    if (!c || c->max_values - c->n_values != n) return 0;
    return static_cast<uint8_t>(c->result_kind & 0x3);
}

/// Returns `arg`, one entry of the array an evaluator is given, as a slot of kind `kind`.
///
/// `kind` must be the kind of that parameter in the closure, which is not checked. Of a Char only the low 32 bits are
/// kept.
inline KSlot argSlot(void* arg, uint8_t kind) {
    uint64_t bits = reinterpret_cast<uint64_t>(arg);
    if (kind == 3) bits &= 0xFFFFFFFFull;
    return KSlot{bits, kind};
}

/// A scope in which a `KSlot` is safe across a GC point: if it is boxed, a collection that moves what it refers to
/// rewrites its word. If it is raw, nothing is rooted.
///
/// The guard keeps the address of the slot, which must outlive it. The kind is looked at only on construction, so while
/// the guard exists a boxed slot must not be given a raw value, and a boxed value put in a raw slot is not rooted.
///
/// The destructor puts the thread's shadow stacks back as they were at construction, so guards must end in the reverse
/// of the order in which they began, on the same thread, as for `StackRootGuard`. A guard cannot be copied or moved.
class KSlotRoot {
public:
    /// Roots `slot` if its kind is 0.
    explicit KSlotRoot(KSlot& slot) : saved_(ecoRootMark()) {
        // root-bounded: at most one push, popped by the destructor
        if (slot.kind == 0) ecoRoot1Push(reinterpret_cast<HPointer*>(&slot.bits));
    }
    ~KSlotRoot() { ecoRootRelease(saved_); }
    KSlotRoot(const KSlotRoot&) = delete;
    KSlotRoot& operator=(const KSlotRoot&) = delete;

private:
    EcoRootMark saved_;  ///< The state of the shadow stacks to go back to.
};

/// The C type, `type`, that an evaluator must return if its closure has the result kind `RK`, 0 to 3.
///
/// A closure's evaluator is called through a function pointer with this return type, and nothing checks that the
/// function was declared with it. `void*` is an `HPointer` word.
template <uint8_t RK> struct KindReturn { using type = void*; };
/// An Int.
template <> struct KindReturn<1> { using type = int64_t; };
/// A Float.
template <> struct KindReturn<2> { using type = double; };
/// A Char, as its code point.
template <> struct KindReturn<3> { using type = uint32_t; };

/// Returns `r` as the C value that an evaluator of result kind `RK` returns.
///
/// `r` should already have the kind `RK`. If it does not, there is a mistake where it was made, and what happens
/// depends on the kinds. For an `RK` of 0 a raw value is boxed, which by default aborts and otherwise may collect. For
/// a raw `RK` a boxed value is read as the Int, Float or Char object it must then refer to, which is not checked, and a
/// raw value of another kind has its bits reinterpreted.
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

/// Returns `s` converted to `kind`, or `s` unchanged if it has that kind.
///
/// A boxed value wanted raw must refer to an Int, Float or Char object of that kind, which is not checked; the number
/// is read out of it. A raw value wanted boxed is boxed, which by default aborts and otherwise may collect. A raw value
/// wanted in another raw kind is returned unchanged, with the kind it had.
inline KSlot toKind(KSlot s, uint8_t kind) {
    if (s.kind == kind) return s;
    if (kind == 0) return boxedSlot(alloc::boxElement(unboxableOf(s), s.kind));
    if (s.kind != 0) return s;
    uint64_t bits = 0;
    const void* box = alloc::resolveOrNull(unboxableOf(s).p);
    std::memcpy(&bits, static_cast<const char*>(box) + sizeof(Header), sizeof bits);
    if (kind == 3) bits &= 0xFFFFFFFFull;
    return KSlot{bits, kind};
}

/// Runs `Body` on `args` and returns its result as an evaluator of result kind `RK` does.
///
/// Each instance is itself an evaluator, for a closure of that result kind. `Body` should return a slot of kind `RK`;
/// `returnInKind` says what happens to another.
template <KSlot (*Body)(void**), uint8_t RK>
typename KindReturn<RK>::type kindedEval(void** args) {
    return returnInKind<RK>(Body(args));
}

/// Returns an evaluator that runs `Body`, for a closure whose result kind is the low 2 bits of `rk`.
///
/// `Body` takes the closure's captured values followed by the arguments of the call, one word each, and should return a
/// slot of that kind. The closure must be allocated with the same result kind, as by `allocClosureK(..., rk)`, because
/// its caller picks from it the function type to call through. For kinds 1 to 3 that is not the type of the returned
/// pointer.
template <KSlot (*Body)(void**)>
inline EvalFunction kindedEvaluator(uint8_t rk) {
    switch (rk & 0x3) {
        case 1: return reinterpret_cast<EvalFunction>(&kindedEval<Body, 1>);
        case 2: return reinterpret_cast<EvalFunction>(&kindedEval<Body, 2>);
        case 3: return reinterpret_cast<EvalFunction>(&kindedEval<Body, 3>);
        default: return reinterpret_cast<EvalFunction>(&kindedEval<Body, 0>);
    }
}

/// Returns `f (g x)`, as the body of the closures that `composeTaggers` makes. May collect.
///
/// `args` holds `f`, `g` and `x`, with `x` in the kind of `g`'s next parameter.
inline KSlot composedTaggerBody(void** args) {
    HPointer f = unboxableOf(argSlot(args[0], 0)).p;
    HPointer g = unboxableOf(argSlot(args[1], 0)).p;
    const KSlot x = argSlot(args[2], nextParamKind(g));
    Elm::StackRootGuard guard(&f);  // calling `g` may collect
    const KSlot mid = callClosureK(g, &x, 1);
    return callClosureK(f, &mid, 1);
}

/// Returns a new closure `\x -> f (g x)`. A GC point.
///
/// `f` and `g` must be closures, and each is to be applied to one argument. It serves to map a command or
/// subscription: `g` is its *tagger*, the function that turns a result into a message, and `f` is the function to apply
/// to that message.
///
/// The closure's parameter has the kind of `g`'s, and its result the kind that `f` gives for one argument. An Int,
/// Float or Char therefore goes in and comes out raw where `g` and `f` have it raw. The value between them is passed on
/// in the kind `g` returns.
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
