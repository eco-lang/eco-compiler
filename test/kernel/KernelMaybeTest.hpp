#pragma once

#include "../IsolatedTestRunner.hpp"

// The short form of a `Maybe`, in which kernels exchange some types with compiled code (KernelMaybe.hpp), and the
// kernels `Url.percentDecode` and `Bytes.decode` that return it. Each case sets up its own allocator: spawned child.
void registerKernelMaybeTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite);
