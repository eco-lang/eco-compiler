//===- KillHandle.cpp - Kill handle for cancellable async bindings --------===//
//
// Implements `makeKillHandle`. Its contract, and that of `CancelFn`, are in Core.hpp.
//
// A kill handle relies on the code that completes an operation to look for the resume closure with
// `Scheduler::takePendingResume`. If that code looks after the kill, it finds none, and so does not resume the task.
//
//===----------------------------------------------------------------------===//

#include "eco-system/Core/Core.hpp"

#if ECO_TEST_HOOKS
#include <atomic>
#endif

namespace Eco::System {

namespace {

/// Runs a kill handle, as `makeKillHandle` describes, and returns the word for `()`. Must be called on the eco thread,
/// as `Scheduler::takePendingResume` requires.
///
/// `args[0]` is the token and `args[1]` the address of the `CancelFn`, which may be null, both as raw bits.
/// `args[2]` is the value the handle is applied to, which is ignored.
void* killEval(void* args[]) {
    uint64_t token = reinterpret_cast<uint64_t>(args[0]);
    auto cancel = reinterpret_cast<CancelFn>(reinterpret_cast<uintptr_t>(args[1]));
    auto& s = Scheduler::instance();
    (void)s.takePendingResume(token);
    if (cancel && cancel(token)) s.releaseHold(token);
    return reinterpret_cast<void*>(enc(alloc::unit()));
}

#if ECO_TEST_HOOKS
/// Whether the next `makeKillHandle` is to throw. Set by `killHandleFailNextForTest`, and cleared by the
/// `makeKillHandle` that throws.
std::atomic<bool> gFailNextKillHandle{false};
#endif

} // namespace

#if ECO_TEST_HOOKS
void killHandleFailNextForTest() { gFailNextKillHandle.store(true, std::memory_order_relaxed); }
#endif

HPointer makeKillHandle(uint64_t token, CancelFn cancel) {
#if ECO_TEST_HOOKS
    if (gFailNextKillHandle.exchange(false, std::memory_order_relaxed)) throw std::bad_alloc();
#endif
    HPointer cl = alloc::allocClosureK(&killEval, /*max_values=*/3, PK_Boxed);
    // `p` and `cl` are not rooted, so they are good only until something allocates, which `closureCapture` does not.
    // The token and the function's address are captured as Ints so that the collector does not read them as references.
    void* p = Allocator::resolveFast(cl);
    alloc::closureCapture(p, alloc::unboxedInt(static_cast<int64_t>(token)), PK_Int);
    alloc::closureCapture(
        p,
        alloc::unboxedInt(static_cast<int64_t>(reinterpret_cast<uintptr_t>(cancel))),
        PK_Int);
    return cl;
}

} // namespace Eco::System
