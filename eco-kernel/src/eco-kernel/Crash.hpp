//===- Crash.hpp - Crash kernel module -------------------------------------===//
//
// An Elm program that meets an error it cannot recover from calls `Eco.Crash.crash` to stop and say why. This component
// is the C++ implementation of that function: it reports the message, with a native backtrace where the C library can
// provide one, and ends the process.
//
// `crash` makes no Task, so its effect does not wait for one to run: it acts as soon as it is called.
//
//===----------------------------------------------------------------------===//
#ifndef ECO_CRASH_HPP
#define ECO_CRASH_HPP

#include <cstdint>

namespace Eco::Kernel::Crash {

/// Reports `message` on stderr and ends the process with status 1.
///
/// `message` must be the word of an Elm String. The report is `Eco crash: ` and the message, cut at its first NUL
/// character if it has one, then the line `Backtrace (N frames):` and N native stack frames, at most 64. N is 0 where
/// the C library has no `<execinfo.h>`.
///
/// The process ends through `eco_terminate_process`, so `atexit` handlers run on POSIX and do not on Windows. The
/// function never returns, so it has no result, whatever its return type suggests.
uint64_t crash(uint64_t message);

} // namespace Eco::Kernel::Crash

#endif // ECO_CRASH_HPP
