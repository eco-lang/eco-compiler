// The library behaviour the mutator's signal safety rests on, pinned under a signal storm (SYS_013);
// see EintrAuditTest.cpp.

#ifndef EINTR_AUDIT_TEST_HPP
#define EINTR_AUDIT_TEST_HPP

#include "../IsolatedTestRunner.hpp"

// Registers the `eintr-audit/` cases. Each runs in a spawned child, so the handler it installs and
// the signals it sends stay in that process.
void registerEintrAuditTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite);

#endif  // EINTR_AUDIT_TEST_HPP
