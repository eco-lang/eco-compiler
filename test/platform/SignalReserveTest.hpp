// Lets the test program add the tests of the signals that the runtime reserves for itself, whose functions
// `runtime/src/platform/SignalReserve.hpp` declares.

#ifndef SIGNAL_RESERVE_TEST_HPP
#define SIGNAL_RESERVE_TEST_HPP

#include "../IsolatedTestRunner.hpp"

/// Adds the `signal-reserve/` cases to `suite`: four on Linux, and a single one elsewhere.
///
/// They need the process of their own that an isolated suite gives each case, because a reservation lasts for the
/// life of its process and some of the cases change signal actions.
void registerSignalReserveTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite);

#endif  // SIGNAL_RESERVE_TEST_HPP
