//===- FrontEnd.hpp - From a command line to a built runner -----------------===//
//
// The front end of eco-test (plans/eco-0.3.0-elm-explorations-09-eco-test-front-end.md): it finds the project,
// writes the generated tests project, finds the test files, asks eco which of their exposed values are tests,
// writes `Runner.elm` and builds it. `init` lives here too. What happens to the built runner is the
// supervisor's (Supervisor.hpp).
//
// Messages go to stderr; a failure returns exit code 1, as elm-test-rs gives for a compile error, a missing
// test file or a tool error.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_TEST_FRONT_END_H
#define ECO_TEST_FRONT_END_H

#include "Cli.hpp"
#include "Compile.hpp"
#include "Discover.hpp"

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace Elm::EcoTest {

/**
 * What the front end needs from the process.
 */
struct FrontEndContext {
    std::filesystem::path cwd;     // The working directory eco-test was started in.
    std::filesystem::path exeDir;  // The directory of the eco-test executable, or empty.
    std::function<std::optional<std::string>(const std::string&)> getenv;  // Reads an environment variable.
};

/**
 * The result of a successful build of the tests.
 */
struct BuiltTests {
    std::filesystem::path projectRoot;    // The directory of the project's elm.json.
    std::filesystem::path generatedRoot;  // `<projectRoot>/elm-stuff/eco-test`.
    std::filesystem::path runner;         // The built runner, absolute.
    std::vector<TestFile> files;          // The test files.
    std::vector<ExposedTest> tests;       // The exposed tests the runner runs.
};

// Returns the eco executable to run, in this order: --compiler (a relative path made absolute from the working
// directory), $ECO, `eco` next to eco-test, the build tree's eco (ECO_TEST_DEV_ECO, when it exists), and
// `eco` looked up on PATH.
std::string findEco(const CliOptions& options, const FrontEndContext& context);

// Finds the eco/test package directory: $ECO_TEST_PACKAGE, `<exe dir>/../share/eco/test/package`, then the
// source tree's (ECO_TEST_DEV_PACKAGE). Returns false with `error` listing where it looked when none holds an
// elm.json.
bool findTestPackage(const FrontEndContext& context, std::filesystem::path& out, std::string& error);

// Builds the `EcoTool` for `options`: the eco executable, ECO_HOME and the absolute local packages.
EcoTool makeEcoTool(const CliOptions& options, const FrontEndContext& context, const std::filesystem::path& package);

// Builds the tests as `options` says, into `out`. Returns 0, or 1 after printing why it failed.
int buildTests(const CliOptions& options, const EcoTool& eco, const FrontEndContext& context, BuiltTests& out);

// Makes the supervisor's configuration for a built runner. `stamp` names the default results directory.
RunConfig makeRunConfig(const CliOptions& options, const BuiltTests& built, const FrontEndContext& context,
                        const std::string& stamp);

// Runs `eco-test init`: adds elm-explorations/test to the project's test dependencies with `eco install` and
// writes `tests/Tests.elm` when it is missing. Returns the exit code.
int runInit(const CliOptions& options, const EcoTool& eco, const FrontEndContext& context);

// Returns the files and directories `--watch` polls for the project `options` names: elm.json, the source
// directories and tests/. Falls back to the working directory when there is no project.
std::vector<std::filesystem::path> watchRoots(const CliOptions& options, const FrontEndContext& context);

} // namespace Elm::EcoTest

#endif // ECO_TEST_FRONT_END_H
