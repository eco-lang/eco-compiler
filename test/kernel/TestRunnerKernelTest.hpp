#ifndef TEST_RUNNER_KERNEL_TEST_HPP
#define TEST_RUNNER_KERNEL_TEST_HPP

#include "../TestSuite.hpp"

#include <string>

// eco/test's worker kernel (eco-test/package/cpp/TestRunner/, plans/eco-0.3.0-elm-explorations-10-eco-test-package-
// and-worker.md): the native WorkerIO driven over pipes, the frames it writes (eco-test/src/ResultFrames.hpp), the
// slot (eco-test/src/Slot.hpp) under a concurrent reader and through a plain byte view, end of input, and the
// atexit flush of a worker that dies inside a test (in a spawned child of the test binary).
void registerTestRunnerKernelTests(Testing::TestSuite& suite);

// The child of the atexit test: `<test> --isolated-child <result> testrunner-exit <dir>`. Reads its config and
// commands from stdin, as a worker does, and calls std::exit(1) in the middle of its third test.
int runTestRunnerExitChild(const std::string& dir);

#endif  // TEST_RUNNER_KERNEL_TEST_HPP
