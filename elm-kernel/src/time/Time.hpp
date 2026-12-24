#ifndef ECO_TIME_HPP
#define ECO_TIME_HPP

// Unimplemented stubs, which nothing calls, for elm/time's kernel functions.
//
// elm/time's C++ kernels are the C-linkage functions in `TimeExports.cpp`. Its native effect manager is in
// `TimeEffectManager.cpp`.

#include "allocator/Heap.hpp"
#include "allocator/HeapHelpers.hpp"

namespace Elm::Kernel::Time {

/// Fails an assertion, or returns Unit if `NDEBUG` is defined.
HPointer now();

/// Fails an assertion, or returns Unit if `NDEBUG` is defined.
HPointer here();

/// Fails an assertion, or returns Unit if `NDEBUG` is defined.
HPointer getZoneName();

/// Fails an assertion, or returns Unit if `NDEBUG` is defined. Both arguments are ignored.
HPointer setInterval(f64 intervalMs, HPointer task);

} // namespace Elm::Kernel::Time

#endif // ECO_TIME_HPP
