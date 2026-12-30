//===- JitTooling.h - eco-run's profiling and debugging switches ----------===//
//
// Tools such as perf and gdb find the names of functions in the files a program was loaded from. Code that a JIT makes
// while the program runs is in no such file, so without help they show it as bare addresses, and so would eco-run's own
// crash report. This component passes the names on, in the form each of them can use.
//
// There are four ways, and environment variables control how they are used:
//
// - The *code map* (`JitCodeMap.h`) is a table in memory from which the crash report takes names. The listener made
//   here always fills it; `ECO_RUN_CRASH_REPORT` decides whether a host installs the report.
// - The *perf map* is a text file, `/tmp/perf-<pid>.map`, with the address, size and name of each piece of named code.
// - *jitdump* is a binary file format of perf's. It can also hold unwind information. LLVM writes it.
// - *Debugger registration* gives gdb a copy of each linked object (`JitDebugRegistration.h`).
//
// The first two are fed by a `JitObjectListener`, which works with either of the JIT's linkers. The last two are
// plugins of LLVM's JITLink linker, and are available only on Linux.
//
// The switches are for watching a run. Because their names start with `ECO_RUN_`, the cache of compiled units does not
// make them part of its key, so nothing turned on here may change an object or how it is linked.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JIT_TOOLING_H
#define ECO_JIT_TOOLING_H

#include <memory>
#include <vector>

#include "EcoJIT.h"   // LinkPluginFactory; EcoJITTypes.h
#include "JitCodeMap.h"
#include "JitCrashReport.h"   // CrashLoweringKind

namespace eco::run {

/// Which tooling the user asked for.
///
/// A value is recorded even where the platform or the linker cannot honour it, so that a host can warn about it.
struct ToolingOptions {
    bool perfMap = false;            ///< Set by `ECO_RUN_PERF_MAP=1`. No effect on Windows.
    bool jitdump = false;            ///< Set by `ECO_RUN_JITDUMP=1`.
    bool debugger = false;           ///< Register objects with gdb, on request or because a tracer is attached.
    bool debuggerExplicit = false;   ///< `debugger` was asked for with `ECO_RUN_DEBUGGER=1`, not detected.
    bool crashReport = true;         ///< Cleared by `ECO_RUN_CRASH_REPORT=0`.

    /// Reads the options from the environment as it is now.
    ///
    /// Only the exact values `1` and `0` mean anything. `ECO_RUN_DEBUGGER` accepts both: `1` turns registration on, and
    /// `0` turns it off even under a debugger. With any other value, or none, it is on if a tracer, such as a debugger,
    /// is attached to the process during this call, which can be detected only on Linux. For the other three, any value
    /// but the one given at the member counts as unset.
    static ToolingOptions fromEnvironment();
};

/// Creates a listener that adds the named code symbols of every object it receives to the code map and, with
/// `options.perfMap`, to the perf map. No other option matters to it.
///
/// The caller must keep the listener alive at least as long as any engine it is registered with: the engine holds a
/// plain pointer to it, and destroying it makes the code map forget all the code it added, which would leave code that
/// still runs without names. It should not be kept much longer either, because until it is destroyed the map still
/// names addresses that the engine has given up. Memory for the ranges and names is never freed, because a crash
/// handler may be reading it.
///
/// One listener may receive objects on several threads at once. Two listeners must not receive objects at the same
/// time, because `publishCodeSegment` does not allow it and they share no lock.
///
/// A full code map or a failure to open or write the perf map gives a warning on standard error, not an error. When
/// the code map is full, further objects are left out of it. When the perf map cannot be opened or written, nothing
/// more is written to it. The file is left in place at the end, to be read after the process has gone.
std::unique_ptr<eco::jit::JitObjectListener> makeCodeMapListener(const ToolingOptions &options);

/// Returns factories for the JITLink plugins that `options` asks for: one that writes a jitdump file, for `jitdump`,
/// and one that registers objects with gdb, for `debugger`. Returns none on a platform other than Linux.
///
/// The caller must add them only to an engine that links with JITLink; `EcoJITOptions::linkPlugins` is refused by any
/// other. The jitdump factory fails, and with it the creation of the engine, if it cannot create or write `.debug/jit`
/// under `$JITDUMPDIR`, or under `$HOME` if that is unset or empty, or under the current directory if both are. LLVM
/// chooses for itself where to put the file. It is certain to use the same directory only if `JITDUMPDIR` is set and
/// not empty, or is unset while `HOME` is set and not empty.
std::vector<eco::jit::LinkPluginFactory> toolingLinkPlugins(const ToolingOptions &options);

/// Returns the crash report's kind for work done for `reason`. A host's `CompileThreadHooks::unitBegins` can pass it
/// to `noteCrashReporterLowering`, with `eco::jit::currentLoweringReason()` as the reason. Reasons other than
/// `Speculative` and `TierUp` all give `Demand`.
constexpr CrashLoweringKind crashLoweringKindFor(eco::jit::LowerReason reason) {
    return reason == eco::jit::LowerReason::Speculative ? CrashLoweringKind::Speculative
           : reason == eco::jit::LowerReason::TierUp    ? CrashLoweringKind::TierUp
                                                        : CrashLoweringKind::Demand;
}

/// Stops the calling thread for ever if `reason`, a fatal error that LLVM reported on it, need not end the process, and
/// returns otherwise. It is meant to be called from a host's LLVM fatal-error handler.
///
/// `eco::jit::absorbSpeculativeFatal` decides. It can stop a compile thread that is in the back end for a speculative
/// or tier-up job, and a thread that has installed a `ThreadFatalPark`. With `options.crashReport`, `reason` is first
/// passed to `noteCrashReporterParked` on a thread about to be stopped, so that a later crash report can list the
/// thread. If the function returns, it has recorded nothing there.
void parkSpeculativeFatal(const ToolingOptions &options, const char *reason);

} // namespace eco::run

#endif // ECO_JIT_TOOLING_H
