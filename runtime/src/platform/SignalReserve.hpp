//===- SignalReserve.hpp - Signals the runtime keeps for itself ------------===//
//
// The runtime sometimes needs a signal of its own, which the Elm program must not be able to take over
// and which must not end a process by accident. This component records which signals those are.
//
// A real-time signal is one numbered from `SIGRTMIN` to `SIGRTMAX`. It has no predefined meaning, and
// its default action ends the process. Only real-time signals can be reserved, so ordinary ones such as
// `SIGPROF`, `SIGUSR1` and `SIGUSR2` stay available to programs and to code that embeds the runtime.
//
// A signal is reserved with `eco_signal_reserve` and stays reserved for the life of the process: there
// is no release. Nothing is reserved until somebody asks. A reservation should be made before the
// program's main, because a program that already handles the signal makes the reservation fail.
//
// The reservation is only a record, and three functions elsewhere act on it:
// - `SignalService::subscribe` refuses a reserved signal, so an Elm program cannot subscribe to one.
// - `spawnChild` gives each reserved signal its default action in the child, because a signal that this
//   process ignores would otherwise stay ignored there.
// - `replaceProcess` ignores the reserved signals across its `exec`, so that one sent while the old
//   image is ending cannot end the new one.
//
// A handler for a reserved signal is installed separately, by whoever uses the signal. It must be
// async-signal-safe and installed with `kSampleSignalFlags`. It can interrupt a blocking call on the
// thread it runs on, so such a call must either be one that `SA_RESTART` restarts or sit in a loop that
// checks its condition again.
//
// This component must use nothing else of the runtime, because tools that link no runtime library
// compile it together with `Spawn.cpp`. Where there are no real-time signals, as on Windows and macOS,
// nothing can be reserved.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_PLATFORM_SIGNAL_RESERVE_HPP
#define ECO_PLATFORM_SIGNAL_RESERVE_HPP

#include <csignal>

extern "C" {

/// Reserves real-time signal `signo` for the runtime, for the rest of the process's life.
///
/// Returns 0 if the signal is now reserved. A signal that already was gives 0 too, even if it has a
/// handler by then. Any other result is an errno value, and nothing was reserved:
/// - `EINVAL`: `signo` is not from `SIGRTMIN` to `SIGRTMAX` as this C library defines them, or its action
///   cannot be read.
/// - `EBUSY`: the signal has a handler, that is, its action is neither `SIG_DFL` nor `SIG_IGN`.
/// - `ENOSYS`: the platform has no real-time signals.
///
/// No handler is installed, and the signal's action stays as it is. May be called from any thread. Call
/// it before the program's main, so that the program cannot have subscribed to the signal first.
int eco_signal_reserve(int signo);

/// Returns 1 if `signo` is reserved, else 0. Any number may be asked about. Takes no lock and may be
/// called from any thread and from a signal handler.
int eco_signal_reserved(int signo);

} // extern "C"

namespace eco::platform {

/// The signal for sampling the thread that runs the Elm program, to find the code it spends its time in.
///
/// It is a fixed number because `SIGRTMIN` differs between C libraries: glibc and musl keep different
/// numbers of the kernel's lowest real-time signals for themselves, so `SIGRTMIN + k` would not name one signal.
/// This number is `SIGRTMAX - 3` on Linux x86-64 under both. It is away from the two ends of the
/// range because other code in search of a private signal is assumed to start there. Being named here
/// does not reserve it: `eco_signal_reserve` does, and checks the number against the C library in use.
inline constexpr int kSampleSignal = 61;

#if !defined(_WIN32)

/// The `sa_flags` to install the handler of any reserved signal with, not only that of `kSampleSignal`.
///
/// `SA_SIGINFO` means that the handler takes three arguments and is set through `sa_sigaction`.
/// `SA_RESTART` makes the blocking calls that support it resume after the handler. `SA_ONSTACK` runs the
/// handler on the thread's alternate signal stack, if it has one.
inline constexpr int kSampleSignalFlags = SA_SIGINFO | SA_RESTART | SA_ONSTACK;

/// Adds every reserved signal to `set` and keeps what it already holds. `set` must have been initialised,
/// for example with `sigemptyset`.
void addReservedSignals(sigset_t &set);

/// The signal actions that `ignoreReservedSignalsForExec` replaced, kept so that
/// `restoreReservedSignalsAfterFailedExec` can put them back.
///
/// Entry `i` of `signo` and entry `i` of `old` belong together, and only the first `count` are in use.
struct ReservedExecState {
    /// The most actions one record holds: enough for the numbers 32 to 64, the kernel's real-time range on
    /// Linux x86-64. `SIGRTMIN` to `SIGRTMAX` is only a part of that range.
    static constexpr int kMax = 33;
    int count = 0;
    int signo[kMax] = {};
    struct sigaction old[kMax] = {};
};

/// Sets the reserved signals to be ignored, and writes the actions this replaced to `saved`, whose
/// earlier contents are lost. Call it just before `exec`.
///
/// Without this, a signal sent during the `exec`, for example by a timer that expires while the old image
/// is torn down, could stay pending for the new image. Handlers do not survive an `exec`, so the signal
/// would meet its default action and end the process. Ignoring a signal discards its pending instances,
/// for the process and for every thread, even where the signal is blocked. An instance sent afterwards is
/// discarded only if the signal is not blocked. The calling thread must therefore not block a reserved
/// signal when it calls `exec`. The new image starts with these signals ignored.
///
/// A signal whose action cannot be changed is skipped, and so are any beyond the first
/// `ReservedExecState::kMax`. Async-signal-safe.
void ignoreReservedSignalsForExec(ReservedExecState &saved);

/// Puts back the actions that `ignoreReservedSignalsForExec` wrote to `saved`, after an `exec` that
/// failed. Signals discarded in the meantime are lost. A failure to restore an action is not reported.
void restoreReservedSignalsAfterFailedExec(const ReservedExecState &saved);

#endif // !_WIN32

} // namespace eco::platform

#endif // ECO_PLATFORM_SIGNAL_RESERVE_HPP
