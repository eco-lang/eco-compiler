//===- Supervisor.hpp - Running a built runner ---------------------------------===//
//
// A test can crash or hang the process that runs it. eco-test therefore runs a project's tests in child processes, the
// workers, and this component is the supervisor that looks after them. It starts the workers, gives each a range of
// tests at a time, collects the results, and starts another worker in place of one that dies with work left, so that a
// bad test normally costs one result and not the run.
//
// The input is a `RunConfig` (Cli.hpp), which names a test runner that has already been built. The outcome is a report
// (Report.hpp), a results directory (Results.hpp) and an exit code.
//
// Results are not kept in memory. They go to files or to the report as they arrive, so the number of tests in a run is
// not limited by the supervisor's memory.
//
// A process may make several runs, one after another. Two at the same time are not supported, because the record of
// an interrupt and the signal handlers belong to the process. The only thing kept from one run to the next is whether
// the last one was interrupted.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_TEST_SUPERVISOR_H
#define ECO_TEST_SUPERVISOR_H

#include "Cli.hpp"
#include "platform/Spawn.hpp"

#include <optional>

namespace Elm::EcoTest {

/// Runs the tests of the runner `config.runner` as `config` says, prints the report on stdout and the supervisor's own
/// messages on stderr, and returns eco-test's exit code:
///
///   0  There was at least one result, every result was a pass, and nothing listed under 2 or 1 applies.
///   2  A test failed, was a todo, crashed or timed out; the workers reported that `Test.only` or `Test.skip` was used;
///      the tests are invalid; or there were no results. A test of an indexed suite that is skipped as a whole is not
///      reported as skipped, but counts as filtered out.
///   1  The run could not be completed, whatever its results so far: an error of eco-test's own, workers that do not
///      start, keep dying between tests or announce different tests, or an interrupt (SIGINT or SIGTERM).
///
/// A failure to write to stdout does not change the code.
///
/// `config.resultsDir` is created if it does not exist. If it is not empty, it must hold a file `slot-0` or
/// `summary.json`, as the directory of an earlier run does, and its contents are then deleted. Otherwise it is left
/// alone and the result is 1. After the run the directory is deleted if the code is 0 and `config.keepResults` is
/// false. In both cases a failure to delete is ignored.
///
/// Blocks until the run has ended. While the workers run, SIGINT and SIGTERM interrupt the run, and on POSIX SIGPIPE is
/// ignored. The previous handlers are restored before the function returns.
int runSupervisor(const RunConfig& config);

/// Settings of a supervisor run that are not in `RunConfig`. The defaults are those of `runSupervisor`.
struct SupervisorOptions {
    /// The command that starts a worker. No value: `workerCommand(config)`.
    std::optional<Elm::platform::SpawnSpec> workerSpec;
    int outFd = 1;              ///< Where the report goes. It is not closed.
    int errFd = 2;              ///< Where the supervisor's own messages go. It is not closed.
    bool threadIo = false;      ///< Read the pipes with `makeThreadWorkerIo`, not the platform's default backend.
    /// Install the signal handlers for the run. When false, an interrupt is not noticed, and on POSIX SIGPIPE should be
    /// ignored already, because writing to a worker that has died raises it.
    bool handleSignals = true;
};

/// Does what `runSupervisor` does, with the settings in `options`.
int runSupervisorWith(const RunConfig& config, const SupervisorOptions& options);

/// Returns the command that starts one worker of `config.runner`, to be run in `config.generatedRoot` without a shell
/// and with the environment of this process.
///
/// It asks for the worker's whole process tree to end when its handle is released, which has an effect on Windows only.
///
/// A native runner is the program itself. A JavaScript runner is loaded by `$ECO_TEST_NODE`, or else by `node`. A JVM
/// runner is started with the first of these: `$ECO_TEST_JAVA`; `$JAVA_HOME/bin/java`; the JDK of eco's build tree, if
/// this program was built with its path and it exists; `java`. It uses the runtime jar `$ECO_TEST_RUNTIME_JAR`, or else
/// the build tree's under the same conditions. With neither, the runner's jar is started by itself and has to provide
/// the runtime. An environment variable that is empty counts as not set. Whether the program exists is not checked,
/// apart from the build tree's.
Elm::platform::SpawnSpec workerCommand(const RunConfig& config);

/// Returns whether the last run in this process ended because of SIGINT or SIGTERM. False if there has been no run.
/// Must not be called while another thread makes a run.
bool supervisorInterrupted();

} // namespace Elm::EcoTest

#endif // ECO_TEST_SUPERVISOR_H
