// Tests for how `eco run` hands a compiled program to `eco-run` (runtime/src/platform/EcoRunLaunch.hpp).
//
// On POSIX the hand-over replaces the running process, so the tests of that step need a process they can lose. They
// start this test binary again as a child, and `runEcoRunExecChild` is what the child does.

#ifndef ECO_RUN_LAUNCH_TEST_HPP
#define ECO_RUN_LAUNCH_TEST_HPP

#include "../TestSuite.hpp"

#include <string>

/// Adds the tests to `suite`. On Windows only the two tests of the refusal and the four exec tests are added, and the
/// exec tests check something only on Linux.
void registerEcoRunLaunchTests(Testing::TestSuite &suite);

/// Calls `replaceProcess` on a second thread, with SIGUSR1 blocked and SIGPIPE ignored, as `mode` says:
/// - `ok` replaces this process with a shell command that prints the SigBlk and SigIgn lines of its /proc status.
/// - `fail` tries a program that does not exist. It prints the result, the error text, whether SIGUSR1 is still
///   blocked on that thread and whether SIGPIPE is still ignored.
/// - `reserved` is `ok` with `kSampleSignal` reserved and handled first. It prints the SigPnd and ShdPnd lines too.
/// - `reserved-fail` is `fail` with the same preparation, but it prints the result, whether the handler is installed
///   again and whether it runs when the signal is raised.
///
/// Returns 0 when `fail` or `reserved-fail` has printed its lines, whatever they say, 3 when `ok` or `reserved` could
/// not replace the process, and 2 for an unknown mode, for a signal that cannot be reserved or a thread that cannot be
/// started, and for any call on Windows. When the process is replaced it does not return, and the exit status is the
/// shell command's.
///
/// It changes the signal state of the process and does not put it back, so call it only in a process made for it.
int runEcoRunExecChild(const std::string &mode);

#endif // ECO_RUN_LAUNCH_TEST_HPP
