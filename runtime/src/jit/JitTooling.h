//===- JitTooling.h - eco-run's profiling and debugging switches ----------===//
//
// The ECO_RUN_* tooling switches of eco-run and the pieces they turn on
// (plans/eco-run-jit-15-tooling-and-release.md, D1-D5): the code map every
// crash report reads, the perf map, and under JITLink on Linux jitdump and
// debugger registration. None of them changes an object or how it is linked,
// so none is part of the unit cache's key (13's `ECO_RUN_` prefix rule).
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JIT_TOOLING_H
#define ECO_JIT_TOOLING_H

#include <memory>
#include <vector>

#include "EcoJIT.h"   // EcoJITOptions, LinkPluginFactory (11); EcoJITTypes.h (05)
#include "JitCodeMap.h"
#include "JitCrashReport.h"   // CrashLoweringKind

namespace eco::run {

/**
 * The tooling switches, read once from the environment.
 */
struct ToolingOptions {
    bool perfMap = false;            // ECO_RUN_PERF_MAP=1
    bool jitdump = false;            // ECO_RUN_JITDUMP=1
    bool debugger = false;           // ECO_RUN_DEBUGGER=1, or unset and traced at start (Linux)
    bool debuggerExplicit = false;   // ECO_RUN_DEBUGGER is exactly "1"
    bool crashReport = true;         // false when ECO_RUN_CRASH_REPORT=0

    // Reads the four ECO_RUN_* switches. Values other than those named above
    // count as unset. With ECO_RUN_DEBUGGER unset, `debugger` is true when
    // the process is traced (`TracerPid:` of /proc/self/status is not 0,
    // Linux only).
    static ToolingOptions fromEnvironment();
};

// The listener that keeps the code map (always: the crash reporter reads it)
// and, with `options.perfMap`, appends each object's functions to
// /tmp/perf-<pid>.map. `EcoJITOptions::objectListeners` holds raw pointers
// (05), so the caller keeps the listener alive at least as long as the
// engine; its destructor retires the segments it published.
std::unique_ptr<eco::jit::JitObjectListener> makeCodeMapListener(const ToolingOptions &options);

// The JITLink plugins `options` asks for: jitdump's `PerfSupportPlugin` with
// `jitdump`, `GdbJitRegistrationPlugin` with `debugger`. Linux only (empty
// elsewhere); the caller adds them only to an engine that links with JITLink.
std::vector<eco::jit::LinkPluginFactory> toolingLinkPlugins(const ToolingOptions &options);

// The crash report's mark for a unit lowered for `reason`: what a host's
// `unitBegins` hook passes to noteCrashReporterLowering, with
// `eco::jit::currentLoweringReason()` (SYS_011).
constexpr CrashLoweringKind crashLoweringKindFor(eco::jit::LowerReason reason) {
    return reason == eco::jit::LowerReason::Speculative ? CrashLoweringKind::Speculative
           : reason == eco::jit::LowerReason::TierUp    ? CrashLoweringKind::TierUp
                                                        : CrashLoweringKind::Demand;
}

// eco-run's LLVM fatal-error prelude (06 Design 8; D6 step 7b). On a compile
// thread running a speculative or tier-up job that 06 parks for ever
// (eco::jit::absorbSpeculativeFatal), marks the thread's crash-report slot
// parked with `reason` (with `options.crashReport`) and never returns.
// Returns at once anywhere else, marking nothing.
void parkSpeculativeFatal(const ToolingOptions &options, const char *reason);

} // namespace eco::run

#endif // ECO_JIT_TOOLING_H
