//===- Supervisor.hpp - Running a built runner ---------------------------------===//
//
// The front end (plan 09) ends with a built runner and a `RunConfig`; the supervisor
// (plans/eco-0.3.0-elm-explorations-11-eco-test-supervisor-and-reporters.md) starts the worker processes, deals
// them test ids from a queue, streams the results to disk and prints the report. `runSupervisor` is the contract
// between the two halves of eco-test (plan 09, "Contracts").
//
// The supervisor's memory is bounded by the number of workers and the failures shown, never by the number of
// tests: results go straight to files (Results.hpp) or to the report (Report.hpp).
//
// It may be called more than once per process (`--watch`): it keeps no state between calls, installs its signal
// handlers for the length of one run and restores the previous ones after it.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_TEST_SUPERVISOR_H
#define ECO_TEST_SUPERVISOR_H

#include "Cli.hpp"
#include "platform/Spawn.hpp"

#include <optional>

namespace Elm::EcoTest {

// Runs the tests of the runner `config.runner` as `config` says and returns eco-test's exit code: 0 when every
// test passed; 2 for a failure, a todo, a crash or timeout, `only`/`skip`, invalid tests or no tests; 1 for a tool
// error, a runner that cannot start, or an interrupt (SIGINT/SIGTERM).
int runSupervisor(const RunConfig& config);

/**
 * Options of a supervisor run beyond the `RunConfig`, for the unit tests.
 */
struct SupervisorOptions {
    std::optional<Elm::platform::SpawnSpec> workerSpec;  // Starts this instead of `workerCommand(config)`.
    int outFd = 1;              // The report goes here.
    int errFd = 2;              // Diagnostics go here.
    bool threadIo = false;      // Read the pipes with the thread backend of WorkerIo, not poll().
    bool handleSignals = true;  // Install the SIGINT/SIGTERM handlers (and ignore SIGPIPE) for the run.
};

// `runSupervisor` with `options`.
int runSupervisorWith(const RunConfig& config, const SupervisorOptions& options);

// The command that starts one worker of `config.runner`: the runner itself for the native target, Java or node
// for the JVM and JS targets (plan 12 owns those two lines), run in `config.generatedRoot`, with no shell, and on
// Windows in a kill-on-close Job.
Elm::platform::SpawnSpec workerCommand(const RunConfig& config);

// Tells whether the last supervisor run ended because of SIGINT or SIGTERM (`--watch` then stops).
bool supervisorInterrupted();

} // namespace Elm::EcoTest

#endif // ECO_TEST_SUPERVISOR_H
