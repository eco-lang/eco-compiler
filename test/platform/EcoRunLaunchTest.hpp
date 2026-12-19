/**
 * Tests for the `eco run` launcher (runtime/src/platform/EcoRunLaunch.hpp,
 * plans/eco-run-jit-09-cli.md, invariant ExecHandOver): where eco-run is looked for, the
 * eco-run command line `eco run` builds, which hand-off files count as stale, the Windows
 * refusal decision, and the exec itself, run in a spawned copy of this binary (Linux only).
 */

#ifndef ECO_RUN_LAUNCH_TEST_HPP
#define ECO_RUN_LAUNCH_TEST_HPP

#include "../TestSuite.hpp"

#include <string>

void registerEcoRunLaunchTests(Testing::TestSuite &suite);

// The body of the isolated-child kind `eco-run-exec <mode>` (test/main.cpp): `ok` replaces this
// process with a shell that prints its signal state; `fail` tries a program that does not exist
// and prints what `replaceProcess` returned and the signal state it left; `reserved` and
// `reserved-fail` are those two with the sampler's signal reserved and handled. Returns the exit status.
int runEcoRunExecChild(const std::string &mode);

#endif // ECO_RUN_LAUNCH_TEST_HPP
