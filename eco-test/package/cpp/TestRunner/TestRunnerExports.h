//===- TestRunnerExports.h - C declarations of Eco.Kernel.TestRunner ------===//
//
// eco-test runs tests in worker processes, and the program that each worker runs is written in Elm
// (`Eco.Test.Worker`). These are the C functions that give that program its input and output in a native worker: Elm
// code calls `Eco.Kernel.TestRunner.<name>`, and compiled code calls `Eco_Kernel_TestRunner_<name>`.
//
// Each function only makes a Task. The work is done when the Task runs, and again each time it runs, through the
// function of the same name of the process's `EcoTest::Worker::WorkerIO`. TestRunnerCore.hpp says what that does and in
// which order the calls must come. ResultFrames.hpp defines the terms id, sub, runner and frame, and Slot.hpp the slot.
//
// An Int is passed as an `int64_t`. Any other value is a `uint64_t` that holds an encoded `HPointer`, `()` included,
// and so is the Task returned. The Elm type is given with each function.
//
// The Tasks do their work on the eco thread, the one that runs Elm code. Two of them, `start` and `next`, wait there
// for a line of standard input, so no other Elm process runs until it comes. None of the Tasks can fail. If
// `WorkerIO::start` or `WorkerIO::next` throws, as for a bad config line or an unknown command, the Task prints the
// exception's message to stderr and ends the process with status 1. A C++ exception from anywhere else, in making a
// Task or in running one, aborts the process.
//
// The JVM worker (TestRunner.java) and the JavaScript worker (TestRunner.js) have kernels of their own with the same
// names and Elm types, kept in step with these by hand.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_TEST_TEST_RUNNER_EXPORTS_H
#define ECO_TEST_TEST_RUNNER_EXPORTS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/// Returns a Task that reads the config line from standard input, opens the worker's files, and succeeds with the line.
/// `unit` is not used.
///
/// Elm type: `() -> Task Never String`. Before it succeeds, the Task also calls `WorkerIO::installExitFlush`, so that
/// collected results are written at an exit that runs exit handlers, and `WorkerIO::dieWithParent`, which on Linux and
/// macOS makes the worker end with its parent. If the input ends before the line, it ends the process with status 0
/// instead. At most one such Task may run in a worker, and only once.
uint64_t Eco_Kernel_TestRunner_start(uint64_t unit);
/// Returns a Task that tells the supervisor, the process that started the worker, that the worker is ready and has the
/// ids 0 to `count` - 1.
///
/// Elm type: `Int -> String -> Task Never ()`. `json` describes the tests and must not contain a newline.
uint64_t Eco_Kernel_TestRunner_announce(int64_t count, uint64_t json);
/// Returns a Task that ends the current command, if there is one, waits for the next, and succeeds with it. `unit` is
/// not used.
///
/// Elm type: `() -> Task Never ( Int, Int, Int )`. The result is one of:
///
///   ( 0, a, b )  run the ids from a up to, but not including, b.
///   ( 1, i, s )  resume the id i at sub s.
///   ( 2, i, 0 )  report the labels of the id i.
///
/// On a `stop` command, or at the end of the input, the Task does not succeed: it ends the process with status 0.
uint64_t Eco_Kernel_TestRunner_next(uint64_t unit);
/// Returns a Task that notes in the worker's slot that it is building the test `id`, and succeeds with `id`.
///
/// Elm type: `Int -> Task Never Int`. Elm code that builds the test from the resulting Int, and not from its own copy
/// of the id, cannot build it before the slot has been written.
uint64_t Eco_Kernel_TestRunner_enter(int64_t id);
/// Returns a Task that notes in the slot that the runner `sub` of `id` is running, starts the capture of printed text
/// and the clock, and succeeds with `id`.
///
/// Elm type: `Int -> Int -> Task Never Int`. Elm code that uses the resulting Int in the expression that runs the test
/// cannot run it before the clock and the capture have started.
uint64_t Eco_Kernel_TestRunner_begin(int64_t id, int64_t sub);
/// Returns a Task that stops the clock and the capture, and succeeds with the milliseconds since `begin` and the
/// captured text. `unit` is not used.
///
/// Elm type: `() -> Task Never ( Float, String )`.
uint64_t Eco_Kernel_TestRunner_finish(uint64_t unit);
/// Returns a Task that adds a passing result for the runner `sub` of `id`, with the duration that the last `finish`
/// measured.
///
/// Elm type: `Int -> Int -> Task Never ()`.
uint64_t Eco_Kernel_TestRunner_pass(int64_t id, int64_t sub);
/// Returns a Task that adds a result with details for the runner `sub` of `id`. `json` is the record that
/// ResultFrames.hpp describes.
///
/// Elm type: `Int -> Int -> String -> Task Never ()`.
uint64_t Eco_Kernel_TestRunner_record(int64_t id, int64_t sub, uint64_t json);
/// Returns a Task that counts one id of the current command as having no runner. The value of `id` has no effect.
///
/// Elm type: `Int -> Task Never ()`.
uint64_t Eco_Kernel_TestRunner_skipFiltered(int64_t id);
/// Returns a Task that adds a frame with the labels of the runners of `id`. `json` is a list with one list of labels
/// for each runner, the innermost label first.
///
/// Elm type: `Int -> String -> Task Never ()`.
uint64_t Eco_Kernel_TestRunner_labels(int64_t id, uint64_t json);

#ifdef __cplusplus
}
#endif

#endif // ECO_TEST_TEST_RUNNER_EXPORTS_H
