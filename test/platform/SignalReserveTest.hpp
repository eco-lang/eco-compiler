// Unit tests for the reserved-signal table (runtime/src/platform/SignalReserve.{hpp,cpp}, SYS_013);
// see SignalReserveTest.cpp.

#ifndef SIGNAL_RESERVE_TEST_HPP
#define SIGNAL_RESERVE_TEST_HPP

#include "../IsolatedTestRunner.hpp"

// Registers the `signal-reserve/` cases. Each runs in a spawned child: a reservation lasts for the
// life of its process, and the cases change signal actions.
void registerSignalReserveTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite);

#endif  // SIGNAL_RESERVE_TEST_HPP
