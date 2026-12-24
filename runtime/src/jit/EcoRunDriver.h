//===- EcoRunDriver.h - The eco-run host: command line, preparation, start ===//
//
// `eco-run` runs a program straight from the MLIR file that the eco compiler
// wrote for it, without making an executable first. This component does the work
// of `eco-run`'s `main` function: it reads the command line, prepares the program,
// runs it, and gives the status that the process exits with.
//
// The program that is run is called the guest. Its machine code is made in
// memory by a JIT engine, in pieces called units, which are mostly single
// functions. A run is lazy if a unit is normally lowered, that is, compiled, when
// one of its functions is first called, and eager if every unit is lowered
// before the guest's `main`.
//
// Two decisions shape the rest.
//
// The first is about failures. A guest has exit statuses and error output of its
// own, so a failure of `eco-run` must be told apart from one of the guest. A
// failure that `eco-run` detects and that stops the run gives the status
// `kHostFailureStatus` and a message on standard error that starts with
// "eco-run: ". Because a lazy run lowers units while the guest runs, this can also
// happen after the guest's `main` has started. A fatal signal is not such a
// failure: it ends the process by that signal.
//
// The second is about speed. Lowering at a high optimisation level gives faster
// code but delays the program. Tiering avoids the choice: every unit starts at a
// low level, the base level, and units found to be hot, that is, much used, are
// lowered again at a higher one while the guest runs. A run without the option
// `-O<n>` is in one of two modes, which both tier if they can. They differ in what
// they do if tiering is off: dev mode, the default, leaves every unit at -O0, and
// optimized mode, `--optimize`, lowers every unit at -O2. `chooseRunLevel` makes
// this decision.
//
// This header uses no LLVM or MLIR types, so code that includes it, such as the
// `main` of `eco-run`, needs no LLVM headers.
//
//===----------------------------------------------------------------------===//
#ifndef ECO_RUN_DRIVER_H
#define ECO_RUN_DRIVER_H

#include "EcoTiering.h"         // eco::jit::TierPolicy, TierOff, TierProbes (LLVM-free)
#include "EcoUnitScheduler.h"   // eco::jit::kMaxJitThreads (LLVM-free)

#include <chrono>
#include <cstdint>
#include <functional>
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

/// The exit status when `eco-run` stops because of a failure that it detects
/// itself, before or after the guest's `main` starts. Nothing stops a guest from
/// exiting with the same number.
inline constexpr int kHostFailureStatus = 125;

/// The largest value that `--jit-threads` accepts.
using eco::jit::kMaxJitThreads;

/// What one invocation of `eco-run` asks for. The defaults are those of the
/// command line.
struct Options {
    std::string inputPath;              ///< The MLIR file, in text or bytecode form.
    /// The level of the last level option. It is 2 after `--optimize`, but then `chooseRunLevel`
    /// does not use it.
    unsigned optLevel = 0;
    /// Whether the last level option was `-O<n>`. That is an explicit level: the run then tiers
    /// only if asked to. False in both modes.
    bool levelGiven = false;
    bool optimize = false;              ///< Whether the last level option was `--optimize`: optimized mode.
    unsigned jitThreads = 0;            ///< The number of compile threads, or 0 to choose it by the CPUs available.
    bool eager = false;                 ///< `--eager` was given.
    bool eagerFromEnvironment = false;  ///< `ECO_JIT_EAGER` is `1`.
    /// Which units are lowered ahead of their first call: "off", "plan" or "refs". If empty,
    /// `ECO_RUN_SPECULATE` decides, and without it the engine's default.
    std::string speculate;
    /// "off" or "on". If empty, `ECO_RUN_TIER` decides, and without it `chooseRunLevel`.
    std::string tier;
    /// The value of `ECO_RUN_TIER_HOT_MS` in milliseconds, or empty if it is not set. 0 makes every
    /// unit that may tier hot at once. Another value matters only to a detector that samples, and
    /// `eco-run` itself counts calls and loop iterations instead.
    std::optional<uint64_t> tierHotMs;
    std::string programName;            ///< The guest's `argv[0]`.
    std::string cacheDir;               ///< The directory of the object cache, or empty for no cache.
    bool noCache = false;               ///< `--no-cache` was given, with no `--cache-dir` after it.
    bool deleteInput = false;           ///< Delete the input file once it has been read.
    /// The path of the ready file, or empty for none. "ready" and a newline are written to it just before
    /// the guest's `main` is called. If the run then ends because a unit cannot be lowered or linked, or
    /// because LLVM reports a fatal error, the content becomes "failed" and a newline, or if that cannot
    /// be written the file is deleted.
    std::string readyFile;
    bool reportLowering = false;        ///< Print the lowering report on standard error at exit.
    bool verbose = false;               ///< Print progress lines on standard error.
    /// The value of `ECO_RUN_KEEP_PROFILE`: "off", "record" or "on". Empty if it is not set, which
    /// means `cache::kRunProfileDefaultMode`.
    std::string runProfile;
    std::vector<std::string> guestArgs; ///< The guest's arguments after `argv[0]`.
};

/// What the command line asks `eco-run` to do. `Help` and `Version` print the text of
/// `usageText` or `versionText` on standard output, and the process exits with status 0.
enum class Command { Run, Help, Version };

/// Reads the command line `argv[1..argc)`, and the environment variables that
/// stand for options, into `options` and `command`.
///
/// Returns false if the command line is wrong or a variable has a value that is not
/// allowed, and sets `error` to the reason, without the prefix "eco-run: ".
/// `options` may then be partly filled in. `options` should be newly made, because
/// only what is given is changed, and `error` must be empty.
///
/// Arguments are read from left to right, and options may follow the program's path.
/// `--` ends them: all that follows goes to the guest as it is. The later of two level
/// options wins, and so does the later of `--cache-dir` and `--no-cache`, and the
/// later occurrence of an option that has a value. `--help`, `-h` and `--version`
/// return at once, so nothing after them is checked, and neither is the environment.
///
/// `ECO_RUN_REPORT_LOWERING`, `ECO_JIT_EAGER`, `ECO_RUN_TIER_HOT_MS` and
/// `ECO_RUN_KEEP_PROFILE` are stored in `options`. `ECO_RUN_SPECULATE`,
/// `ECO_RUN_TIER`, `ECO_RUN_TIER_SWAP` and `ECO_RUN_TIER_PROFILE` are only checked, so
/// that a bad value fails before any work is done. `ECO_RUN_REPORT_LOWERING` and
/// `ECO_JIT_EAGER` may have any value, and only `1` has an effect.
bool parseCommandLine(int argc, const char *const *argv, Options &options, Command &command,
                      std::string &error);

/// What `chooseRunLevel` needs to know about the process. A test can supply its own
/// answers.
struct TierInputs {
    bool lazy = true;                  ///< Whether the run is lazy.
    unsigned threads = 1;              ///< The number of compile threads the run will have.
    /// The probes that matter to the run's detector, as `jit::tierProbesFor` gives them.
    jit::TierProbes probes;
    /// Asked only if tiering would otherwise be on. An answer other than `None` turns it off for that
    /// reason. It is `jit::tierPreflight` in a real run. If empty, it is not asked.
    std::function<jit::TierOff()> preflight;
};

/// The base level of a run and whether it tiers, as decided before the program is
/// loaded.
struct RunLevel {
    unsigned baseLevel = 0;                                ///< The level at which units are first lowered.
    jit::TierPolicy tier = jit::TierPolicy::Off;           ///< `On` or `Off`.
    jit::TierOff why = jit::TierOff::Default;              ///< Why `tier` is `Off`, or `None` if it is `On`.
    /// The policy to give to `jit::loadProgram`. With an explicit level it is normally what was
    /// requested, which can be `Default` or `On` even if `tier` is `Off`. The loader then comes to its own
    /// decision.
    jit::TierPolicy loaderTier = jit::TierPolicy::Default;
    /// A message for the user if `ECO_RUN_TIER` was consulted and has a value that is not allowed,
    /// otherwise empty.
    std::string error;
};

/// Chooses the base level of a run and decides whether it tiers.
///
/// `options.tier` decides whether tiering is asked for, and if it is empty,
/// `inputs.probes.environment` does. If neither does, tiering is asked for in the two
/// modes, and at an explicit level only if `jit::kDefaultTierPolicy` is `On`, which it
/// is not. A run that asks for tiering can still be refused it, for the reasons that
/// `jit::resolveTierPolicyWith` lists or by `inputs.preflight`.
///
/// In a mode the base level follows from the answer. It is 0 if the run tiers.
/// Otherwise it is 0 in dev mode and 2 in optimized mode, so that `--optimize` does not
/// leave a run at -O0 that is known not to tier. If tiering fails only later, when the
/// guest starts, the units stay at the base level chosen here. An explicit level is
/// always the base level.
///
/// The function asks about the process only through `inputs`. Some of the questions,
/// such as `jit::tierPreflight`, change the process's state.
RunLevel chooseRunLevel(const Options &options, const TierInputs &inputs);

/// Returns the text that `--help` prints.
std::string usageText();

/// Returns the text that `--version` prints: one line with the version of `eco-run`
/// and one with that of LLVM.
std::string versionText();

/// Why a run is eager. `None` means that it is lazy, `Flag` that `--eager` was given,
/// `Environment` that `ECO_JIT_EAGER` is `1`, and `Platform` that `lazyVerifiedHere` is
/// false.
enum class EagerReason { None, Flag, Environment, Platform };

/// Returns whether runs can be lazy on the platform this binary was built for. Where
/// they cannot, every run is eager.
bool lazyVerifiedHere();

/// Returns why a run with `options` is eager, or `None` if it is lazy. If several
/// reasons apply, `Platform` is given before `Flag`, and `Flag` before `Environment`.
EagerReason eagerReason(const Options &options);

/// A program that is ready to run: its MLIR has been lowered as far as is done before
/// the start, and the units needed at the start are linked, or all of them if the run
/// is eager.
///
/// `prepareProgram` makes one. It owns the engine, and with it the machine code. Once it has been
/// given to `runPreparedProgram` it must never be destroyed, because compile threads
/// and exit handlers use it until the process ends. It cannot be copied or moved.
struct PreparedProgram {
    /// Creates a record with no program in it.
    PreparedProgram();
    ~PreparedProgram();
    std::unique_ptr<jit::LinkedProgram> linked;
    /// The guest's `main`. Valid while `linked` exists, as is `initGlobals`.
    int64_t (*entry)() = nullptr;
    /// Sets up the guest's global values, which must be done before `entry` is called. Null if the
    /// guest has nothing to set up.
    void (*initGlobals)() = nullptr;
    bool lazy = false;
    unsigned compileThreads = 0;                         ///< The number of compile threads the engine has.
    /// The object cache, or null if the run has none. It is not owned by this record: it is never freed.
    cache::Cache *cache = nullptr;
    std::chrono::steady_clock::time_point preparedAt{};  ///< When the preparation ended.
};

/// Reads the file `options.inputPath` and prepares the program in it. Returns null if
/// that fails, after printing the reason on standard error.
///
/// With `options.deleteInput` the file is deleted as soon as it has been read, even if
/// a later step fails. A file that cannot be deleted gives only a warning.
///
/// `stats` receives the times of the preparation and of all later lowering. It may be
/// null. Otherwise it must last until the process ends, because compile threads keep
/// using it.
std::unique_ptr<PreparedProgram> prepareProgram(const Options &options, LoweringStats *stats);

/// Runs `program` and returns the guest's exit code, or `kHostFailureStatus`, after
/// printing the reason, if the guest's `main` could not be called.
///
/// It does not return if the guest ends the process, or if a unit that the guest needs
/// cannot be lowered or linked. In the second case the process ends with
/// `kHostFailureStatus`. The lowering report, if `stats` is not null, is printed when the
/// guest returns or calls `exit`, provided its `main` was reached.
///
/// Call it at most once in a process. `program`, and `stats` if it is not null, are kept
/// for the exit handlers and must last until the process ends. `stats` should be what
/// `prepareProgram` was given.
int runPreparedProgram(PreparedProgram &program, const Options &options, LoweringStats *stats);

/// Does all that `eco-run` does for the command line `argv`, and returns the status to
/// exit with.
///
/// Call it first in `main`, before any output. On Windows it does not return once the
/// program has been prepared, but ends the process itself. The prepared program is never
/// destroyed, so compile threads may still use it while the process exits.
int runTool(int argc, char **argv);

} // namespace eco::run

#endif // ECO_RUN_DRIVER_H
