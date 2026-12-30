//===- FrontEnd.hpp - From a command line to a built runner -----------------===//
//
// Before eco-test can run a project's tests, it has to build a program that contains them. This component does that: it
// goes from a parsed command line to a built program, called the *runner*. Running it is the supervisor's work
// (Supervisor.hpp).
//
// The build does not take place in the user's project but in an application that eco-test generates in a directory
// below it, the *generated root*. Project.hpp says why, and how that application is made. `buildTests` takes these
// steps, and stops at the first that fails:
//
//   1. Find the project and read its `elm.json`.
//   2. Write the `elm.json` of the generated application. A package gives only ranges for its dependencies, so exact
//      versions are first chosen by running `eco install` in a scratch application, unless the one left by the
//      previous choice was completed for the same `elm.json`.
//   3. Find the test files, and have `eco` compile them and list what they expose, with types. The tests are picked out
//      of that list.
//   4. Write `Runner.elm`, the main module that names each test, and have `eco` build the runner from it.
//
// The parts of these steps are in Project.hpp, Discover.hpp, Generate.hpp and Compile.hpp. This component puts them in
// order, runs `eco`, and reports errors. It also finds `eco` and the eco/test package, which the runner is written
// against, carries out `eco-test init`, and chooses what `--watch` looks at.
//
// `buildTests` and `runInit` print an error to stderr and return exit code 1 for it.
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

/// What the front end needs to know about the running process.
struct FrontEndContext {
    std::filesystem::path cwd;     ///< The directory relative paths are taken from. It should be absolute.
    /// The directory of the eco-test executable, which should be absolute. Empty if it is not known.
    std::filesystem::path exeDir;
    /// Returns the value of an environment variable, or nothing if it is not set. It must hold a callable, since it is
    /// called without a check.
    std::function<std::optional<std::string>(const std::string&)> getenv;
};

/// The result of a successful build of the tests: the runner, and what went into it.
struct BuiltTests {
    std::filesystem::path projectRoot;    ///< The directory of the project's `elm.json`.
    std::filesystem::path generatedRoot;  ///< `<projectRoot>/elm-stuff/eco-test`.
    std::filesystem::path runner;         ///< The absolute path of the built runner, in `generatedRoot`.
    std::vector<TestFile> files;
    std::vector<ExposedTest> tests;       ///< The tests `files` expose. May be empty.
};

/// Returns the `eco` executable to run, as a path or as a bare name to be searched for on `PATH`. It is the first of
/// these that applies:
///
/// 1. The value of `--compiler`.
/// 2. The environment variable `ECO`, unless it is empty.
/// 3. `eco`, or `eco.exe` on Windows, in the directory of the eco-test executable, if there is such a file.
/// 4. The path compiled in as `ECO_TEST_DEV_ECO`, if eco-test was built with one and the file exists.
/// 5. The bare name `eco`.
///
/// In the first two, a value with a directory part is made absolute from `context.cwd`, because `eco` is run in other
/// directories, and a bare name is returned as it is. Whether such a value names an executable is not checked.
std::string findEco(const CliOptions& options, const FrontEndContext& context);

/// Finds the directory of the eco/test package and sets `out` to it. Returns false if it is not found, with `out`
/// unchanged and a message in `error` that lists the directories tried.
///
/// If the environment variable `ECO_TEST_PACKAGE` is set and not empty, only the directory it names is tried, taken
/// from `context.cwd` if it is relative. Otherwise `../share/eco/test/package` is tried, relative to the directory of
/// the eco-test executable if that is known, and then the path compiled in as `ECO_TEST_DEV_PACKAGE`, if any. A
/// directory is accepted if it holds an `elm.json`, which is not read here.
bool findTestPackage(const FrontEndContext& context, std::filesystem::path& out, std::string& error);

/// Returns the settings for calling `eco` as `options` asks, with the executable that `findEco` gives. A relative
/// `options.elmHome` or local package path is made absolute from `context.cwd`. An `ECO_HOME` in the environment is not
/// looked at. `package` is the directory of the eco/test package and is used as it is. It may be empty if the result is
/// only for `runInit`.
EcoTool makeEcoTool(const CliOptions& options, const FrontEndContext& context, const std::filesystem::path& package);

/// Builds the runner for the project in or above `options.project`, from the test files that `options.testArgs` selects
/// (see `collectTestFiles`), and describes it in `out`. Returns 0, or 1 after printing why it failed, with `out`
/// unchanged.
///
/// The project must list elm-explorations/test as a direct dependency or a direct test dependency, in a version that
/// `checkTestFramework` accepts. The packages that eco/test depends on must be among its dependencies too, direct or
/// indirect. For a package, both are checked on the versions chosen for it, which must also lie in its ranges. It is an
/// error if no test file is found. Test files that expose no tests are not an error: the runner is then built without
/// any.
///
/// What `eco` prints is shown only if `eco` fails or `-v` was given.
int buildTests(const CliOptions& options, const EcoTool& eco, const FrontEndContext& context, BuiltTests& out);

/// Returns the supervisor's configuration for running `built`, the result of a successful `buildTests`, with the
/// settings in `options`.
///
/// The results directory is the one in `options`, taken from `context.cwd` if it is relative. If `options` has none, it
/// is the directory `results/<stamp>` in the generated root, so `stamp` should differ between runs. It is not created
/// here.
RunConfig makeRunConfig(const CliOptions& options, const BuiltTests& built, const FrontEndContext& context,
                        const std::string& stamp);

/// Carries out `eco-test init` for the project in or above `options.project`: runs `eco install` to add
/// elm-explorations/test to its test dependencies, and then writes an example `tests/Tests.elm`, unless something of
/// that name exists. Returns the exit code, which is 0 in that case too, and 1 after printing an error.
///
/// `eco install` does not ask for confirmation. It uses eco-test's own stdin, stdout and stderr. If the example cannot
/// be written, the dependency stays added. Of `eco`, only `program` and `ecoHome` are used.
int runInit(const CliOptions& options, const EcoTool& eco, const FrontEndContext& context);

/// Returns the files and directories that `--watch` looks at for changes: the `elm.json` of the project in or above
/// `options.project`, its source directories and its `tests` directory. If no project is found, the result is
/// `context.cwd` alone.
///
/// The source directories are those an application's `elm.json` lists at the time of the call, or `src` for a package.
/// They are left out if `elm.json` cannot be read or parsed. The paths need not exist, and `tests` is there twice if
/// the project lists it as a source directory.
std::vector<std::filesystem::path> watchRoots(const CliOptions& options, const FrontEndContext& context);

} // namespace Elm::EcoTest

#endif // ECO_TEST_FRONT_END_H
