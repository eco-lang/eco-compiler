//===- main.cpp - eco-test: elm-test-rs's command line, with eco --------------===//
//
// eco-test builds and runs the tests of an Elm project, using the `eco` compiler. `eco test` starts this program with
// the arguments that follow `test`. The command line follows that of elm-test-rs, another test runner for Elm.
//
// The work is done by other components, and this file calls them in order. Cli.hpp parses the command line,
// FrontEnd.hpp builds the tests into a program called the runner, and Supervisor.hpp runs that program and reports the
// results. `eco-test make` stops after the build, and `eco-test init` only prepares a project for testing. With
// `--watch` the build, and the run if there is one, are repeated each time Watch.hpp finds that the project's files
// have changed.
//
// The exit code is one of these:
//
//   0  Every test that was run passed, there was at least one, and nothing under 2 or 1 applies; or `make`, `init`, or
//      a request for help or the version succeeded.
//   2  The run was completed, but a test failed or was a todo, `Test.only` or `Test.skip` was found in use, the tests
//      are invalid, or no test was run. A use inside a test of an indexed suite (`Test.Indexed`) can go unnoticed.
//      `runSupervisor` gives the exact rules.
//   1  Anything else that eco-test reports: a wrong command line, no project or test file, a compile error, a run that
//      SIGINT or SIGTERM interrupted, whatever its results so far, or an error of eco-test's own.
//
//===----------------------------------------------------------------------===//

#include "Cli.hpp"
#include "FrontEnd.hpp"
#include "Supervisor.hpp"
#include "Watch.hpp"
#include "platform/PlatformPaths.hpp"

#include <chrono>
#include <cstdlib>
#include <ctime>
#include <iostream>
#include <system_error>

// `ECO_TEST_GETPID` names the platform's function that returns the id of the calling process.
#if defined(_WIN32)
#include <process.h>
#define ECO_TEST_GETPID _getpid
#else
#include <unistd.h>
#define ECO_TEST_GETPID getpid
#endif

using namespace Elm::EcoTest;
namespace fs = std::filesystem;

namespace {

/// Returns a name for a run's results directory: the local time to the second, then the process id. Two calls by one
/// process within the same second return the same name, which can happen under `--watch`.
std::string runStamp() {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
#if defined(_WIN32)
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    char buffer[32];
    std::strftime(buffer, sizeof buffer, "%Y%m%d-%H%M%S", &local);
    return std::string(buffer) + "-" + std::to_string(ECO_TEST_GETPID());
}

/// Builds the tests and, unless the subcommand is `make`, runs them. Returns the exit code: that of the build if it
/// failed, 0 after a successful `make`, and otherwise that of the run.
///
/// `eco` is the compiler to call, as `makeEcoTool` returns it when given the directory of the eco/test package.
/// Relative paths in `options` are taken from `context.cwd`.
int buildAndRun(const CliOptions& options, const EcoTool& eco, const FrontEndContext& context) {
    BuiltTests built;
    const int code = buildTests(options, eco, context, built);
    if (code != 0) {
        return code;
    }
    if (options.subcommand == Subcommand::Make) {
        return 0;
    }
    return runSupervisor(makeRunConfig(options, built, context, runStamp()));
}

} // namespace

/// Carries out the command line and returns the exit code, as the comment at the top of this file sets out.
///
/// Once a watch has begun, it returns only after a run that SIGINT or SIGTERM interrupted. A failed build or run does
/// not end the watch. eco-test installs no handler for these signals while it builds or waits for a change, so by
/// default they end the process. The files and directories to watch are chosen once, before the first build, as
/// `watchRoots` describes. A source directory that `elm.json` gains later is not added to them.
int main(int argc, char** argv) {
    std::vector<std::string> args(argv + 1, argv + argc);
    const CliEnvironment environment = CliEnvironment::current();
    const CliOutcome outcome = parseCommandLine(args, environment);
    if (!outcome.proceed) {
        std::cout << outcome.out;
        std::cerr << outcome.err;
        return outcome.exitCode;
    }
    const CliOptions& options = outcome.options;

    std::error_code ec;
    FrontEndContext context;
    context.cwd = fs::current_path(ec);
    context.exeDir = eco::platform::currentExecutableDir();
    context.getenv = environment.getenv;

    if (options.subcommand == Subcommand::Init) {
        return runInit(options, makeEcoTool(options, context, fs::path()), context);
    }

    fs::path package;
    std::string error;
    if (!findTestPackage(context, package, error)) {
        std::cerr << "eco-test: " << error << "\n";
        return 1;
    }
    const EcoTool eco = makeEcoTool(options, context, package);
    if (!options.watch) {
        return buildAndRun(options, eco, context);
    }
    const std::vector<fs::path> roots = watchRoots(options, context);
    // Taken before the build, so that an edit made during the build or the run is noticed too.
    Snapshot snapshot = takeSnapshot(roots);
    for (;;) {
        const int code = buildAndRun(options, eco, context);
        if (supervisorInterrupted()) {
            return code;
        }
        std::cerr << "\neco-test: watching for changes (Ctrl-C to stop)...\n";
        snapshot = waitForChange(roots, snapshot);
        std::cerr << "\n";
    }
}
