// The kernel function behind `Process.sleep`, which suspends an Elm process without blocking the eco thread, the
// thread that runs Elm code.
//
// Each run of the Task parks its process: it leaves the process's resume closure with the scheduler, which gives back
// a number, the resume token, and it gives that token to `TimerService` with the delay. The timer thread sees only the
// token and a deadline, never an Elm value. After the timer fires, the scheduler exchanges the token for the closure on
// the eco thread and resumes the process with `()`. Until then, or until the process is killed, a hold, taken when the
// closure is parked, stops the event loop from ending for lack of work. Killing the sleep withdraws its timer.

#include "../KernelExports.h"
#include "../ExportHelpers.hpp"
#include "platform/Scheduler.hpp"
#include "platform/TaskBinding.hpp"
#include "platform/TimerService.hpp"
#include "allocator/Heap.hpp"
#include "allocator/HeapHelpers.hpp"
#include "allocator/Allocator.hpp"
#include <cstring>

using namespace Elm;
using namespace Elm::Kernel;
using Export::encode;
using Export::decode;

/// Withdraws a sleep's timer and returns `()`, as an encoded heap word.
///
/// This is the evaluator of the kill handle that `sleepBindingBody` returns. `args[0]` is the captured resume token,
/// as raw Int bits. `args[1]` is the argument the handle is applied to, and is ignored. Must run on the eco thread, as
/// `withdrawParkedTimer` requires.
static void* sleepKillEval(void* args[]) {
    uint64_t token = reinterpret_cast<uint64_t>(args[0]);
    Elm::Platform::withdrawParkedTimer(token);
    return reinterpret_cast<void*>(encode(Elm::alloc::unit()));
}

/// Starts one run of a sleep and returns its kill handle, a closure that withdraws the timer when applied.
///
/// `bits` is the delay in milliseconds, as the bits of a double. `TimerService::sanitizeDelayMs` turns a delay that
/// is NaN, infinite or too large in magnitude into 1 ms. Any other delay of 0 or less fires as soon as the timer thread
/// sees it, so `Process.sleep 0` is a yield. `resume` is the closure that resumes the sleeping process. It is parked
/// under a Task hold, before the one Elm allocation here, so it needs no root. A GC point.
static HPointer sleepBindingBody(uint64_t bits, HPointer resume) {
    double millis;
    std::memcpy(&millis, &bits, sizeof millis);

    uint64_t resumeToken = Elm::Platform::Scheduler::instance().parkResume(
        resume, Elm::Platform::HoldKind::Task, "Process.sleep");
    Elm::Platform::TimerService::instance().schedule(
        Elm::Platform::TimerService::sanitizeDelayMs(millis), resumeToken);

    // Nothing allocates between `allocClosureK` and the capture, so `p` stays valid. The token is captured raw, as an
    // Int.
    HPointer kill = Elm::alloc::allocClosureK(&sleepKillEval, /*max_values=*/2, Elm::PK_Boxed);
    void* p = Allocator::resolveFast(kill);
    Elm::alloc::closureCapture(p, Elm::alloc::unboxedInt(static_cast<int64_t>(resumeToken)),
                               Elm::PK_Int);
    return kill;
}

extern "C" {

HPtr Elm_Kernel_Process_sleep(double time) {
    // The binding takes its payload as 64 bits and holds it raw in a Float slot, so the delay is never boxed.
    uint64_t bits;
    std::memcpy(&bits, &time, sizeof bits);
    return HPtr::fromBits(encode(
        Elm::Platform::makeAsyncBindingRaw<sleepBindingBody>(bits, Elm::PK_Float)));
}

} // extern "C"
