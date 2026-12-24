// A kernel such as `Array.map` calls one Elm closure once for every element. `eco_apply_closure_eval`, the general way
// to call a closure from C++, inspects the closure again at each call. `DirectCall` does most of that once, and then
// makes each call with less work.
//
// A closure is a compiled function, its evaluator, together with the arguments it has captured so far. The evaluator
// runs when the captures and the new arguments together make up all the arguments it takes. Each argument, and the
// result, has a *slot kind*: 0 for an `HPointer` word, 1 for a raw Int, 2 for a raw Float and 3 for a raw Char. The
// evaluator, the number of captures and the slot kinds stay the same however often the closure is called and wherever
// the collector moves it, so they need be read only once. The captured words are read again at each call, because a
// collection may change them.
//
// `DirectCall` handles only a closure that the new arguments exactly complete, and that does not take too many. `ok`
// says whether it can be used. A kernel must also have a path through `eco_apply_closure_eval`, for when it cannot.
//
// The general function takes each argument in the kind its caller names, and can unbox one that the closure takes raw.
// `DirectCall::call` converts nothing: it takes and returns words in the closure's own kinds, which `argKind` and
// `resultKind` report. So when a closure takes the accumulator of a fold in the same raw kind as it returns it, a
// kernel can carry it from one call to the next without making a heap object for it.
//
// A call goes one of two ways. A descriptor of an evaluator (`EvaluatorDesc`) may have a direct entry for the number of
// new arguments, in its `sat` table. That entry takes the new arguments as ordinary parameters and loads the captures
// itself. `DirectCall` uses that entry when there is one, there are one to three new arguments, and none of them is a
// Float. Otherwise the captures and the new arguments are copied into an array, which the generic entry reads.

#ifndef ECO_DIRECT_CALL_HPP
#define ECO_DIRECT_CALL_HPP

#include "ExportHelpers.hpp"
#include "allocator/Allocator.hpp"
#include "allocator/Heap.hpp"
#include "allocator/HeapHelpers.hpp"
#include "allocator/RootSet.hpp"
#include "allocator/RuntimeExports.h"
#include "platform/TestHooks.hpp"
#include <cstdint>
#include <cstring>

namespace Elm {

/// A closure made ready to be called many times with the same number of arguments.
///
/// It does not own the closure. It keeps the address of the caller's `HPointer` to it, and reads the closure through
/// that at every call, so a collection may move the closure between calls.
///
/// It is also a scope on the calling thread's two shadow stacks of roots. When `ok()` is true, the destructor puts both
/// back as they were at construction, which pops any root pushed since. So a root that must outlive the `DirectCall` is
/// pushed before it, and one pushed after it is popped before it ends. It must be destroyed on the thread that made it.
/// It can be neither copied nor moved.
class DirectCall {
public:
    /// The most arguments, captured and new together, that the closure's evaluator may take for `ok` to be true.
    static constexpr uint32_t kMaxSlots = 16;

    /// Prepares to call the closure `*closure` with `nargs` new arguments at a time.
    ///
    /// `closure` must not be null, and `*closure` must refer to a closure, not to an embedded constant. The variable
    /// must outlive this object, and must be a root whenever a collection may run while this object is in use.
    ///
    /// `ok` is false afterwards if `nargs` is not exactly the number of arguments the closure still lacks, or if its
    /// evaluator takes more than `kMaxSlots` in all. It is always false in an `ECO_HEAP_VALIDATE` build, so that every
    /// call goes through `eco_apply_closure_eval`, which has checks for stale arguments in such a build. This never
    /// collects.
    DirectCall(const HPointer* closure, uint32_t nargs) : closure_(closure), nargs_(nargs) {
#if ECO_HEAP_VALIDATE
        return;
#endif
#if ECO_TEST_HOOKS
        if (testDisabled) return;
#endif
        const Closure* c = static_cast<const Closure*>(Allocator::resolveFast(*closure));
        if (!c) return;
        const uint32_t maxv = c->max_values;
        nvals_ = c->n_values;
        if (maxv > kMaxSlots || maxv < nvals_ || maxv - nvals_ != nargs) return;
        uint64_t mask = 0;
        const uint64_t empty = Kernel::Export::encode(alloc::listNil());
        for (uint32_t i = 0; i < maxv; ++i) {
            kinds_[i] = static_cast<uint8_t>(closureSlotKind(c, i));
            if (kinds_[i] == 0) mask |= uint64_t{1} << i;
            // The array is a root before the first call fills it, so a boxed slot needs a word that a collection
            // can read. It skips an embedded constant.
            args_[i] = (i < nvals_) ? static_cast<uint64_t>(c->values[i].i) : (kinds_[i] == 0 ? empty : 0);
        }
        K_ = static_cast<uint8_t>(c->result_kind);
        eval_ = reinterpret_cast<void*>(c->evaluator->generic);
        // Only an evaluator of at most `SAT_MAX_ARITY` arguments has a `sat` table. `satCall` passes one to three
        // arguments, all as integers, and a Float parameter would be expected in a floating-point register. The entry
        // may be null.
        if (maxv <= SAT_MAX_ARITY && nargs >= 1 && nargs <= 3 && c->evaluator->stage_arity == maxv) {
            bool intRegs = true;
            for (uint32_t i = nvals_; i < maxv; ++i) intRegs = intRegs && kinds_[i] != 2;
            if (intRegs) sat_ = c->evaluator->sat[nargs];
        }
        maxv_ = maxv;
        mark_ = ecoRootMark();
        if (mask) eco_gc_push_stack_range(args_, maxv, mask);
        ok_ = true;
    }

#if ECO_TEST_HOOKS
    /// Whether every `DirectCall` made from now on has `ok()` false. A test sets it to exercise a kernel's path
    /// through `eco_apply_closure_eval`. Access to it is not synchronised.
    static inline bool testDisabled = false;
#endif

    DirectCall(const DirectCall&) = delete;
    DirectCall& operator=(const DirectCall&) = delete;

    ~DirectCall() {
        if (ok_) ecoRootRelease(mark_);
    }

    /// Returns whether the closure can be called through this object. If not, `argKind`, `resultKind` and `call` must
    /// not be used.
    bool ok() const { return ok_; }

    /// Returns the slot kind in which `call` takes new argument `i`, counting from 0. `i` must be less than the
    /// `nargs` given at construction.
    uint32_t argKind(uint32_t i) const { return kinds_[nvals_ + i]; }

    /// Returns the slot kind of the word that `call` returns.
    uint32_t resultKind() const { return K_; }

    /// Calls the closure with the new arguments in `args`, and returns its result as a word of kind `resultKind()`.
    ///
    /// `args` must hold as many words as the `nargs` given at construction, each of the kind `argKind` gives for it:
    /// the bits of an `HPointer`, of an `int64_t` or of a `double`, or a code point. The result has the same form. No
    /// kind is checked or converted.
    ///
    /// The closure may allocate, so this may collect. The arguments are kept alive for the closure's own use, but this
    /// does not root `args` itself, so an `HPointer` in it may be stale afterwards. The result is not rooted.
    uint64_t call(const uint64_t* args) {
        const Closure* c = static_cast<const Closure*>(Allocator::resolveFast(*closure_));
        if (sat_) return callSat(c, args);
        for (uint32_t i = 0; i < nvals_; ++i) args_[i] = static_cast<uint64_t>(c->values[i].i);
        for (uint32_t i = 0; i < nargs_; ++i) args_[nvals_ + i] = args[i];
        void** argv = reinterpret_cast<void**>(args_);
        switch (K_) {
            case 0: {
                using FnT = void* (*)(void**);
                return reinterpret_cast<uint64_t>(reinterpret_cast<FnT>(eval_)(argv));
            }
            case 1: {
                using FnT = int64_t (*)(void**);
                return static_cast<uint64_t>(reinterpret_cast<FnT>(eval_)(argv));
            }
            case 2: {
                using FnT = double (*)(void**);
                double r = reinterpret_cast<FnT>(eval_)(argv);
                uint64_t bits;
                std::memcpy(&bits, &r, sizeof(bits));
                return bits;
            }
            default: {
                using FnT = uint32_t (*)(void**);
                return static_cast<uint64_t>(reinterpret_cast<FnT>(eval_)(argv));
            }
        }
    }

    /// Returns the raw value, as a word of kind `kind`, of the heap object that `word` refers to, or `word` itself if
    /// `kind` is 0.
    ///
    /// For any other `kind`, `word` must be the current word of an object holding one Int, Float or Char, as `kind`
    /// says. The object's type is not checked. Never collects.
    static uint64_t unbox(uint64_t word, uint32_t kind) {
        if (kind == 0) return word;
        const char* base = static_cast<const char*>(Kernel::Export::toPtr(word)) + sizeof(Header);
        switch (kind) {
            case 1: { int64_t v; std::memcpy(&v, base, sizeof(v)); return static_cast<uint64_t>(v); }
            case 2: { uint64_t v; std::memcpy(&v, base, sizeof(v)); return v; }
            default: { uint32_t v; std::memcpy(&v, base, sizeof(v)); return v; }
        }
    }

    /// Returns the word of a new heap object holding the raw value `raw` of kind `kind`, or `raw` itself if `kind` is
    /// 0.
    ///
    /// Making the object may collect, and the word returned is not rooted. It also aborts the process unless such
    /// objects are allowed, which they are not in an ordinary program (`BoxPolicy.hpp`).
    static uint64_t box(uint64_t raw, uint32_t kind) {
        switch (kind) {
            case 0: return raw;
            case 1: return eco_alloc_int(static_cast<int64_t>(raw)).toBits();
            case 2: { double f; std::memcpy(&f, &raw, sizeof(f)); return eco_alloc_float(f).toBits(); }
            default: return eco_alloc_char(static_cast<uint32_t>(raw)).toBits();
        }
    }

private:
    /// Calls the direct entry `sat_` of the closure at `c` with the new arguments `a`, and returns the result as `call`
    /// does. `sat_` must not be null.
    uint64_t callSat(const Closure* c, const uint64_t* a) {
        void* cp = const_cast<Closure*>(c);
        switch (K_) {
            case 0: return reinterpret_cast<uint64_t>(satCall<void*>(cp, a));
            case 1: return static_cast<uint64_t>(satCall<int64_t>(cp, a));
            case 2: {
                double r = satCall<double>(cp, a);
                uint64_t bits;
                std::memcpy(&bits, &r, sizeof(bits));
                return bits;
            }
            default: return static_cast<uint64_t>(satCall<uint32_t>(cp, a));
        }
    }

    /// Calls `sat_` with the closure address `cp` and the `nargs_` words at `a`, and returns what it returns.
    ///
    /// `R` must be the C++ type in which the entry returns its result kind: `void*`, `int64_t`, `double` or `uint32_t`
    /// for kinds 0 to 3. `nargs_` must be 1, 2 or 3.
    template <class R>
    R satCall(void* cp, const uint64_t* a) {
        switch (nargs_) {
            case 1: return reinterpret_cast<R (*)(void*, uint64_t)>(sat_)(cp, a[0]);
            case 2: return reinterpret_cast<R (*)(void*, uint64_t, uint64_t)>(sat_)(cp, a[0], a[1]);
            default: return reinterpret_cast<R (*)(void*, uint64_t, uint64_t, uint64_t)>(sat_)(cp, a[0], a[1], a[2]);
        }
    }

    const HPointer* closure_;     ///< The caller's rooted variable, which must outlive this object.
    void* sat_ = nullptr;         ///< The direct entry for `nargs_` arguments, or null to use `eval_`.
    uint32_t nargs_;              ///< The number of new arguments in each call.
    uint32_t nvals_ = 0;          ///< The number of captured arguments.
    uint32_t maxv_ = 0;           ///< `nvals_ + nargs_` when `ok_`. Nothing reads it.
    uint8_t K_ = 0;               ///< The slot kind of the result.
    bool ok_ = false;
    void* eval_ = nullptr;        ///< The generic entry, whose real return type depends on `K_`. Null unless `ok_`.
    EcoRootMark mark_{};          ///< The shadow stacks before this object pushed its root range. Set only when `ok_`.
    uint8_t kinds_[kMaxSlots] = {};  ///< The slot kind of each argument, captured ones first.
    /// The array the generic entry reads, captured arguments first. While `ok_`, its slots of kind 0 are roots. Its
    /// words are written only when `ok_`.
    uint64_t args_[kMaxSlots];
};

} // namespace Elm

#endif
