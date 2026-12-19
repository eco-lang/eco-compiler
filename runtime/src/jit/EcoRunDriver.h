//===- EcoRunDriver.h - The eco-run host: command line, preparation, start ===//
//
// eco-run runs a whole-program eco MLIR file in memory on the lazy JIT engine
// (plans/eco-run-jit-07-host-binary.md; the engine is plans/eco-run-jit-05-lazy-engine.md,
// speculation plans/eco-run-jit-06-speculative-lowering.md). This header has no LLVM or MLIR
// types, so that eco-run's main and tests need no LLVM headers.
//
//===----------------------------------------------------------------------===//
#ifndef ECO_RUN_DRIVER_H
#define ECO_RUN_DRIVER_H

#include "EcoUnitScheduler.h"   // eco::jit::kMaxJitThreads (LLVM-free)

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace eco {
class LoweringStats;
namespace jit {
struct LinkedProgram;
} // namespace jit
} // namespace eco

namespace eco::run {
namespace cache {
class Cache;
} // namespace cache

// The exit status of every failure eco-run detects itself, before or after the guest's main
// (SYS_009 EcoRunHostContract).
inline constexpr int kHostFailureStatus = 125;

// The largest --jit-threads value is sub-plan 05's eco::jit::kMaxJitThreads (256, master ruling
// M35f). 0 is automatic: min(available CPUs, eco::jit::kDefaultJitThreadsCap).
using eco::jit::kMaxJitThreads;

/**
 * What one eco-run invocation asks for. Defaults are the command line's defaults.
 */
struct Options {
    std::string inputPath;              // the MLIR file (text or bytecode)
    unsigned optLevel = 0;              // -O0..-O3 or --optimize (-O2): the level of every unit
    unsigned jitThreads = 0;            // --jit-threads; 0: automatic
    bool eager = false;                 // --eager
    bool eagerFromEnvironment = false;  // ECO_JIT_EAGER=1
    std::string speculate;              // --speculate: "off", "plan" or "refs"; empty: sub-plan
                                        // 06's resolution (ECO_RUN_SPECULATE, then its default)
    std::string tier;                   // --tier: "off" or "on"; empty: ECO_RUN_TIER, then
                                        // eco::jit::kDefaultTierPolicy
    std::optional<uint64_t> tierHotMs;  // ECO_RUN_TIER_HOT_MS when set: theta in milliseconds
    std::string programName;            // the guest's argv[0]; filled in when not given
    std::string cacheDir;               // object cache directory (sub-plan 13); empty: no cache
    bool noCache = false;               // --no-cache: no object cache even with --cache-dir
    bool deleteInput = false;           // --delete-input: delete the file once it is read
    std::string readyFile;              // --ready-file; empty: none
    bool reportLowering = false;        // --report-lowering or ECO_RUN_REPORT_LOWERING=1
    bool verbose = false;               // --verbose: "eco-run: ..." progress lines on stderr
    std::vector<std::string> guestArgs; // every argument after the first --
};

/**
 * What the command line asks eco-run to do.
 */
enum class Command { Run, Help, Version };

// Parses argv[1..argc) by the rules of plans/eco-run-jit-07-host-binary.md, "Command line".
// Returns false and sets `error` (without the "eco-run: " prefix) on a usage error. Reads
// ECO_RUN_REPORT_LOWERING, ECO_JIT_EAGER and ECO_RUN_TIER_HOT_MS, and checks the values of
// ECO_RUN_SPECULATE and ECO_RUN_TIER.
bool parseCommandLine(int argc, const char *const *argv, Options &options, Command &command,
                      std::string &error);

// Returns the text --help prints.
std::string usageText();

// Returns the text --version prints: "eco-run <version>" and the LLVM version.
std::string versionText();

/**
 * Why a run lowers every unit before main (master ruling M33c for Platform).
 */
enum class EagerReason { None, Flag, Environment, Platform };

// Returns whether lazy lowering is verified for the platform this binary was built for: sub-plan
// 05's eco::jit::lazyUnsupportedReason() is empty.
bool lazyVerifiedHere();

// Returns the reason the run is eager, or None for a lazy run. Platform wins over the others.
EagerReason eagerReason(const Options &options);

/**
 * A program prepared on the lazy engine (contract 3.1): parsed, lowered through the MLIR
 * pipeline, its stub block, data unit, start-up and pinned units linked. Owns the engine, the
 * MLIR module and the input bytes for the whole run, and is never destroyed while the process
 * runs.
 */
struct PreparedProgram {
    PreparedProgram();
    ~PreparedProgram();
    std::unique_ptr<jit::LinkedProgram> linked;          // the engine and its entry points
    int64_t (*entry)() = nullptr;                        // eco_main, through its stub
    void (*initGlobals)() = nullptr;                     // __eco_init_globals' stub, or null
    bool lazy = false;                                   // false in eager mode
    unsigned compileThreads = 0;                         // the engine's effective count
    cache::Cache *cache = nullptr;                       // the object cache (never freed), or null
    std::chrono::steady_clock::time_point preparedAt{};  // when loadProgram returned
};

// Reads options.inputPath (deleting it after the read when options.deleteInput) and prepares it
// with sub-plan 05's loader. On failure prints the reason, prefixed "eco-run: ", to stderr and
// returns null. `stats` may be null; it must outlive the process's compile threads.
std::unique_ptr<PreparedProgram> prepareProgram(const Options &options, LoweringStats *stats);

// Sets the guest argv, installs the exit statistics and the exit report, and runs `program`
// through eco::runProgram. Returns the guest's exit code, or kHostFailureStatus for any status
// other than Ran. Does not return when the guest calls exit or a unit fails to lower.
int runPreparedProgram(PreparedProgram &program, const Options &options, LoweringStats *stats);

// Runs the whole tool and returns the process exit status. Never destroys the prepared program.
int runTool(int argc, char **argv);

} // namespace eco::run

#endif // ECO_RUN_DRIVER_H
