#ifndef ECO_TIME_CTORS_HPP
#define ECO_TIME_CTORS_HPP

// The kernel's C++ sources that build or read elm/time's `Every` subscription must agree on its constructor index, so
// it is defined once, here. The index is the position in the Elm declaration, from 0. `Every`, declared in Elm as
// `Every Float (Posix -> msg)`, is the only constructor of its type. Nothing here checks the index against that.

#include "allocator/Heap.hpp"

namespace Elm::Kernel::Time {

/// The constructor index of `Every`, a subscription to the current time at a regular interval. Field 0 is the interval
/// in milliseconds, held as a raw Float. Field 1 is declared as a function that makes a message from the time.
inline constexpr u16 CTOR_TIME_EVERY = 0;

} // namespace Elm::Kernel::Time

#endif // ECO_TIME_CTORS_HPP
