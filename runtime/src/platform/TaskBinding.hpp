//===- TaskBinding.hpp - Generic Task_Binding helper -----------------------===//
//
// A kernel function that returns an Elm Task must not do its IO when it is
// called, only when the Task is run, because a Task is a value that may be
// built once and run many times, or never (invariant KERNEL_TASK_IO_001). This
// header lets a kernel meet that rule by writing its IO as a body function and
// wrapping it in a Binding Task (a Task whose step is a callback closure),
// which the scheduler calls each time it steps the Task.
//
// A body comes in one of two shapes. A synchronous body (`BindingBody`) does
// its work when called and returns the Task to continue with; `makeBinding`
// wraps it. An async-park body (`AsyncBindingBody`) starts work that finishes
// later, keeps the resume closure so the result can be delivered then, and
// returns at once; `makeAsyncBinding` wraps it.
//
// A C++ exception that escapes a body ends the process through `reportFatal`
// (Fatal.hpp) with the exception's message, instead of unwinding through the
// scheduler, which catches nothing. A body that can fail recoverably returns a
// failed Task instead, in its own error shape.
//
// Every body receives one captured payload, an HPointer the kernel builds before
// wrapping: a single value, a tuple or record of several (built with the
// HeapHelpers `tuple2`, `tuple3` or `record`), or `unit()` when there is
// nothing to capture. The body unpacks it with `Allocator::instance().resolve`.
// A payload that is one Int, Float or Char is captured raw instead, with
// `makeBindingRaw` and `makeAsyncBindingRaw` (end of this file), never boxed.
//
//   static HPointer myBody(HPointer captured) {
//       ... do IO ...
//       return Scheduler::instance().taskSucceed(...);
//   }
//
//   HPtr Some_Kernel_Function(HPtr arg) {
//       HPointer argHP = decode(arg.toBits());
//       return HPtr::fromBits(encode(
//           Elm::Platform::makeBinding<myBody>(argHP)));
//   }
//
//===----------------------------------------------------------------------===//

#ifndef ELM_PLATFORM_TASK_BINDING_HPP
#define ELM_PLATFORM_TASK_BINDING_HPP

#include "allocator/Allocator.hpp"
#include "allocator/Heap.hpp"
#include "allocator/HeapHelpers.hpp"
#include "platform/Fatal.hpp"
#include "platform/Scheduler.hpp"

#include <cstring>

namespace Elm::Platform {

// A synchronous body: does the work for `captured` and returns the Task to
// continue with, normally one built by `Scheduler::taskSucceed` or `taskFail`.
// It may allocate, but the trampoline roots only its own copy of `captured`:
// the body's parameter is an unrooted copy that a moving GC will not update.
// A body that allocates must root `captured` (and, for an async body,
// `resume`) itself, or unpack them before its first allocation.
using BindingBody      = HPointer (*)(HPointer captured);
// An async-park body: like `BindingBody`, but it is also given the resume
// closure, and returns the binding's kill handle (see `makeAsyncBinding`).
using AsyncBindingBody = HPointer (*)(HPointer captured, HPointer resume);

namespace detail {

// Returns the 64 bits of `h` as an integer, unchanged.
inline uint64_t encodeBits(HPointer h) {
    union { HPointer hp; uint64_t val; } u;
    u.hp = h;
    return u.val;
}

// Returns the HPointer whose 64 bits are `v`; the inverse of `encodeBits`.
inline HPointer decodeBits(uint64_t v) {
    union { HPointer hp; uint64_t val; } u;
    u.val = v;
    return u.hp;
}

// The closure evaluator for a binding made by `makeBinding<Body>`. One is
// instantiated per `Body`.
//
// `rawArgs[0]` is the captured payload and `rawArgs[1]` the resume closure the
// scheduler supplies. Calls `Body(captured)`, passes the Task it returns to the
// resume closure with `Scheduler::callClosure1`, and returns `unit()` as the
// kill handle, encoded as a pointer. Cancelling in-flight work is not
// modelled. An exception escaping the body is reported with
// `reportFatalCurrentException`, which aborts.
template <BindingBody Body>
inline void* bindingTrampoline(void* rawArgs[]) {
    uint64_t capturedEnc = reinterpret_cast<uint64_t>(rawArgs[0]);
    uint64_t resumeEnc   = reinterpret_cast<uint64_t>(rawArgs[1]);
    HPointer captured = decodeBits(capturedEnc);
    HPointer resume   = decodeBits(resumeEnc);

    HPointer task = alloc::unit();
    {
        // Rooted before `Body` runs, since it and the resume call may allocate
        // and move all three.
        Elm::StackRootGuard guard(&captured, &resume, &task);
        try {
            task = Body(captured);
        } catch (...) {
            reportFatalCurrentException();
        }
        Scheduler::callClosure1(resume, task);
    }

    return reinterpret_cast<void*>(encodeBits(alloc::unit()));
}

// The closure evaluator for a binding made by `makeAsyncBinding<Body>`. One is
// instantiated per `Body`.
//
// Calls `Body(captured, resume)` with the two arguments as in
// `bindingTrampoline`, and returns what the body returns, encoded as a
// pointer, as the kill handle. It never calls the resume closure itself. An
// exception escaping the body is reported as in `bindingTrampoline`.
//
// When `Scheduler::holdCensusEnabled()`, it checks that the body either
// enqueued something or acquired a hold (holds are defined in Liveness.hpp),
// by comparing `enqueueSerial` and `acquireSerial` before and after. A body
// that did neither is reported to `Scheduler::noteHoldlessPark` under this
// function's name. In builds without the census, no check is made.
template <AsyncBindingBody Body>
inline void* asyncBindingTrampoline(void* rawArgs[]) {
    uint64_t capturedEnc = reinterpret_cast<uint64_t>(rawArgs[0]);
    uint64_t resumeEnc   = reinterpret_cast<uint64_t>(rawArgs[1]);
    HPointer captured = decodeBits(capturedEnc);
    HPointer resume   = decodeBits(resumeEnc);

    HPointer killHandle = alloc::unit();
    auto& sched = Scheduler::instance();
    const bool check = sched.holdCensusEnabled();
    const u64 acq0 = check ? sched.acquireSerial() : 0;
    const u64 enq0 = check ? sched.enqueueSerial() : 0;
    {
        Elm::StackRootGuard guard(&captured, &resume, &killHandle);
        try {
            killHandle = Body(captured, resume);
        } catch (...) {
            reportFatalCurrentException();
        }
    }
    if (check && sched.acquireSerial() == acq0 && sched.enqueueSerial() == enq0) {
        sched.noteHoldlessPark(__PRETTY_FUNCTION__);
    }
    return reinterpret_cast<void*>(encodeBits(killHandle));
}

} // namespace detail

// Returns a new Binding Task that, each time the scheduler steps it, calls
// `Body(captured)` and continues with the Task the body returns.
//
// `captured` is stored boxed in the binding's closure and stays reachable for
// as long as the Task does. Making the Task does no IO. Allocates.
template <BindingBody Body>
inline HPointer makeBinding(HPointer captured) {
    Elm::StackRootGuard capRoot(&captured);

    // Two slots: the payload, captured here, and the resume closure, which the
    // scheduler supplies when it steps the binding.
    HPointer cb = alloc::allocClosureK(
        reinterpret_cast<EvalFunction>(&detail::bindingTrampoline<Body>),
        /*max_values=*/2, PK_Boxed);

    alloc::closureCapture(Allocator::resolveFast(cb), alloc::boxed(captured), /*is_boxed=*/true);

    return Scheduler::instance().taskBinding(cb);
}

// Returns a new Binding Task that, each time the scheduler steps it, calls
// `Body(captured, resume)` with the resume closure of that run.
//
// The body must, before returning, either resume synchronously (call
// `resume`, which enqueues the process) or keep `resume` under a hold:
// `Scheduler::parkResume`, or `Scheduler::registerPendingResume` plus a hold
// the kernel owns. Otherwise nothing keeps the event loop running until the
// result arrives, so the Task can be dropped silently; only census builds
// report it (see `asyncBindingTrampoline`). The body's return value becomes
// the kill handle; `unit()` when there is nothing to cancel.
//
// `captured` is stored as in `makeBinding`. Allocates.
template <AsyncBindingBody Body>
inline HPointer makeAsyncBinding(HPointer captured) {
    Elm::StackRootGuard capRoot(&captured);

    HPointer cb = alloc::allocClosureK(
        reinterpret_cast<EvalFunction>(&detail::asyncBindingTrampoline<Body>),
        /*max_values=*/2, PK_Boxed);

    alloc::closureCapture(Allocator::resolveFast(cb), alloc::boxed(captured), /*is_boxed=*/true);

    return Scheduler::instance().taskBinding(cb);
}

// ---------------------------------------------------------------------------
// Raw bindings (plans/primitive-boxing-elimination.md step 6c)
// ---------------------------------------------------------------------------
//
// A kernel whose payload is one Int, Float or Char (an id, a code, a delay) captures it raw, in its own slot kind,
// instead of boxing it into an `ElmInt` only to read it back in the body (REP_BOX_001, KERNEL_TASK_IO_002). The
// body is given the payload's 64 bits: `static_cast<int64_t>(bits)` for an Int, the bits of a double for a Float,
// a code point in the low 32 bits for a Char. The payload is not a pointer, so nothing roots it.

// A synchronous raw body: as `BindingBody`, given the payload's bits.
using RawBindingBody = HPointer (*)(uint64_t bits);
// An async-park raw body: as `AsyncBindingBody`, given the payload's bits.
using RawAsyncBindingBody = HPointer (*)(uint64_t bits, HPointer resume);

namespace detail {

// The evaluator of a binding made by `makeBindingRaw<Body>`: `rawArgs[0]` is the raw payload (captured in a
// primitive slot, so delivered as its bits) and `rawArgs[1]` the resume closure. Otherwise as
// `bindingTrampoline`; only the resume closure and the Task are rooted.
template <RawBindingBody Body>
inline void* rawBindingTrampoline(void* rawArgs[]) {
    const uint64_t bits = reinterpret_cast<uint64_t>(rawArgs[0]);
    HPointer resume = decodeBits(reinterpret_cast<uint64_t>(rawArgs[1]));
    HPointer task = alloc::unit();
    {
        Elm::StackRootGuard guard(&resume, &task);
        try {
            task = Body(bits);
        } catch (...) {
            reportFatalCurrentException();
        }
        Scheduler::callClosure1(resume, task);
    }
    return reinterpret_cast<void*>(encodeBits(alloc::unit()));
}

// The evaluator of a binding made by `makeAsyncBindingRaw<Body>`, as `asyncBindingTrampoline` for a raw payload.
template <RawAsyncBindingBody Body>
inline void* rawAsyncBindingTrampoline(void* rawArgs[]) {
    const uint64_t bits = reinterpret_cast<uint64_t>(rawArgs[0]);
    HPointer resume = decodeBits(reinterpret_cast<uint64_t>(rawArgs[1]));
    HPointer killHandle = alloc::unit();
    auto& sched = Scheduler::instance();
    const bool check = sched.holdCensusEnabled();
    const u64 acq0 = check ? sched.acquireSerial() : 0;
    const u64 enq0 = check ? sched.enqueueSerial() : 0;
    {
        Elm::StackRootGuard guard(&resume, &killHandle);
        try {
            killHandle = Body(bits, resume);
        } catch (...) {
            reportFatalCurrentException();
        }
    }
    if (check && sched.acquireSerial() == acq0 && sched.enqueueSerial() == enq0) {
        sched.noteHoldlessPark(__PRETTY_FUNCTION__);
    }
    return reinterpret_cast<void*>(encodeBits(killHandle));
}

// Returns a binding closure for `trampoline` with the raw payload `bits` captured in slot kind `kind` (PK_Int,
// PK_Float or PK_Char). Nothing allocates between the closure and the capture.
inline HPointer rawBindingClosure(EvalFunction trampoline, uint64_t bits, ParamKind kind) {
    HPointer cb = alloc::allocClosureK(trampoline, /*max_values=*/2, PK_Boxed);
    Unboxable u;
    std::memcpy(&u, &bits, sizeof u);
    alloc::closureCapture(Allocator::resolveFast(cb), u, kind);
    return cb;
}

} // namespace detail

// Returns a new Binding Task that, each time the scheduler steps it, calls `Body(bits)` and continues with the
// Task the body returns, as `makeBinding` does for a boxed payload. `kind` is the payload's slot kind (PK_Int,
// PK_Float or PK_Char). Making the Task does no IO. Allocates.
template <RawBindingBody Body>
inline HPointer makeBindingRaw(uint64_t bits, ParamKind kind) {
    HPointer cb = detail::rawBindingClosure(
        reinterpret_cast<EvalFunction>(&detail::rawBindingTrampoline<Body>), bits, kind);
    return Scheduler::instance().taskBinding(cb);
}

// As `makeAsyncBinding`, for a raw payload: each run calls `Body(bits, resume)`, under the same contract.
template <RawAsyncBindingBody Body>
inline HPointer makeAsyncBindingRaw(uint64_t bits, ParamKind kind) {
    HPointer cb = detail::rawBindingClosure(
        reinterpret_cast<EvalFunction>(&detail::rawAsyncBindingTrampoline<Body>), bits, kind);
    return Scheduler::instance().taskBinding(cb);
}

} // namespace Elm::Platform

#endif // ELM_PLATFORM_TASK_BINDING_HPP
