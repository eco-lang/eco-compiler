#pragma once

// Without its checks on sizes, the Bytes kernel would read or write outside a buffer. This header registers the tests
// of two of those checks.

#include "../IsolatedTestRunner.hpp"

/// Adds the tests of the Bytes kernel's range check on reads and of its 4 GiB limit on encodings to `suite`. On
/// Windows it adds only the read test.
///
/// The suite has to be an isolated one, which runs each case in a process of its own: the read test resets the
/// process's heap, and the size tests fork.
void registerBytesKernelTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite);
