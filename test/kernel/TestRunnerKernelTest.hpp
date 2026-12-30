// Tests of the native eco-test worker's input and output, and of its slot.
//
// eco-test runs tests in worker processes, and learns the results from the lines and files that the workers write. The
// tests registered here check `WorkerIO` (eco-test/package/cpp/TestRunner/TestRunnerCore.hpp), which does the reading
// and writing for a native worker, and the slot, the small shared file in which a worker says which test it is on. They
// need no Elm program. One of them needs a worker that ends in the middle of a test, so it starts the test binary again
// as a child process. The binary's `main` must call `runTestRunnerExitChild` in that child.

#ifndef TEST_RUNNER_KERNEL_TEST_HPP
#define TEST_RUNNER_KERNEL_TEST_HPP

#include "../TestSuite.hpp"

#include <string>

/// Adds the `TestRunnerKernel` tests to `suite`. On Windows there are none, and `suite` is left as it is.
void registerTestRunnerKernelTests(Testing::TestSuite& suite);

/// Acts as a worker on standard input and output that calls `std::exit(1)` in the middle of its third test.
///
/// This is the body of the child process, for the command line
/// `<test binary> --isolated-child <result> testrunner-exit <dir>`. The config line and a `run` command must come on
/// standard input. `dir` is not used, because the config names the files. Returns, with an exit status for `main`, only
/// if it cannot get that far: 2 on Windows, 3 if there is no config line, and 4 if the first command is not `run`.
/// Throws what `WorkerIO::start` and `WorkerIO::next` throw.
int runTestRunnerExitChild(const std::string& dir);

#endif  // TEST_RUNNER_KERNEL_TEST_HPP
