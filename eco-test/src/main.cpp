//===- main.cpp - eco-test: elm-test-rs's command line, with eco --------------===//
//
// eco-test runs the tests of an Elm project with eco (plans/eco-0.3.0-elm-explorations.md, Part 3). It takes
// elm-test-rs's command line (Cli.hpp), builds the tests into a runner (FrontEnd.hpp) and hands the runner to
// the supervisor (Supervisor.hpp). `eco test ...` runs `eco-test ...`.
//
// Exit codes: 0 when every test passed; 2 for a failure, a todo, `only`/`skip`, invalid tests or no tests;
// 1 for a usage error, a compile error, no test file, or a tool error.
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

// Returns a name for a run's results directory: the local time and the process id.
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

// Builds the tests and, for `run`, runs them. Returns the exit code.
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
    Snapshot snapshot = takeSnapshot(roots);
    for (;;) {
        const int code = buildAndRun(options, eco, context);
        if (supervisorInterrupted()) {
            return code;  // Ctrl-C ends the watch too.
        }
        std::cerr << "\neco-test: watching for changes (Ctrl-C to stop)...\n";
        snapshot = waitForChange(roots, snapshot);
        std::cerr << "\n";
    }
}
