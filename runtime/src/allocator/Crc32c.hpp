//===- Crc32c.hpp - CRC32C over String units, with composition --------------===//
//
// A String's hash is computed from a checksum that can be composed: the checksum of two Strings joined together
// follows from theirs and the length of the second, so a String built from parts can get its hash without its units
// being read again. This component computes that checksum and does the composing.
//
// The checksum is CRC32C (the Castagnoli polynomial, 0x82F63B78 in reflected form) of the String's UTF-16 units, each
// taken as two bytes, low byte first. A CRC is computed by a 32-bit register that each byte updates in turn. The value
// of that register is called the state here. It starts at `kEmpty`, and it is used as it stands: the inversion that
// ends a standard CRC32C is left out, so a state is not the number a standard CRC32C gives for the same bytes.
// The JVM runtime computes the same numbers separately, so the polynomial, the starting value and the byte order
// must not be changed here alone.
//
// `update16` and `update8` carry a state on over further units, and `combine` joins the states of two pieces. The units
// need not come from a String. Units that all fit in a byte may be stored one byte each. `update8` reads that form and
// gives the state that `update16` gives for the same units stored as UTF-16.
//
// There are two implementations, which must give the same numbers. One uses the CRC and carry-less multiply
// instructions of x86-64, and `hardware` says when it is in use. The other uses tables and runs on any little-endian
// host. The functions named `...Portable` always use the tables. No function here checks the byte order of the host.
//
// Nothing here allocates. The functions share only the result of the CPU check, the tables and other constants. Each is
// made once, on first use, and only read after that, so any thread may call these functions.
//
//===----------------------------------------------------------------------===//

#pragma once

#include <cstddef>
#include <cstdint>

namespace Elm::crc32c {

/// The state of an empty run of units, from which every checksum starts. Joining an empty piece changes nothing:
/// `combine(a, kEmpty, 0) == a`.
constexpr uint32_t kEmpty = 0xFFFFFFFFu;

/// Returns the state that follows `state` once the `n` UTF-16 units at `units` have been added. With `kEmpty` as
/// `state`, that is the state of those units alone. `units` may be null when `n` is 0.
uint32_t update16(uint32_t state, const uint16_t* units, size_t n);

/// Returns the state that follows `state` once `n` units, stored one byte each at `bytes`, have been added.
///
/// Each byte counts as a whole 16-bit unit whose high byte is 0, so the result is not a checksum of the `n` bytes
/// themselves. Bytes are not decoded: the ASCII bytes of a UTF-8 text are its units, but other UTF-8 bytes are not.
/// `bytes` may be null when `n` is 0.
uint32_t update8(uint32_t state, const uint8_t* bytes, size_t n);

/// Returns the state of two pieces joined, given the state `a` of the first, the state `b` of the second, and the
/// length `nb` of the second in units, not bytes.
///
/// `b` must have been started from `kEmpty`. The units are not read, and the time taken grows at most with the number
/// of bits in `nb`.
uint32_t combine(uint32_t a, uint32_t b, uint64_t nb);

/// Returns whether `update16`, `update8` and `combine` use the hardware implementation. They do in a build for x86-64
/// by GCC or Clang when the CPU has SSE4.2 and PCLMULQDQ.
bool hardware();

/// Returns what `update16` returns, always using the tables, so that the two implementations can be compared.
uint32_t update16Portable(uint32_t state, const uint16_t* units, size_t n);
/// Returns what `update8` returns, always using the tables.
uint32_t update8Portable(uint32_t state, const uint8_t* bytes, size_t n);
/// Returns what `combine` returns, always using a table.
uint32_t combinePortable(uint32_t a, uint32_t b, uint64_t nb);

} // namespace Elm::crc32c
