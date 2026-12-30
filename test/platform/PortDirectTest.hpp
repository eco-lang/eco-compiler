// Unit tests for direct builders (`eco_builder_new_direct`), with which a host builds an Elm value straight in the Elm
// heap during a port delivery. They check that a record survives collections during its build, and that a builder
// is refused where it must not be used.

#ifndef PORT_DIRECT_TEST_HPP
#define PORT_DIRECT_TEST_HPP

#include "../IsolatedTestRunner.hpp"

/// Adds the direct builder tests to `suite`, which runs each in a process of its own. They change settings and port
/// registrations that belong to the whole process, and do not put them all back.
void registerPortDirectTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite);

#endif
