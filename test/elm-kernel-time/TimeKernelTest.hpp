#pragma once

// The `Time` effect manager in `elm-kernel/src/time` must keep its heap words rooted while it allocates. A binary of
// its own, `elm-kernel-time-test`, checks one such word at each of two allocations. This header connects the two source
// files of that binary: its `main`, and the tests in `TimeKernelTest.cpp`, whose file comment says what they check.
//
// The tests run in child processes. `ChildScenario.hpp` starts them, each child running one function registered under a
// name, a *scenario*. The parent process judges how each child ended, with the check macros of `CoreCheck.hpp`, which
// count a failure and carry on.

#include "../ChildScenario.hpp"
#include "../eco-system-core/CoreCheck.hpp"

/// Gives the calling thread an Elm heap with the default configuration, as the environment modifies it, and creates the
/// scheduler.
///
/// A child process starts with neither, so a scenario must set them up itself, with this function or in its own way.
/// The function does not reset a heap that is already there: a second call on the same thread leaves the heap and its
/// configuration as they are.
void initTimeRuntime();

/// Runs the time tests, records their checks in the counters of `CoreCheck.hpp`, and returns when the last child
/// process has ended. Each child is this same program started again, so `main` must have called
/// `registerTimeKernelScenarios` and then `ChildScenario::dispatch`.
void runTimeKernelTests();
/// Registers the scenarios of the time tests with `ChildScenario::add`, which aborts if a name is registered twice, so
/// it must be called only once. `main` must call it before `ChildScenario::dispatch`.
void registerTimeKernelScenarios();
