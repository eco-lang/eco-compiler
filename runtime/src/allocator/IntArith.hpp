//===- IntArith.hpp - Elm Int add, sub, mul and pow ------------------------===//
//
// eco represents Elm's Int as a signed 64-bit integer whose arithmetic wraps: a result that does not fit is reduced
// modulo 2^64 into the range of `int64_t`. In C++, signed overflow is undefined behaviour, so when `a + b` on two
// `int64_t` values overflows, it is not guaranteed to wrap. This header defines `+`, `-`, `*` and `^` on Int for C++
// code, with the wrapping built in. The runtime function that natively compiled Elm code calls for `^` on Int uses
// `ecoIntPow` too.
//
// Each function computes in `uint64_t`, where C++ defines overflow to wrap, and converts the result back to `int64_t`,
// a conversion that is itself modulo 2^64 since C++20.
//
// The functions are `constexpr`, so they can be tested in constant expressions, where the compiler rejects undefined
// behaviour instead of letting it pass unnoticed.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_ALLOCATOR_INT_ARITH_HPP
#define ECO_ALLOCATOR_INT_ARITH_HPP

#include <cstdint>

namespace Elm {

/// Returns `a + b`, wrapped modulo 2^64.
constexpr int64_t ecoIntAdd(int64_t a, int64_t b) {
    return static_cast<int64_t>(static_cast<uint64_t>(a) + static_cast<uint64_t>(b));
}

/// Returns `a - b`, wrapped modulo 2^64.
constexpr int64_t ecoIntSub(int64_t a, int64_t b) {
    return static_cast<int64_t>(static_cast<uint64_t>(a) - static_cast<uint64_t>(b));
}

/// Returns `a * b`, wrapped modulo 2^64.
constexpr int64_t ecoIntMul(int64_t a, int64_t b) {
    return static_cast<int64_t>(static_cast<uint64_t>(a) * static_cast<uint64_t>(b));
}

/// Returns `base` raised to the power `exp`, which must be negative, as the real result truncated to an integer.
///
/// That is 1 for base 1, and 1 or -1 for base -1 as `exp` is even or odd. For every other base it is 0. Base 0, which
/// has no real result, gives 0 too. `exp` is not checked: one that is not negative gives the result for a negative
/// exponent of the same parity.
constexpr int64_t ecoIntPowNegative(int64_t base, int64_t exp) {
    // Branch-free: for a base of -1, 0 or 1 the result is the base itself if `exp` is odd, and its lowest bit if not.
    // Adding 1 in `uint64_t` takes those three bases, and no others, to 0, 1 and 2.
    uint64_t b = static_cast<uint64_t>(base);
    uint64_t inRange = -static_cast<uint64_t>(b + 1 <= 2);           // All ones for a base of -1, 0 or 1, else 0.
    uint64_t keep = -static_cast<uint64_t>(exp & 1) | 1;            // All ones for an odd exponent, 1 for an even one.
    return static_cast<int64_t>(b & keep & inRange);
}

/// Returns `base` raised to the power `exp`, wrapped modulo 2^64.
///
/// An exponent of 0 gives 1 for every base, 0 included. A negative exponent gives the real result truncated to an
/// integer: 1 for base 1, 1 or -1 for base -1 as `exp` is even or odd, and 0 for every other base. Base 0, which has no
/// real result there, gives 0 too.
constexpr int64_t ecoIntPow(int64_t base, int64_t exp) {
    if (exp < 0) {
        return ecoIntPowNegative(base, exp);
    }
    // Exponentiation by squaring, taking the bits of `exp` from the lowest up.
    uint64_t result = 1;
    uint64_t b = static_cast<uint64_t>(base);
    uint64_t e = static_cast<uint64_t>(exp);
    while (e) {
        if (e & 1) result *= b;
        e >>= 1;
        if (e) b *= b;  // Skipped after the last bit, when the square would not be used.
    }
    return static_cast<int64_t>(result);
}

} // namespace Elm

#endif // ECO_ALLOCATOR_INT_ARITH_HPP
