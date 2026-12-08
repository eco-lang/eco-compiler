// `captureHere`, which fills a `StackUnwind::Context` with the registers of the frame that calls it. It is always
// inlined, so the frame is the caller's own, which must still be running when the walk is made (StackUnwind.hpp).
// A separate header, because it includes the platform unwinder's header, which the rest of the runtime does not
// need.

#ifndef ECO_STACK_UNWIND_CAPTURE_H
#define ECO_STACK_UNWIND_CAPTURE_H

#include "StackUnwind.hpp"

#if defined(ECO_STUB_UNWIND)
// The stubbed unwinder of the standalone GC drivers (test/gc-heap-tsan/stub_unwind.cpp): no frames to capture.
#define ECO_ALWAYS_INLINE inline
#elif defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#define ECO_ALWAYS_INLINE __forceinline
#else
#ifndef UNW_LOCAL_ONLY
#define UNW_LOCAL_ONLY
#endif
#include <libunwind.h>
#define ECO_ALWAYS_INLINE __attribute__((always_inline)) inline
#endif

namespace Elm::StackUnwind {

// Captures the calling frame's registers into `ctx`.
ECO_ALWAYS_INLINE void captureHere(Context& ctx) {
#if defined(ECO_STUB_UNWIND)
    (void)ctx;
#elif defined(_WIN32)
    RtlCaptureContext(static_cast<CONTEXT*>(ctx.storage()));
#else
    unw_getcontext(static_cast<unw_context_t*>(ctx.storage()));
#endif
}

}  // namespace Elm::StackUnwind

#endif  // ECO_STACK_UNWIND_CAPTURE_H
