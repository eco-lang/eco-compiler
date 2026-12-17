// Unit tests for the runtime's one program start sequence, `eco::runProgram`, its process setup, and
// `EcoRunner::Options::programThread` (plans/eco-run-jit-02-program-start.md, PS-1 to PS-11); see
// ProgramStartTest.cpp.

#ifndef PROGRAM_START_TEST_HPP
#define PROGRAM_START_TEST_HPP

#include "../IsolatedTestRunner.hpp"

// Registers the `program-start/` cases. Each runs in a spawned child, so heap, thread, signal-handler and
// argv state do not leak between them.
void registerProgramStartTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite);

#endif  // PROGRAM_START_TEST_HPP
