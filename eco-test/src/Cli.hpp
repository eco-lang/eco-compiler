//===- Cli.hpp - eco-test's command line ------------------------------------===//
//
// eco-test builds and runs the tests of an Elm project. This component reads its command line, which follows that of
// elm-test-rs, another test runner for Elm, so that eco-test can be used in its place. It recognises a few of
// elm-test-rs's subcommands and options that it does not provide, so that it can say so, and adds options of its own.
//
// A command line passes through two forms:
//
//   - `CliOptions` is the command line as parsed: a subcommand (`run` when none is named) and its settings.
//   - `RunConfig` is what the supervisor, the part of eco-test that starts the worker processes and collects
//     their results, needs for one run. The front end fills it in from the options once the tests are built.
//
// Environment variables, whether stdout is a terminal, the default seed and the number of hardware threads reach the
// parser in a `CliEnvironment`, so a test can supply fixed values. Parsing neither prints nor exits: help, the version
// and errors come back as text and an exit code for the caller to use. A usage error has exit code 1, because 2 is kept
// for what the tests themselves give rise to, such as a failure.
//
// Every test has a numeric id. A set of ids is held as half-open ranges `[first, second)`, while the
// `--only-id` option takes inclusive ones, so `3-5` on the command line is `{3, 6}` here.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_TEST_CLI_H
#define ECO_TEST_CLI_H

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Elm::EcoTest {

/// The settings of one run of a built test runner, as the supervisor takes them.
///
/// `runner` and `resultsDir` are to be absolute, because the workers use them and run in `generatedRoot`, not in the
/// directory eco-test was started from. Nothing checks this.
struct RunConfig {
    std::filesystem::path generatedRoot;  ///< `<project>/elm-stuff/eco-test`.
    std::filesystem::path runner;         ///< The built runner: `bin/runner`, `bin/runner.jar` or `bin/runner.js`.
    std::filesystem::path resultsDir;     ///< Where the run's files go.
    /// The back end that `runner` was compiled with, which decides how a worker is started.
    enum class Target { Native, Jvm, Js } target = Target::Native;
    uint32_t seed = 0;                    ///< The initial seed of the fuzz tests' random values.
    uint32_t fuzz = 100;                  ///< Runs of a fuzz test that does not set its own number, at least 1.
    unsigned workers = 1;                 ///< The number of worker processes, at least 1.
    /// Text that a test's description, or that of a `describe` around it, must contain for the test to run. No
    /// value means no filter. Tests selected with `Test.only` run whether or not they contain it.
    std::optional<std::string> filter;
    /// The format in which results are printed on stdout. The first two are one format, with and without colour.
    enum class Report { ConsoleColor, ConsoleNoColor, ConsoleDebug, Json, Junit, Exercism } report =
        Report::ConsoleNoColor;
    int verbosity = 0;                    ///< The number of times `-v` was given.
    /// Ask for full records of all tests. When false, `report` and `verbosity` may still call for them.
    bool recordAll = false;
    bool keepResults = false;             ///< Keep `resultsDir` even when the run ends with exit code 0.
    /// The per-test timeout; 0 means none. It limits how long a busy worker may go without being seen to start
    /// another test or change phase.
    double timeoutSeconds = 0;
    /// The ids to run, as half-open ranges, sorted and disjoint. No ranges means every id, not none.
    std::vector<std::pair<uint64_t, uint64_t>> onlyIds;
    std::vector<std::string> globs;       ///< The paths and globs on the command line, as given, for the JSON report.
    std::vector<std::string> paths;       ///< The absolute paths of the test files found, for the JSON report.
};

/// What a command line asks eco-test to do.
enum class Subcommand {
    Run,      ///< Build the tests and run them. The default.
    Init,     ///< Add elm-explorations/test and a first `tests/Tests.elm`.
    Make,     ///< Build the tests without running them.
    Install,  ///< Not provided. Parsing never gives options to act on for it.
};

/// The settings given on a command line, with a default for each one that was not.
///
/// Paths are kept as given and may be relative to the working directory. The members of a group belong to the
/// subcommands in its heading. For any other subcommand they keep their defaults, `report` excepted: its colour is
/// always resolved.
struct CliOptions {
    Subcommand subcommand = Subcommand::Run;

    // ========== Global ==========
    std::string project = ".";               ///< Where the search for elm.json starts; it goes on upwards.
    std::optional<std::string> compiler;     ///< The eco executable. No value: the front end looks for one.
    std::optional<std::string> elmHome;      ///< The package cache, passed to eco as `ECO_HOME`. No value: not passed.
    bool offline = false;                    ///< Accepted; its only effect is to rule out `--dependencies`.
    int verbosity = 0;                       ///< The number of times `-v` was given.
    std::vector<std::string> localPackages;  ///< Each `author/project=path`, in the order given.

    // ========== make and run ==========
    bool watch = false;                         ///< After a change in a watched project file, repeat the command.
    bool dependenciesNewest = false;            ///< Accepted; its only effect is to rule out `--offline`.
    RunConfig::Report report = RunConfig::Report::ConsoleNoColor;  ///< For `console`, colour is already decided.
    RunConfig::Target target = RunConfig::Target::Native;
    std::vector<std::string> testArgs;          ///< Paths and globs. Empty: `.elm` files under `tests`.

    // ========== run ==========
    uint32_t seed = 0;                          ///< Without `--seed`, `CliEnvironment::defaultSeed`.
    uint32_t fuzz = 100;                        ///< As `RunConfig::fuzz`.
    unsigned workers = 1;                       ///< Without `--workers`, the hardware threads, or 1 if unknown.
    std::optional<std::string> filter;          ///< As `RunConfig::filter`.
    bool recordAll = false;                     ///< As `RunConfig::recordAll`.
    std::vector<std::pair<uint64_t, uint64_t>> onlyIds;  ///< As `RunConfig::onlyIds`.
    double timeoutSeconds = 0;                  ///< As `RunConfig::timeoutSeconds`.
    /// Where the run's files go. No value: a directory in `elm-stuff/eco-test/results`, named by the local time and the
    /// process id.
    std::optional<std::string> resultsDir;
    bool keepResults = false;                   ///< As `RunConfig::keepResults`.

    // ========== install ==========
    std::vector<std::string> installPackages;   ///< Empty in every `CliOutcome`, since `install` is refused.
};

/// What parsing needs to know about the process, supplied as values so that a test can choose them.
struct CliEnvironment {
    /// Returns the value of an environment variable, or nothing if it is not set. It must hold a callable:
    /// `consoleColor` calls it without a check.
    std::function<std::optional<std::string>(const std::string&)> getenv;
    bool stdoutIsTerminal = false;
    uint32_t defaultSeed = 0;      ///< The seed of a command line without `--seed`.
    unsigned hardwareThreads = 0;  ///< 0 when unknown.

    /// Describes the running process. The seed is the low 32 bits of the clock's time in nanoseconds, and
    /// `getenv` reads the environment as it is when called.
    static CliEnvironment current();
};

/// The result of parsing: either options to act on, or text to print and an exit code.
///
/// `proceed` says which. When it is true only `options` has a meaning, and when it is false only the other members do.
struct CliOutcome {
    bool proceed = false;
    int exitCode = 0;      ///< 0 for help and the version, 1 for an error.
    std::string out;       ///< Text for stdout.
    std::string err;       ///< Text for stderr.
    CliOptions options;
};

/// Parses `args`, the command line without the program name. The first positional argument selects the subcommand if it
/// is the name of one, even after `--`, which ends the options.
///
/// An unknown option, a missing value or a value given to an option that takes none is an error at once, even next
/// to `--help`. Otherwise `--help` and `--version` are answered before the remaining options are checked, so they
/// succeed even if one of those has a bad value or does not belong to the subcommand. `--help` wins over `--version`.
///
/// The subcommands `help` and `completions` are dealt with before either. `help` gives the help text of the subcommand
/// named after it, which may be `run`, `init`, `make` or `install`, or that of `run` if nothing is named. Any other
/// name is an error. `completions` is refused. `install`, and `--deno` for `run`, are refused with a message that names
/// what to use instead, unless `--help`, `--version` or another error comes first.
CliOutcome parseCommandLine(const std::vector<std::string>& args, const CliEnvironment& env);

/// Returns whether the `console` report is to be in colour. The first of these rules that applies decides:
///
/// 1. `CLICOLOR_FORCE` set to anything but `0`, the empty string included: colour.
/// 2. `NO_COLOR` set, to any value: no colour.
/// 3. Stdout is not a terminal: no colour.
/// 4. `CLICOLOR` set to `0`: no colour.
/// 5. Otherwise: colour.
bool consoleColor(const CliEnvironment& env);

/// Adds the ids in `text`, an `--only-id` value, to the half-open ranges in `out`, and normalizes `out` as
/// `normalizeRanges` does. `text` holds ids and inclusive ranges `a-b`, separated by commas.
///
/// Returns false with `error` set when `text` is malformed, which includes an empty item and a range that ends before
/// it starts. `out` may then hold the ranges before the bad item, not normalized.
bool parseOnlyIds(const std::string& text, std::vector<std::pair<uint64_t, uint64_t>>& out, std::string& error);

/// Sorts the half-open `ranges`, drops the empty ones, and merges those that overlap or touch.
void normalizeRanges(std::vector<std::pair<uint64_t, uint64_t>>& ranges);

/// Returns the help text of `subcommand`, headed by the name and version of eco-test.
std::string helpText(Subcommand subcommand);

/// Returns the version eco-test reports, which is the one the build gives it: eco's own.
std::string versionString();

} // namespace Elm::EcoTest

#endif // ECO_TEST_CLI_H
