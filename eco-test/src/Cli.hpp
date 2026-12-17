//===- Cli.hpp - eco-test's command line ------------------------------------===//
//
// eco-test takes elm-test-rs's command line (the fetched 3.0.1 binary and the 3.2.0 source agree on it, except
// that 3.0.1 has a `help` subcommand and no `completions`), plus options of its own. The subcommands are
// `run` (the default), `init`, `make` and `install`, and `help`. plans/eco-0.3.0-elm-explorations-09-eco-
// test-front-end.md, Design 2, has the table of every option and what it means here.
//
// Parsing is pure: everything it needs from the process (environment variables, whether stdout is a
// terminal, the clock, the number of hardware threads) comes in a `CliEnvironment`, so the unit tests drive
// it with fixed values. It never exits: a `--help`, a `--version`, a usage error or an unsupported
// subcommand comes back as text and an exit code for `main` to print.
//
// The result of a successful parse is a `CliOptions`. Once the front end has built the runner, it turns the
// options into the `RunConfig` that the supervisor (plan 11) takes.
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

/**
 * Everything the supervisor needs to run a built runner (the contract with plan 11).
 *
 * `onlyIds` holds half-open id ranges `[first, second)`, sorted and disjoint; empty means every id. `globs`
 * are the test arguments as given and `paths` the test files they named, for the JSON reporter's `runStart`.
 */
struct RunConfig {
    std::filesystem::path generatedRoot;  // `<project>/elm-stuff/eco-test`.
    std::filesystem::path runner;         // The built runner: `bin/runner`, `bin/runner.jar` or `bin/runner.js`.
    std::filesystem::path resultsDir;     // Where the run's files go.
    enum class Target { Native, Jvm, Js } target = Target::Native;
    uint32_t seed = 0;                    // The initial random seed.
    uint32_t fuzz = 100;                  // Runs per fuzz test, at least 1.
    unsigned workers = 1;                 // Worker processes, at least 1.
    std::optional<std::string> filter;    // Keep only tests whose description contains this.
    enum class Report { ConsoleColor, ConsoleNoColor, ConsoleDebug, Json, Junit, Exercism } report =
        Report::ConsoleNoColor;
    int verbosity = 0;                    // The number of `-v`.
    bool recordAll = false;               // A full record for every test, not only the failing ones.
    bool keepResults = false;             // Keep the results directory after a run with no failure.
    double timeoutSeconds = 0;            // Per-test timeout; 0 means none.
    std::vector<std::pair<uint64_t, uint64_t>> onlyIds;  // Half-open id ranges; empty means all.
    std::vector<std::string> globs;       // The test arguments as given.
    std::vector<std::string> paths;       // The test files, absolute.
};

/**
 * The subcommand a command line selects.
 */
enum class Subcommand {
    Run,      // Build the tests and run them (the default).
    Init,     // Add elm-explorations/test and a first tests/Tests.elm.
    Make,     // Build the tests without running them.
    Install,  // Not provided: points to `eco install --test`.
};

/**
 * A parsed command line. Relative paths are kept as given; the front end resolves them against the
 * working directory.
 */
struct CliOptions {
    Subcommand subcommand = Subcommand::Run;

    // ========== Global ==========
    std::string project = ".";               // Where to start looking for elm.json.
    std::optional<std::string> compiler;     // The eco executable (--compiler).
    std::optional<std::string> elmHome;      // eco's package cache home, passed as ECO_HOME (--elm-home).
    bool offline = false;                    // Accepted; eco-test makes no network call itself.
    int verbosity = 0;                       // The number of -v.
    std::vector<std::string> localPackages;  // --local-package author/project=path, in order.

    // ========== make and run ==========
    bool watch = false;                         // Rerun on changes.
    bool dependenciesNewest = false;            // --dependencies newest was given.
    RunConfig::Report report = RunConfig::Report::ConsoleNoColor;  // Console resolved to colour or not.
    RunConfig::Target target = RunConfig::Target::Native;
    std::vector<std::string> testArgs;          // [PATH or GLOB]...

    // ========== run ==========
    uint32_t seed = 0;                          // --seed, or the default drawn from the clock.
    uint32_t fuzz = 100;                        // --fuzz.
    unsigned workers = 1;                       // --workers, or the default from the hardware.
    std::optional<std::string> filter;          // --filter.
    bool recordAll = false;                     // --record-all.
    std::vector<std::pair<uint64_t, uint64_t>> onlyIds;  // --only-id, as sorted disjoint half-open ranges.
    double timeoutSeconds = 0;                  // --timeout.
    std::optional<std::string> resultsDir;      // --results-dir.
    bool keepResults = false;                   // --keep-results.

    // ========== install ==========
    std::vector<std::string> installPackages;   // The packages named to `install`.
};

/**
 * What the parser needs from the process, so that it stays pure.
 */
struct CliEnvironment {
    std::function<std::optional<std::string>(const std::string&)> getenv;  // Reads an environment variable.
    bool stdoutIsTerminal = false;                                         // Whether stdout is a terminal.
    uint32_t defaultSeed = 0;                                              // The seed when --seed is absent.
    unsigned hardwareThreads = 0;                                          // 0 when unknown.

    // Returns the running process's environment, terminal, clock and thread count.
    static CliEnvironment current();
};

/**
 * The result of parsing: either options to act on, or text to print and an exit code.
 */
struct CliOutcome {
    bool proceed = false;  // True when `options` is to be acted on.
    int exitCode = 0;      // When not proceeding: 0 for help and version, 1 for an error.
    std::string out;       // When not proceeding: text for stdout.
    std::string err;       // When not proceeding: text for stderr.
    CliOptions options;    // When proceeding: the parsed options.
};

// Parses `args` (without the program name).
CliOutcome parseCommandLine(const std::vector<std::string>& args, const CliEnvironment& env);

// Returns whether `console` output is in colour, by elm-test-rs's `console_color_mode` rules: CLICOLOR_FORCE
// (set and not "0") forces colour; else NO_COLOR (set) turns it off; else no colour when stdout is not a
// terminal; else CLICOLOR "0" turns it off; else colour.
bool consoleColor(const CliEnvironment& env);

// Parses an `--only-id` value: comma-separated ids and inclusive `a-b` ranges, into half-open ranges.
// Returns false with `error` set on a malformed value.
bool parseOnlyIds(const std::string& text, std::vector<std::pair<uint64_t, uint64_t>>& out, std::string& error);

// Sorts half-open ranges and merges the ones that overlap or touch.
void normalizeRanges(std::vector<std::pair<uint64_t, uint64_t>>& ranges);

// Returns the help text of `subcommand`.
std::string helpText(Subcommand subcommand);

// The version eco-test reports: eco's.
std::string versionString();

} // namespace Elm::EcoTest

#endif // ECO_TEST_CLI_H
