//===- Core.hpp - Shared helpers for eco/system kernels -------------------===//
//
// The kernels of the eco/system package all have to hand C++ results to Elm as values and Tasks, and to report C++
// failures as the errors their Elm functions promise. This header fixes how they do both, so that every kernel does
// it the same way.
//
// A Task that fails carries its error as a plain tuple, which the package's Elm modules turn into error types of
// their own. The tuple has one of three shapes:
//
// - FErr, `( String code, String message )`, built by `failFErr` and `failErrno`. The code is a symbolic name such
//   as "ENOENT".
// - SErr, `( Int kind, String reason )`, built by `failSErr`. Each kernel gives `kind` its own meaning.
// - RunErr, `( Int kind, String code, ( Int exitCode, Bytes stdout, Bytes stderr ) )`, built by `failRun`, for a
//   child process that could not be started or did not succeed.
//
// A Task that cannot fail has the shape Never.
//
// A C++ exception must not leave a kernel body, because the runtime ends the process when one does. The two guard
// macros at the end wrap a body and turn an exception into a failure of the body's shape. For Never there is no such
// failure, so the process is ended instead, unless an async body had already completed the Task it parked.
//
// An error that breaks a stream has to pass through the stream's one reason String, so it is packed into a *failure
// reason*, a marked text that Elm code can tell from a reason the program gave.
//
// The rest is small conversions: between an `HPointer` and the word that crosses the C boundary, and from an Elm
// String or Bytes to a `std::string`.
//
// Everything here that touches an Elm value must be called on the eco thread, the thread that runs the Elm scheduler
// (`Elm::Platform::Scheduler`), which need not be the process's `main` thread. A *GC point* is a call that may run a
// collection, which can move objects; `allocator/HeapHelpers.hpp` states the rules. Every function here that returns
// a Task is one. Such a function roots its own arguments and temporaries, but not what its caller holds.
//
// Only inline functions of eco-kernel are used, so including this header does not require linking an `EcoKernel_*`
// library.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_CORE_HPP
#define ECO_SYSTEM_CORE_HPP

#include "eco-kernel/ExportHelpers.hpp"
#include "eco-kernel/KernelExports.h"
#include "eco-kernel/KernelHelpers.hpp"
#include "allocator/Allocator.hpp"
#include "allocator/Heap.hpp"
#include "allocator/HeapHelpers.hpp"
#include "platform/PlatformRuntime.hpp"
#include "platform/Scheduler.hpp"
#include "platform/TaskBinding.hpp"
#include "platform/TestHooks.hpp"

#include <cstdint>
#include <exception>
#include <new>
#include <string>

namespace Eco::System {

using namespace ::Elm;                                   // HPointer, Unboxable, Tuple2, Custom, PK_*
namespace alloc  = ::Elm::alloc;                         // HeapHelpers.hpp
namespace Export = ::Eco::Kernel::Export;                // eco-kernel ExportHelpers.hpp
using ::Elm::Platform::Scheduler;
// The liveness hold API, as runtime/src/platform/Liveness.hpp defines it.
using ::Elm::Platform::HoldKind;
using ::Elm::Platform::HoldToken;
using ::Elm::Platform::kNoHold;
using ::Elm::Platform::HoldRelease;
using ::Elm::Platform::LivenessHold;
using ::Elm::Platform::PlatformRuntime;
using ::Elm::Platform::makeBinding;
using ::Elm::Platform::makeAsyncBinding;
using ::Elm::Platform::makeBindingRaw;
using ::Elm::Platform::makeAsyncBindingRaw;

/// A function that a kill handle made by `makeKillHandle` calls, on the eco thread, to cancel the work a killed Task
/// was waiting for. `token` is the resume token the Task was parked under.
///
/// Its result says who releases the hold keyed by `token`. It must return true only if there is such a hold and
/// nothing else will release it; the kill handle then does. It must return false if the hold is left to the code that
/// delivers or ends the work, or if there is no hold. A false result does not mean that nothing was cancelled.
using CancelFn = bool (*)(uint64_t token);

// ---------------------------------------------------------------------------
// Encoding and raw access. None of these is a GC point
// ---------------------------------------------------------------------------

/// Returns the bits of `h`, the word that stands for it where an exported kernel function takes or returns a value.
inline uint64_t enc(HPointer h) { return Export::encode(h); }
/// Returns the `HPointer` whose bits are `w`; the inverse of `enc`. `w` is not checked.
inline HPointer dec(uint64_t w) { return Export::decode(w); }
/// Returns the `HPointer` whose bits are those of `w`, a word passed as a `void*`, as `dec(uint64_t)` does.
inline HPointer dec(void* w) { return Export::decode(reinterpret_cast<uint64_t>(w)); }

/// Returns the address of the object of the Elm 2-tuple `h`.
///
/// `h` must be a 2-tuple, which is not checked. The pointer is valid only until the next GC point, which includes any
/// call into Elm code, even if `h` is rooted.
inline Tuple2* asTuple2(HPointer h) {
    return static_cast<Tuple2*>(Allocator::resolveFast(h));
}
/// Returns the address of the object of the Elm 3-tuple `h`, with the same requirement and lifetime as `asTuple2`.
inline Tuple3* asTuple3(HPointer h) {
    return static_cast<Tuple3*>(Allocator::resolveFast(h));
}

// ---------------------------------------------------------------------------
// Copying Elm values out to a `std::string`. Neither of these is a GC point
// ---------------------------------------------------------------------------

/// Returns the text of the Elm String `s` as UTF-8. `s` may be the empty-string constant. A lone surrogate in `s`
/// becomes three bytes that are not valid UTF-8.
std::string toStdString(HPointer s);
/// Returns a copy of the bytes of the Elm Bytes value `b`. `b` may be the empty-Bytes constant, which gives an
/// empty result.
std::string toStdBytes(HPointer b);

/// Returns the symbolic name of the errno value `err`, such as "ENOENT", or "UNKNOWN" for a value it does not know.
///
/// The string is static: it stays valid for the rest of the run and must not be freed. May be called from any thread.
/// Defined in ErrnoNames.cpp.
const char* errnoName(int err);

// ---------------------------------------------------------------------------
// Stream failure reasons
// ---------------------------------------------------------------------------
// The reason a stream was cancelled or broke reaches Elm as the String of an SErr, where `Stream.Internal.decodeReason`
// reads it. A reason that says a resource failed or a stream had ended is *marked* by its first character, which a
// program's own reason is not expected to start with:
//   "\x01" origin "\x1f" code "\x1f" message   The resource behind the stream failed. `origin` names the kind of
//                                             resource, such as socket, tls, file, pipe, stdio, websocket, http, codec
//                                             or stream. `code` is a symbolic error code and may be empty.
//   "\x02" text                               The stream had ended. Elm ignores the text.
// Any other reason is taken as the program's own. That includes the message of an exception, which `detail::failureFor`
// puts in an SErr as it is.
//
// The JavaScript kernels (`src/Eco/Kernel/Stream.js`) write both marked forms, and `Stream.Internal.encodeFailure`
// writes the first, so a change here has to be made there and in `decodeReason` too.

/// Returns the marked failure reason with origin `origin`, code `code` and message `message`.
///
/// Nothing is escaped. `origin` and `code` must not contain the character 0x1f, which would shift the fields;
/// `message` may.
std::string failureReason(const std::string& origin, const std::string& code,
                          const std::string& message);
/// Returns the marked failure reason for the errno value `err` from `origin`. Its code is `errnoName(err)`, and its
/// message is that code, ": ", and the text `strerror(err)` gives.
///
/// Must be called on the eco thread, because `strerror` need not be safe to call from several threads at once.
std::string errnoFailureReason(const std::string& origin, int err);
/// Returns whether `reason` starts with a mark: the character 0x01 (failed) or 0x02 (ended).
bool isMarkedReason(const std::string& reason);
/// The first character of a reason that says the stream had ended, as a string literal, so that a reason can be
/// spelled `ECO_SYSTEM_ENDED_MARKER "text"`. The escape is resolved before the literals are joined, so the first
/// letters of the text cannot become part of it.
#define ECO_SYSTEM_ENDED_MARKER "\x02"
/// The mark of a reason that says the stream had ended, as a string of one character.
inline constexpr char kEndedMarker[] = ECO_SYSTEM_ENDED_MARKER;
/// The ended reason for writing to or closing a writable side that is closed, and the reason a pipe cancels its
/// source with when the destination was closed.
///
/// Elm reads it as `Stream.Closed`, from the mark alone. The JavaScript stream kernel has its own copy of the string,
/// `_Stream_kWritableClosed`; keep the two identical.
inline constexpr char kWritableClosed[] = ECO_SYSTEM_ENDED_MARKER "WritableStream is closed";
static_assert(kEndedMarker[0] == '\x02' && kEndedMarker[1] == '\0', "the ended marker is the single byte 0x02");
static_assert(kWritableClosed[0] == kEndedMarker[0] && kWritableClosed[1] == 'W',
              "kWritableClosed starts with the ended marker, then its text");

/// Returns the marked failure reason for a socket stream that broke for `reason`, a plain text or a marked reason.
/// `err` is the errno value behind it, or 0 if there is none.
///
/// A marked `reason` is returned as it is. An empty one gives `errnoFailureReason("socket", err)`, with EIO in place
/// of an `err` of 0. In every other case the message is `reason`, and the code is:
///
/// - "ECANCELED" for "socket closed", and "ECO_TAKEN_OVER" for "upgraded to WebSocket";
/// - what follows the first space, for a reason starting with "read " or "write ";
/// - otherwise `errnoName(err)`, or empty when `err` is 0.
///
/// The origin is "tls" when the code starts with "ERR_SSL_", "ERR_TLS_" or "CERT_", contains "_CERT", or is
/// "UNABLE_TO_VERIFY_LEAF_SIGNATURE", and "socket" otherwise. Must be called on the eco thread, as
/// `errnoFailureReason` must.
std::string socketFailureReason(int err, const std::string& reason);
/// Returns the marked failure reason for a WebSocket stream that broke for `reason`, a plain text or a marked reason.
/// `err` is the errno value behind it, or 0 if there is none.
///
/// A marked `reason` is returned as it is. Two kinds have origin "websocket" and `reason` as their message:
/// "heartbeat ETIMEDOUT", with code "ECO_WS_HEARTBEAT", and a reason starting with "ERR_WS_", whose code is the part
/// before the first ':', or all of it if there is none. Any other is taken as a failure of the connection and given to
/// `socketFailureReason`. Must be called on the eco thread, as that function must.
std::string websocketFailureReason(int err, const std::string& reason);

// ---------------------------------------------------------------------------
// Task builders. Each makes a new Task and is a GC point, and must be called on the eco thread
// ---------------------------------------------------------------------------

/// Returns a Task that succeeds with `v`, which must not be a raw Int, Float or Char. The caller need not root `v`
/// unless it uses it again afterwards.
HPointer succeed(HPointer v);
/// Returns a Task that succeeds with `()`.
HPointer succeedUnit();
/// Returns a Task that succeeds with the Int `n`, stored raw.
HPointer succeedInt(int64_t n);
/// Returns a Task that succeeds with an Elm String holding the UTF-8 text `s`.
HPointer succeedString(const std::string& s);
/// Returns a Task that succeeds with an Elm Bytes value holding a copy of the bytes of `b`.
HPointer succeedBytes(const std::string& b);

/// Returns a Task that fails with the FErr `( code, msg )`.
HPointer failFErr(const std::string& code, const std::string& msg);
/// Returns a Task that fails with the FErr whose code is `errnoName(err)` and whose message is the text `strerror(err)`
/// gives. `Eco::Kernel::failErrno`, which eco-kernel uses, builds an error of another shape.
HPointer failErrno(int err);
/// Returns a Task that fails with the SErr `( kind, reason )`.
HPointer failSErr(int kind, const std::string& reason);
/// Returns a Task that fails with the RunErr `( kind, code, ( exitCode, out, err ) )`, where `out` and `err`
/// become Bytes values.
HPointer failRun(int kind, const std::string& code, int exitCode,
                 const std::string& out, const std::string& err);

/// Returns a kill handle for a Task parked under the resume token `token`: a closure for a `makeAsyncBinding` body to
/// return, which the scheduler calls if the process is killed while it is parked.
///
/// When called, the closure removes and discards the resume closure parked under `token`, so that the Task cannot be
/// resumed through it. It then calls `cancel(token)`, and releases the hold keyed by `token` if that returns true. A
/// null `cancel` cancels nothing and leaves the hold alone.
///
/// A GC point, for the eco thread only. Defined in KillHandle.cpp.
HPointer makeKillHandle(uint64_t token, CancelFn cancel);

#if ECO_TEST_HOOKS
/// Makes the next `makeKillHandle` throw `std::bad_alloc` before it allocates anything, once, so that a test can check
/// what a kernel body does when it fails after it has parked its Task. Defined in KillHandle.cpp.
void killHandleFailNextForTest();
#endif

// ---------------------------------------------------------------------------
// Body guards
// ---------------------------------------------------------------------------

/// The shape of the error a kernel's Task fails with. The file comment defines the shapes. The guard macros take the
/// bare name of an enumerator, as in `ECO_SYSTEM_BODY_GUARD(FErr, ...)`.
enum class ErrShape { FErr, SErr, RunErr, Never };

/// The functions the guard macros call. `failureFor` also serves code that completes a Task outside a guarded body.
namespace detail {

/// Returns the failure Task of shape `shape` for an exception whose message is `what`, which may be null and then
/// reads "(null)". A GC point, for the eco thread only.
///
/// An FErr has code "EIO" and message `what`. An SErr has kind 1 and reason `what`. A RunErr has kind 0, code "EIO",
/// exit code -1, an empty stdout, and `what` as its stderr. For `Never` it does not return: it ends the process through
/// `Eco::Kernel::reportFatal(what)`.
HPointer failureFor(ErrShape shape, const char* what);

/// Completes the Task of an async body that threw, with `failureFor(shape, what)`, and returns `()`, which as a kill
/// handle means that there is nothing to cancel. A GC point, for the eco thread only.
///
/// `resume` is the body's resume closure, which the caller must have rooted. `token` is the resume token the body
/// parked it under, or 0 if it had not. `counted` says whether a hold keyed by `token` is this function's to release
/// when it finds the closure still parked. It must be false if other code will release that hold.
///
/// With a `token` of 0, `resume` is called with the failure Task, so the body must not have called it already. With any
/// other, the closure parked under `token` is first removed. If there is none, the body is taken to have completed the
/// Task itself before it threw, and to have released the hold if `counted`, so nothing more is done. Otherwise
/// `resume` is called with the failure Task, and then the hold is released if `counted`, so that it lasts until the
/// Task has been completed.
HPointer asyncFailure(ErrShape shape, HPointer& resume, uint64_t token,
                      bool counted, const char* what);

} // namespace detail

} // namespace Eco::System

/// Runs the statements `...` in a function that returns a Task, such as a `makeBinding` body. If they throw, it returns
/// the failure Task of the shape `Shape`, the bare name of an `ErrShape` enumerator. For `Never` an exception ends the
/// process instead.
///
/// The failure carries a message: "out of memory in kernel" for a `std::bad_alloc`, `what()` for any other
/// `std::exception`, and "unknown native exception in kernel" for anything else. `detail::failureFor` says where each
/// shape puts it. An exception thrown while the failure Task is being built is not caught.
///
/// It is a macro so that the statements can return from the enclosing function. It expands to a `try` statement with
/// nothing after it, so they must return on every path.
#define ECO_SYSTEM_BODY_GUARD(Shape, ...)                                       \
    try {                                                                      \
        __VA_ARGS__                                                            \
    } catch (const std::bad_alloc&) {                                          \
        return ::Eco::System::detail::failureFor(                              \
            ::Eco::System::ErrShape::Shape, "out of memory in kernel");        \
    } catch (const std::exception& ecoSysGuardEx) {                            \
        return ::Eco::System::detail::failureFor(                              \
            ::Eco::System::ErrShape::Shape, ecoSysGuardEx.what());             \
    } catch (...) {                                                            \
        return ::Eco::System::detail::failureFor(                              \
            ::Eco::System::ErrShape::Shape,                                    \
            "unknown native exception in kernel");                             \
    }

/// Runs the statements `...` in a `makeAsyncBinding` body. If they throw before the Task has been completed, it
/// completes the Task with the failure that `ECO_SYSTEM_BODY_GUARD` would return, and returns `()` as the kill
/// handle; for `Never` it ends the process instead.
///
/// The other arguments are variables of the body:
///
/// - `resume` is its resume closure, an `HPointer`. The macro roots it to the end of the enclosing scope.
/// - `token` is a `uint64_t` that starts at 0. The statements must set it to the resume token when they park `resume`.
/// - `counted` is a `bool` that starts false. If the parking also acquired a hold keyed by `token`, as
///   `Scheduler::parkResume` does, the statements must set it for as long as no other code will release that hold.
///
/// `token` and `counted` are read when the exception is caught. If `token` is still 0, the Task is completed by
/// calling `resume`, so the statements must not throw after calling it themselves. If they parked it and then completed
/// the Task through `token`, a later exception does nothing more.
///
/// It expands to a declaration, `ecoSysResumeRoot`, and a `try` statement, so it can be used once in a scope, and the
/// statements must return on every path.
#define ECO_SYSTEM_ASYNC_GUARD(Shape, resume, token, counted, ...)              \
    ::Elm::StackRootGuard ecoSysResumeRoot(&(resume));                         \
    try {                                                                      \
        __VA_ARGS__                                                            \
    } catch (const std::bad_alloc&) {                                          \
        return ::Eco::System::detail::asyncFailure(                            \
            ::Eco::System::ErrShape::Shape, (resume), (token), (counted),      \
            "out of memory in kernel");                                        \
    } catch (const std::exception& ecoSysGuardEx) {                            \
        return ::Eco::System::detail::asyncFailure(                            \
            ::Eco::System::ErrShape::Shape, (resume), (token), (counted),      \
            ecoSysGuardEx.what());                                             \
    } catch (...) {                                                            \
        return ::Eco::System::detail::asyncFailure(                            \
            ::Eco::System::ErrShape::Shape, (resume), (token), (counted),      \
            "unknown native exception in kernel");                             \
    }

#endif // ECO_SYSTEM_CORE_HPP
