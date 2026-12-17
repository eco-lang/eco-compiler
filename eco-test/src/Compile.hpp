//===- Compile.hpp - Running eco ----------------------------------------------===//
//
// eco-test never compiles anything itself: it runs the `eco` executable (plans/eco-0.3.0-elm-explorations-09-
// eco-test-front-end.md, Designs 3, 5 and 7), for
//   - `eco install` (a package project's dependencies, and `eco-test init`);
//   - the query `eco make --output=/dev/null --builddir=eco-test-query --exposed-types=exposed.json`, with no
//     mode flags (M14);
//   - the runner, `eco make --optimize --debug --output=bin/runner[.jar]` for the native and JVM targets, and
//     a dev-mode `eco make --output=bin/runner.js` for the JS target (M13).
// Every `eco make` gets `--local-package eco/test=<package>` and the user's `--local-package` options.
//
// Children are started with `Elm::platform::spawnChild` and no shell, so arguments with spaces pass
// unchanged. A captured child has both pipes drained at once by two threads, so a child that fills one
// pipe cannot block the other.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_TEST_COMPILE_H
#define ECO_TEST_COMPILE_H

#include "Cli.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Elm::EcoTest {

/**
 * How to run eco: the executable, its environment, and the packages every build links locally.
 */
struct EcoTool {
    std::string program;                     // The eco executable: a path, or a name looked up on PATH.
    std::optional<std::string> ecoHome;      // ECO_HOME for every run (--elm-home).
    std::filesystem::path testPackage;       // The eco/test package directory.
    std::vector<std::string> localPackages;  // The user's --local-package values, paths made absolute.
};

/**
 * How a child process ended, and what it wrote when its output was captured.
 */
struct ProcessResult {
    bool started = false;  // False when the program could not be started.
    std::string startError;  // Why it could not be started.
    bool exited = false;     // It ended with `exitCode`.
    int exitCode = 0;
    bool signaled = false;   // It was killed by `signal`.
    int signal = 0;
    std::string out;         // Its stdout, when captured.
    std::string err;         // Its stderr, when captured.

    // Tells whether the child ran and exited with code 0.
    bool succeeded() const { return started && exited && exitCode == 0; }

    // Describes how the child ended, for messages.
    std::string describe() const;
};

// Runs `program` with `args` in `cwd`, with `env` added to the inherited environment, its stdin the null
// device and its stdout and stderr captured, and waits for it.
ProcessResult runCaptured(const std::string& program, const std::vector<std::string>& args,
                          const std::filesystem::path& cwd,
                          const std::vector<std::pair<std::string, std::string>>& env);

// Runs `program` with `args` in `cwd`, with `env` added to the inherited environment and the standard streams
// inherited, and waits for it.
ProcessResult runInherited(const std::string& program, const std::vector<std::string>& args,
                           const std::filesystem::path& cwd,
                           const std::vector<std::pair<std::string, std::string>>& env);

// The environment additions for every eco run (ECO_HOME when --elm-home is given).
std::vector<std::pair<std::string, std::string>> ecoEnvironment(const EcoTool& eco);

// The `--local-package` arguments of every `eco make`: eco/test's, then the user's.
std::vector<std::string> localPackageArgs(const EcoTool& eco);

// The name of the query's output file and build directory, in the generated root.
inline constexpr const char* kExposedTypesFile = "exposed.json";
inline constexpr const char* kQueryBuildDir = "eco-test-query";

// The arguments of the `--exposed-types` query over `testFiles` (absolute paths).
std::vector<std::string> queryArgs(const EcoTool& eco, const std::vector<std::filesystem::path>& testFiles,
                                   RunConfig::Report report);

// The runner's output path, relative to the generated root, for `target`.
std::string runnerOutput(RunConfig::Target target);

// The arguments of the runner build for `target`.
std::vector<std::string> runnerBuildArgs(const EcoTool& eco, RunConfig::Target target, RunConfig::Report report);

// The arguments of `eco install` for `package`: `--yes`, and `--test` when `asTest`.
std::vector<std::string> installArgs(const std::string& package, bool asTest);

// Turns a `--local-package author/project=path` value into one whose path is absolute, from `cwd`.
std::string absoluteLocalPackage(const std::string& value, const std::filesystem::path& cwd);

} // namespace Elm::EcoTest

#endif // ECO_TEST_COMPILE_H
