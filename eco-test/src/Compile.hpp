//===- Compile.hpp - Running eco ----------------------------------------------===//
//
// eco-test has to compile an Elm project's tests before it can run them, and it leaves that to the `eco` executable.
// This component knows how `eco` is called: the arguments of each call eco-test makes, and how to start the process,
// wait for it and collect what it writes. When to make a call, and in which directory, is for the caller to decide.
//
// There are three kinds of call. The two `eco make` calls are made for the generated root, the directory of the Elm
// application that eco-test generates to build the tests in, and some paths in their arguments are relative to it.
//
//   - `eco install` adds a package to the `elm.json` of the project it runs in.
//   - The *query* is an `eco make` of the test files that keeps no program. It writes a JSON file that lists the values
//     each test module exposes, with their types, from which eco-test can tell which of them are tests.
//   - The *runner build* is an `eco make` of the generated main module, which gives the program that runs the tests: a
//     native executable, a jar or a JavaScript file.
//
// `eco make` uses `--optimize --debug` together to mean an optimized build in which the `Debug` module is allowed, as
// tests may use it. It accepts the pair only for native, jar and MLIR output, so the query and a JavaScript runner are
// built with neither flag, which allows `Debug` too.
//
// No shell interprets the arguments, so one that contains spaces or quotes reaches `eco` as it is.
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

/// The settings for eco-test's calls of `eco`: the executable, its package cache, and, for `eco make` only, the
/// packages it is to take from local directories.
///
/// The paths should be absolute, since `eco` may run in another directory than eco-test. Nothing here checks that.
struct EcoTool {
    std::string program;                     ///< A path, or a bare name to be searched for on `PATH`.
    std::optional<std::string> ecoHome;      ///< The `ECO_HOME` to give `eco`. No value: it inherits eco-test's.
    std::filesystem::path testPackage;       ///< The directory of the eco/test package.
    std::vector<std::string> localPackages;  ///< The user's `--local-package` values, each `author/project=path`.
};

/// How a child process ended, and what it wrote if its output was captured.
///
/// If `started` is false, only `startError` has a meaning. Otherwise `exited`, `exitCode`, `signaled` and `signal` have
/// the meanings of `exited`, `code`, `signaled` and `signal` in `platform::ChildExit`.
struct ProcessResult {
    bool started = false;    ///< A child was started. It may still have failed to run the program.
    std::string startError;  ///< The system's message for the error. Empty if the child was started.
    bool exited = false;
    int exitCode = 0;
    bool signaled = false;
    int signal = 0;          ///< On Windows this is not a signal number.
    std::string out;         ///< What the child wrote to stdout. Empty if it was not captured.
    std::string err;         ///< What the child wrote to stderr. Empty if it was not captured.

    /// Returns whether this records a child that was started and ended normally with exit code 0.
    bool succeeded() const { return started && exited && exitCode == 0; }

    /// Returns a phrase for messages that says how the child ended, as recorded here, or why it was not started. It has
    /// no subject and no full stop, as in `exited with code 1`.
    std::string describe() const;
};

/// Runs `program` with `args` in the directory `cwd`, waits for it to end, and returns how it ended and what it wrote
/// to stdout and stderr. Its stdin is the null device.
///
/// The child gets eco-test's environment, with the pairs in `env` added or replacing variables of the same name. `cwd`
/// must not be empty. How `program` is found is described in `platform/Spawn.hpp`.
///
/// Both output streams are read to their end, so a process that the child leaves running with one of them open delays
/// the return. An error while reading a stream is not reported: the text is then what was read before it.
ProcessResult runCaptured(const std::string& program, const std::vector<std::string>& args,
                          const std::filesystem::path& cwd,
                          const std::vector<std::pair<std::string, std::string>>& env);

/// Runs `program` as `runCaptured` does, but with eco-test's own stdin, stdout and stderr. `out` and `err` of the
/// result are empty. The call returns when the child itself has ended.
ProcessResult runInherited(const std::string& program, const std::vector<std::string>& args,
                           const std::filesystem::path& cwd,
                           const std::vector<std::pair<std::string, std::string>>& env);

/// Returns the environment variables to add when running `eco`: `ECO_HOME` if `eco.ecoHome` has a value, else none.
std::vector<std::pair<std::string, std::string>> ecoEnvironment(const EcoTool& eco);

/// Returns the `--local-package` arguments for `eco make`: the one for eco/test, then the user's in the order given.
/// Each names a package and the directory to take it from. If several name the same package, `eco` uses the first, so
/// the user's cannot replace the one for eco/test.
std::vector<std::string> localPackageArgs(const EcoTool& eco);

/// The name of the file the query writes, in the directory it runs in.
inline constexpr const char* kExposedTypesFile = "exposed.json";
/// The query's `--builddir`, a name for a directory that `eco` keeps inside its own `eco-stuff` directory. The runner
/// build passes no `--builddir` and so uses another directory, which keeps the two from sharing what `eco` caches in
/// `eco-stuff`. Compiled packages are cached elsewhere and can be shared.
inline constexpr const char* kQueryBuildDir = "eco-test-query";

/// Returns the arguments of the query over `testFiles`, whose paths should be absolute. It writes its answer to
/// `kExposedTypesFile` in the directory it runs in, which should be the generated root.
///
/// If `report` is `Json`, `eco` is asked to report compile errors as JSON. Any other value leaves its reports as they
/// are.
std::vector<std::string> queryArgs(const EcoTool& eco, const std::vector<std::filesystem::path>& testFiles,
                                   RunConfig::Report report);

/// Returns the path of the built runner for `target`, relative to the generated root. `eco` decides what to generate by
/// the ending of this name: `.jar`, `.js`, or none for a native executable.
std::string runnerOutput(RunConfig::Target target);

/// Returns the arguments of the runner build for `target`, which must run in the generated root. It compiles
/// `src/Runner.elm` there to the path `runnerOutput` gives. `report` is treated as by `queryArgs`.
std::vector<std::string> runnerBuildArgs(const EcoTool& eco, RunConfig::Target target, RunConfig::Report report);

/// Returns the arguments of an `eco install` of `package`, a name such as `elm/json`, that does not ask for
/// confirmation. If `asTest` is true the package is added as a test dependency. There are no `--local-package`
/// arguments among them.
std::vector<std::string> installArgs(const std::string& package, bool asTest);

/// Returns the `--local-package` value `value`, which has the form `author/project=path`, with a relative path joined
/// to `cwd` by the `/` operator of `std::filesystem::path`.
///
/// `.` and `..` are resolved in the text of the path, without regard to symbolic links. A value without `=` is returned
/// unchanged.
std::string absoluteLocalPackage(const std::string& value, const std::filesystem::path& cwd);

} // namespace Elm::EcoTest

#endif // ECO_TEST_COMPILE_H
