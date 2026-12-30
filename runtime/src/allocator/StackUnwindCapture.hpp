// A stack walk starts from a snapshot of a function's registers, a `StackUnwind::Context`, and the function that
// takes the snapshot must still be running during the walk. A function that wrapped the capture call without being
// inlined would snapshot its own frame, which is gone when it returns. This header has `captureHere`, which, except in
// a build with `ECO_STUB_UNWIND`, is inlined into the function that calls it and so takes the snapshot in that
// function's own frame.
//
// It is apart from StackUnwind.hpp because the inlined code needs the header that declares the capture call,
// `<windows.h>` or `<libunwind.h>`. Code that does not capture can include StackUnwind.hpp without either.

#ifndef ECO_STACK_UNWIND_CAPTURE_H
#define ECO_STACK_UNWIND_CAPTURE_H

#include "StackUnwind.hpp"

#if defined(ECO_STUB_UNWIND)
/// The specifiers of `captureHere`. In this build a stub stands in for the unwinder and `captureHere` captures
/// nothing, so a plain `inline`, which does not force inlining, is enough.
#define ECO_ALWAYS_INLINE inline
#elif defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
/// The specifiers that make a function inlined into its callers.
#define ECO_ALWAYS_INLINE __forceinline
#else
#ifndef UNW_LOCAL_ONLY
#define UNW_LOCAL_ONLY
#endif
#include <libunwind.h>
/// The specifiers that make a function inlined into its callers.
#define ECO_ALWAYS_INLINE __attribute__((always_inline)) inline
#endif

namespace Elm::StackUnwind {

/// Writes the registers of the function that calls it into `ctx`. A walk from `ctx` then starts at that function's
/// frame, and `Context` says how long the snapshot can be used.
///
/// In a build with `ECO_STUB_UNWIND` it does nothing, and `ctx` stays as it was.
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
