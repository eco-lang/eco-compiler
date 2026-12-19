//===- SignalReserve.hpp - Signals the runtime keeps for itself ------------===//
//
// A process can reserve a real-time signal for the runtime's own use (SYS_013). A reserved signal
// is never handed to a guest: `SignalService::subscribe` refuses it (SYS_003), `spawnChild` resets
// it to its default action in every child, and `replaceProcess` sets it to be ignored across its
// `exec`, so an instance generated while the old image ends cannot kill the new one.
//
// Who reserves: the host, before the program's main, and for the life of the process (there is no
// release). `eco-run` reserves `kSampleSignal` for the tiering sampler; the signal storm test hook
// (ProgramStart.cpp, `ECO_TEST_SIGNAL_STORM_HZ`) reserves it too. Nothing else reserves a signal,
// so a native executable has none reserved.
//
// Why 61 (`kSampleSignal`). It is `SIGRTMAX - 3` on Linux x86-64 under glibc and under musl, so one
// number serves both; `SIGRTMIN` differs between them (glibc keeps 32 and 33 for itself, musl 32 to
// 34), which rules out `SIGRTMIN + k`. The bottom of the range is where programs and libraries that
// want a private signal usually look, and the top two numbers are the usual picks of those that
// count down, so 61 is the least likely to be taken. `SIGPROF` and `SIGUSR1/2` are left to guests
// and embedders. `eco_signal_reserve` checks at run time that the number is a real-time signal of
// this C library and that nobody has installed a handler for it.
//
// A handler for a reserved signal is installed with `kSampleSignalFlags` and is async-signal-safe.
// `SA_RESTART` matters: every blocking call the program thread makes either restarts under it or
// is a loop that re-checks its condition (the audit is in
// plans/eco-run-tiering-04-mutator-signals.md).
//
// This file depends on the C library only. It is compiled into every runtime library and, with
// Spawn.cpp, into the tools that link no runtime library. Windows and macOS have no real-time
// signals: the functions exist there and reserve nothing.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_PLATFORM_SIGNAL_RESERVE_HPP
#define ECO_PLATFORM_SIGNAL_RESERVE_HPP

#include <csignal>

extern "C" {

/// Reserves real-time signal `signo` for the runtime, for the rest of the process's life.
///
/// Returns 0 when the signal is reserved, also when it already was. Otherwise it returns an errno
/// value and reserves nothing: `EINVAL` when `signo` is not in `[SIGRTMIN, SIGRTMAX]` of this C
/// library, `EBUSY` when a handler is installed for it (its action is neither `SIG_DFL` nor
/// `SIG_IGN`), `ENOSYS` on a platform without real-time signals. It installs nothing and leaves
/// the signal's action as it is. Call it before the program's main; it may be called from any thread.
int eco_signal_reserve(int signo);

/// Returns 1 when `signo` is reserved, else 0. Async-signal-safe and lock-free.
int eco_signal_reserved(int signo);

} // extern "C"

namespace eco::platform {

/// The signal of the tiering sampler: `SIGRTMAX - 3` on Linux x86-64 under glibc and musl.
inline constexpr int kSampleSignal = 61;

#if !defined(_WIN32)

/// The `sa_flags` every handler of a reserved signal is installed with (SYS_013).
inline constexpr int kSampleSignalFlags = SA_SIGINFO | SA_RESTART | SA_ONSTACK;

/// Adds every reserved signal to `set`, which must be initialised.
void addReservedSignals(sigset_t &set);

/// The actions `ignoreReservedSignalsForExec` replaced, for `restoreReservedSignalsAfterFailedExec`.
struct ReservedExecState {
    /// Most signals that can be reserved: the numbers 32 to 64.
    static constexpr int kMax = 33;
    int count = 0;                 ///< How many entries of `signo` and `old` are set.
    int signo[kMax] = {};          ///< The reserved signals whose action was replaced.
    struct sigaction old[kMax] = {}; ///< The action each one had.
};

/// Sets every reserved signal to `SIG_IGN` and records the actions it replaced in `saved`.
///
/// For the thread about to call `exec`. Ignoring a signal discards its pending instances, for the
/// process and for every thread, and an instance generated afterwards is discarded as long as the
/// signal is not blocked; the caller must therefore not block a reserved signal when it calls
/// `exec`. Without this, an instance generated during the `exec` (a timer that expires while the
/// old image is torn down) would stay pending with the action reset to the default, which for a
/// real-time signal ends the process. The new image starts with the signal ignored.
/// Async-signal-safe.
void ignoreReservedSignalsForExec(ReservedExecState &saved);

/// Puts back the actions `ignoreReservedSignalsForExec` recorded in `saved`, after an `exec` that failed.
void restoreReservedSignalsAfterFailedExec(const ReservedExecState &saved);

#endif // !_WIN32

} // namespace eco::platform

#endif // ECO_PLATFORM_SIGNAL_RESERVE_HPP
