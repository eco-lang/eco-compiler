//===- System.hpp - eco/system kernel module System (internal) ------------===//
//
// An Elm program needs facts about the process it runs in, and a way to end it. In a native program this component
// supplies them for the `System` module of eco/system: the startup environment, the environment variables, the exit
// code, and exiting.
//
// The *startup environment* is what a program is told about itself: the platform and architecture names, the path
// of the executable, the command-line arguments, the time, and the ids of the streams over stdin, stdout and
// stderr. A program needs it before its first Task can run, so `systemEnvironmentNow` builds it as a plain value.
//
// The other functions, those named `...Body`, are the bodies of Tasks, as `Elm::Platform::BindingBody` describes, or
// `RawBindingBody` for the two that take an Int: each does its work when its Task is run, and returns the Task to
// continue with. These Tasks cannot fail on the Elm side, so a C++ exception inside a body ends the process with a
// fatal error.
//
// SystemExports.cpp holds the C functions that make these Tasks. The subscriptions of the `System` module belong to
// `SystemManager`. Every function here must be called on the eco thread, the one that runs Elm code.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_SYSTEM_SYSTEM_HPP
#define ECO_SYSTEM_SYSTEM_SYSTEM_HPP

#include "eco-system/Core/Core.hpp"

namespace Eco::System {

/// Returns the startup environment, the Elm value
/// `( ( platform, arch, appPath ), ( argv, startMillis ), ( stdinId, stdoutId, stderrId ) )`. `System.elm` reads it by
/// position. A GC point; the caller must root the result across another one.
///
/// - `platform` and `arch` are fixed when this file is compiled. They are spelled as Node's `process.platform` and
///   `process.arch` are, or are "unknown".
/// - `appPath` is the path of the process's executable, or "" where it cannot be read, which includes every platform
///   other than Linux, macOS and Windows. For a program that a tool such as `eco-run` runs inside its own process, it
///   is the tool's path.
/// - `argv` is the guest argv when `eco_set_guest_argv` has set one, as such a tool does. Otherwise it is the whole
///   command line of the process, program name included, so a program embedded in a host gets the host's. That is
///   empty on platforms other than Linux, macOS and Windows, and on Linux when /proc/self/cmdline cannot be read.
/// - `startMillis` is the wall-clock time of this call, in milliseconds since the Unix epoch. It and the three ids are
///   raw Ints.
/// - The ids are those of the stream pairs over fds 0, 1 and 2. The first call makes the pairs and pins them, so
///   they stay in the stream table after they end, and later calls return the same ids. After a heap reset, which
///   empties that table, the next call makes new ones. The streams never close the three fds.
HPointer systemEnvironmentNow();
/// Returns a Task that succeeds with a new `systemEnvironmentNow()`, whose `startMillis` is therefore the time the body
/// ran. `captured` is unused.
HPointer systemEnvironmentBody(HPointer captured);
/// Returns a Task that succeeds with the process's environment variables as a list of `( name, value )` pairs, in the
/// order the environment holds them. `captured` is unused.
///
/// Each entry is split at its first '=', and one with no '=' has an empty value. The text is taken to be UTF-8. The
/// environment is read without a lock, so no other thread may be changing it.
HPointer systemGetEnvironmentVariablesBody(HPointer captured);
/// Sets the exit code to `captured`, a raw Int, truncated to `int`, and ends the program.
///
/// In embed mode, where a host owns the process, it asks the event loop to stop (`Scheduler::requestStop`) and returns
/// a Task that succeeds with `()`. More Elm code may run before the loop stops, including whatever follows this Task,
/// and may set another exit code. `eco_app_join` gives the host the code set last.
///
/// Otherwise it does not return. It calls `eco_run_before_exit_hook`, flushes every C stdio stream and calls
/// `std::exit`. IO still pending in other threads or in stream tables is not waited for.
HPointer systemExitWithCodeBody(uint64_t captured);
/// Sets the exit code to `captured`, a raw Int, truncated to `int`, and returns a Task that succeeds with `()`. The
/// program keeps running, and a code set later replaces this one.
HPointer systemSetExitCodeBody(uint64_t captured);
/// Arms the empty-event-loop subscription again, as `SystemManager::rearmEmptyEventLoop` describes, and returns a Task
/// that succeeds with `()`. `captured` is unused.
HPointer systemRearmEmptyEventLoopBody(HPointer captured);

} // namespace Eco::System

#endif // ECO_SYSTEM_SYSTEM_SYSTEM_HPP
