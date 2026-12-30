// The native ways of running an Elm program rely on `eco::runProgram` to do the start steps in the right order and to
// clean up when one fails. This component adds the tests of that sequence to a suite, together with tests of the
// process setup beside it and of `EcoRunner::Options::programThread`.

#ifndef PROGRAM_START_TEST_HPP
#define PROGRAM_START_TEST_HPP

#include "../IsolatedTestRunner.hpp"

/// Adds the cases whose names start with `program-start/` to `suite`. Which cases there are depends on the platform and
/// on whether the build has the signal storm, `ECO_SIGNAL_STORM_HOOK`.
///
/// Some cases change the heap, signal handlers and environment variables of their process, so they count on the suite
/// to run each in a process of its own.
void registerProgramStartTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite);

#endif  // PROGRAM_START_TEST_HPP
