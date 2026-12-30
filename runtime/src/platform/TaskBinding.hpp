//===- TaskBinding.hpp - Tasks that run a C++ function --------------------===//
//
// A Task is a value: it may be made once and run many times, or never. A kernel function that returns one must
// therefore put off its IO until the Task runs, and do it again on each run. This header lets it do so. The kernel
// writes the work as a *body*, a C++ function, and wraps it in a Binding Task, a Task that calls a closure each time
// a process reaches it.
//
// A process that reaches a Binding Task is parked, and goes on when a *resume closure*, made for that run, is called
// with the Task to continue with. The two shapes of body differ in who calls it:
//
// - A synchronous body does its work when called and returns the Task to continue with, and the code here resumes the
//   process with it. `makeBinding` wraps one. No other Elm process is stepped meanwhile, unless the body itself
//   drains the scheduler.
// - An asynchronous body is given the resume closure. It starts work that finishes later, arranges for the closure to
//   be called then, and returns at once. `makeAsyncBinding` wraps one.
//
// Either shape receives one captured payload, which the kernel builds before wrapping: a single value, a tuple or
// record of several (`tuple2`, `tuple3` and `record` in HeapHelpers.hpp), or `unit()` when there is nothing to capture.
// A payload that is just one Int, Float or Char, such as an id or a delay, is captured *raw*, as its bits, by
// `makeBindingRaw` and `makeAsyncBindingRaw`, because making a boxed one normally aborts the program.
//
// Bodies run on the eco thread, the one that runs Elm code. A C++ exception that escapes a body does not fail the Task:
// it ends the program through `reportFatalCurrentException` (Fatal.hpp), which reports it on stderr. A body whose work
// can fail recoverably returns, or resumes with, a failed Task instead.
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

/// A synchronous body: does the work for `captured` and returns the Task to continue with, normally one built by
/// `Scheduler::taskSucceed` or `Scheduler::taskFail`.
///
/// It is called on the eco thread, once for each run of the binding, and may allocate. `captured` is a copy that
/// nothing roots, so a body must root it, or finish reading what it refers to, before its first allocation. The
/// returned Task need not be rooted.
using BindingBody      = HPointer (*)(HPointer captured);
/// An asynchronous body: starts the work for `captured` and returns the kill handle of this run, having arranged for
/// `resume` to be called. `makeAsyncBinding` states what it must do with `resume` and what a kill handle is.
///
/// It is called as a `BindingBody` is, and neither `captured` nor `resume` is rooted for it.
using AsyncBindingBody = HPointer (*)(HPointer captured, HPointer resume);

namespace detail {

/// Returns the 64 bits of `h` as an integer, unchanged.
inline uint64_t encodeBits(HPointer h) {
    union { HPointer hp; uint64_t val; } u;
    u.hp = h;
    return u.val;
}

/// Returns the `HPointer` whose 64 bits are `v`; the inverse of `encodeBits`.
inline HPointer decodeBits(uint64_t v) {
    union { HPointer hp; uint64_t val; } u;
    u.val = v;
    return u.hp;
}

/// Runs `Body` for one run of a binding made by `makeBinding<Body>`, and resumes the process with the Task it returns.
///
/// This is the evaluator of the binding's closure. `rawArgs[0]` is the captured payload and `rawArgs[1]` the resume
/// closure, both `HPointer` words. The result is the word of `unit()`: a synchronous binding has no kill handle. An
/// exception that escapes `Body` ends the program.
template <BindingBody Body>
inline void* bindingTrampoline(void* rawArgs[]) {
    uint64_t capturedEnc = reinterpret_cast<uint64_t>(rawArgs[0]);
    uint64_t resumeEnc   = reinterpret_cast<uint64_t>(rawArgs[1]);
    HPointer captured = decodeBits(capturedEnc);
    HPointer resume   = decodeBits(resumeEnc);

    HPointer task = alloc::unit();
    {
        // `Body` and the resume call may each collect, so all three are rooted before either.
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

/// Runs `Body` for one run of a binding made by `makeAsyncBinding<Body>`, and returns the word of the kill handle it
/// returns.
///
/// This is the evaluator of the binding's closure, with `rawArgs` as in `bindingTrampoline`. It never calls the resume
/// closure itself. An exception that escapes `Body` ends the program.
///
/// In builds that keep the hold census (`Scheduler::holdCensusEnabled`), it reports a body that neither enqueued a
/// process nor acquired a hold to `Scheduler::noteHoldlessPark`, under this function's name. The check is only a hint.
/// Any enqueue or acquisition while the body runs satisfies it, whether or not it concerns `resume`, and a body that
/// parks without a hold on purpose can be reported too.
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

/// Returns a new Binding Task that, on each run, calls `Body(captured)` and continues with the Task the body returns.
///
/// `Body` is not called here, so making the Task does none of its IO. The Task keeps `captured` reachable for as long
/// as the Task itself is. A GC point: a caller that uses `captured` afterwards must root it.
template <BindingBody Body>
inline HPointer makeBinding(HPointer captured) {
    Elm::StackRootGuard capRoot(&captured);

    // Two arguments: the payload, captured here, and the resume closure, which the scheduler supplies on each run.
    HPointer cb = alloc::allocClosureK(
        reinterpret_cast<EvalFunction>(&detail::bindingTrampoline<Body>),
        /*max_values=*/2, PK_Boxed);

    alloc::closureCapture(Allocator::resolveFast(cb), alloc::boxed(captured), /*is_boxed=*/true);

    return Scheduler::instance().taskBinding(cb);
}

/// Returns a new Binding Task that, on each run, calls `Body(captured, resume)`, where `resume` is the resume closure
/// of that run. The process goes on when `resume` is called with the Task to continue with. A message sent to the
/// process while it is parked can start another run, with a `resume` of its own.
///
/// Before it returns, the body must either call `resume` itself, with `Scheduler::callClosure1`, or keep it, with
/// `Scheduler::parkResume` or `Scheduler::registerPendingResume`. A `resume` that is neither called nor kept is lost,
/// and this run then never resumes the process. Another thread that finishes the work is given the token these return,
/// never `resume`, which is a heap reference.
///
/// Keeping `resume` does not by itself stop the program from ending before the result arrives. A live hold keeps the
/// event loop from returning for want of work. `parkResume` acquires one; `registerPendingResume` does not, so a body
/// that uses it relies on another hold if the wait is to keep the program running.
///
/// Builds with the hold census (`Scheduler::holdCensusEnabled`) report a body that neither enqueued a process nor
/// acquired a hold to `Scheduler::noteHoldlessPark`. The report is only a hint: such a body can be correct, and a
/// faulty one can go unreported.
///
/// The body returns the run's kill handle: a closure that is called with unit if the process is killed while it is
/// parked on this run, to cancel the work, or `unit()` when there is nothing to cancel. The handle is dropped if the
/// body has already resumed the process.
///
/// `Body` is not called here, and `captured` is kept as by `makeBinding`. A GC point.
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
// Raw bindings
// ---------------------------------------------------------------------------
//
// The payload of these is one Int, Float or Char, held as its bits in a slot of its own kind. The body is given the
// same 64 bits that the kernel passed: `static_cast<int64_t>(bits)` is an Int, a Float is the bits of a double, and a
// Char is a code point in the low 32 bits. The payload is not a pointer, so nothing roots it.

/// A synchronous body, as `BindingBody`, that is given the bits of a raw payload.
using RawBindingBody = HPointer (*)(uint64_t bits);
/// An asynchronous body, as `AsyncBindingBody`, that is given the bits of a raw payload. `resume` is not rooted for it.
using RawAsyncBindingBody = HPointer (*)(uint64_t bits, HPointer resume);

namespace detail {

/// Runs `Body` for one run of a binding made by `makeBindingRaw<Body>`, as `bindingTrampoline` does, except that
/// `rawArgs[0]` is the payload's bits.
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

/// Runs `Body` for one run of a binding made by `makeAsyncBindingRaw<Body>`, as `asyncBindingTrampoline` does, the
/// check for a missing hold included, except that `rawArgs[0]` is the payload's bits.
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

/// Returns a new closure that calls `trampoline` with `bits`, captured in a slot of kind `kind`, and one further
/// argument, the resume closure. A GC point.
///
/// `trampoline` must return an `HPointer` word. `kind` must be `PK_Int`, `PK_Float` or `PK_Char`, which is not checked.
/// A reference must not be passed as `PK_Boxed`, because `bits` is not rooted while the closure is allocated.
inline HPointer rawBindingClosure(EvalFunction trampoline, uint64_t bits, ParamKind kind) {
    HPointer cb = alloc::allocClosureK(trampoline, /*max_values=*/2, PK_Boxed);
    Unboxable u;
    std::memcpy(&u, &bits, sizeof u);
    alloc::closureCapture(Allocator::resolveFast(cb), u, kind);
    return cb;
}

} // namespace detail

/// Returns a new Binding Task that, on each run, calls `Body(bits)` and continues with the Task the body returns.
///
/// `kind` says what `bits` is, and must be `PK_Int`, `PK_Float` or `PK_Char`, which is not checked. `Body` is not
/// called here, so making the Task does none of its IO. A GC point.
template <RawBindingBody Body>
inline HPointer makeBindingRaw(uint64_t bits, ParamKind kind) {
    HPointer cb = detail::rawBindingClosure(
        reinterpret_cast<EvalFunction>(&detail::rawBindingTrampoline<Body>), bits, kind);
    return Scheduler::instance().taskBinding(cb);
}

/// Returns a new Binding Task that, on each run, calls `Body(bits, resume)`, where `resume` is the resume closure of
/// that run. The body has the duties that `makeAsyncBinding` gives its body, and returns a kill handle as described
/// there.
///
/// `bits` and `kind` are as for `makeBindingRaw`. `Body` is not called here. A GC point.
template <RawAsyncBindingBody Body>
inline HPointer makeAsyncBindingRaw(uint64_t bits, ParamKind kind) {
    HPointer cb = detail::rawBindingClosure(
        reinterpret_cast<EvalFunction>(&detail::rawAsyncBindingTrampoline<Body>), bits, kind);
    return Scheduler::instance().taskBinding(cb);
}

} // namespace Elm::Platform

#endif // ELM_PLATFORM_TASK_BINDING_HPP
