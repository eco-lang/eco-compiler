// The runtime can signal the thread that runs the Elm program while that thread is in a blocking call. These tests
// check that some C, C++ and LLVM library calls that native programs and the compiler driver depend on still do their
// whole job when signals keep arriving.

#ifndef EINTR_AUDIT_TEST_HPP
#define EINTR_AUDIT_TEST_HPP

#include "../IsolatedTestRunner.hpp"

/// Adds the tests, whose names start with `eintr-audit/`, to `suite`. Adds nothing on systems other than Linux.
///
/// The tests install a signal handler and leave it in place. `suite` runs each test in a process of its own, so this
/// does not affect other tests.
void registerEintrAuditTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite);

#endif  // EINTR_AUDIT_TEST_HPP
