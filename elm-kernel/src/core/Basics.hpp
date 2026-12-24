// Elm's `Basics` arithmetic has a result for some inputs where the matching C++ expression is undefined or gives
// another answer. This component defines the results of Int division and remainders, and of rounding a Float to an Int.
// It also holds other functions of the module, such as trigonometry and the Bool operations. It has no Int form of `+`,
// `-`, `*` or `^`: `runtime/src/allocator/IntArith.hpp` defines those, with wrapping on overflow.
//
// Here an Int is a 64-bit two's-complement integer (`long long`) and a Float is a `double`. Three differences from C++
// matter:
//
// - Integer division and remainder are undefined in C++ for a divisor of 0, and for the smallest Int with a divisor of
//   -1. Here a divisor of 0 gives 0, and a divisor of -1 gives the exact result wrapped to 64 bits. In elm/core's
//   JavaScript `modBy 0` crashes and `remainderBy 0` gives NaN; the 0 given here is deliberate.
// - Converting a Float to Int is undefined in C++ when the value does not fit. The rounding functions here use a
//   *saturating* conversion: NaN gives 0, a value at or above 2^63 the largest Int, a value below -2^63 the smallest
//   Int, and any other value is truncated toward zero.
// - `std::round` takes ties away from zero. Elm's `round` takes them toward positive infinity.
//
// Native code can also compute integer division, `modBy`, `remainderBy` and the rounding functions inline, without
// calling this component. Both must give the same results, or a program's answer would depend on which one it used.
//
// The functions depend only on their arguments and do not use the Elm heap. The C-linkage exports of `Basics`, declared
// in `KernelExports.h`, call this component, but compute `pow`, `add`, `sub` and `mul` without it.
#ifndef ECO_BASICS_HPP
#define ECO_BASICS_HPP

namespace Elm::Kernel::Basics {

// ============================================================================
// Math Functions
// ============================================================================

/// Returns the arc cosine of `x`, in radians, as `std::acos` does.
double acos(double x);

/// Returns the arc sine of `x`, in radians, as `std::asin` does.
double asin(double x);

/// Returns the arc tangent of `x`, in radians, as `std::atan` does.
double atan(double x);

/// Returns the angle, in radians, of the point (`x`, `y`), as `std::atan2(y, x)` does. The signs of both arguments
/// choose the quadrant.
double atan2(double y, double x);

/// Returns the cosine of `x`, which is in radians.
double cos(double x);

/// Returns the sine of `x`, which is in radians.
double sin(double x);

/// Returns the tangent of `x`, which is in radians.
double tan(double x);

/// Returns the square root of `x`, as `std::sqrt` does (NaN for a negative `x`).
double sqrt(double x);

/// Returns the natural logarithm of `x`, as `std::log` does.
double log(double x);

/// Returns `base` raised to the power `exp`, as `std::pow` does.
double pow(double base, double exp);

// ============================================================================
// Constants
// ============================================================================

/// Returns Euler's number, the base of the natural logarithm.
double e();

/// Returns the ratio of a circle's circumference to its diameter.
double pi();

// ============================================================================
// Arithmetic
// ============================================================================

/// Returns the Float sum of `a` and `b`.
double add(double a, double b);

/// Returns `a` minus `b` as a Float.
double sub(double a, double b);

/// Returns the Float product of `a` and `b`.
double mul(double a, double b);

/// Returns `a` divided by `b` in IEEE arithmetic, so a zero `b` gives an infinity or NaN.
double fdiv(double a, double b);

/// Returns `a` divided by `b`, truncated toward zero.
///
/// A zero `b` gives 0. A `b` of -1 gives `-a` with two's-complement wrapping, so the smallest Int divided by -1 is the
/// smallest Int.
long long idiv(long long a, long long b);

/// Returns `x` modulo `modulus` by floored division, so a non-zero result has the sign of `modulus`.
///
/// A `modulus` of -1 or 0 gives 0.
long long modBy(long long modulus, long long x);

/// Returns the remainder of `x` divided by `divisor` by truncated division, so a non-zero result has the sign of `x`.
///
/// A `divisor` of -1 or 0 gives 0.
long long remainderBy(long long divisor, long long x);

// ============================================================================
// Rounding
// ============================================================================

/// Returns the smallest integer not less than `x`, as an Int. The conversion saturates.
long long ceiling(double x);

/// Returns the largest integer not greater than `x`, as an Int. The conversion saturates.
long long floor(double x);

/// Returns the integer nearest to `x`, as an Int. The conversion saturates.
///
/// A tie goes toward positive infinity, as in JavaScript's `Math.round`: 2.5 gives 3, and -2.5 gives -2, where
/// `std::round` would give -3.
long long round(double x);

/// Returns `x` truncated toward zero, as an Int. The conversion saturates.
long long truncate(double x);

// ============================================================================
// Conversion
// ============================================================================

/// Returns the Float nearest to `x`. An Int beyond 2^53 in magnitude may have no exact Float.
double toFloat(long long x);

// ============================================================================
// Checks
// ============================================================================

/// Returns whether `x` is positive or negative infinity.
bool isInfinite(double x);

/// Returns whether `x` is NaN.
bool isNaN(double x);

// ============================================================================
// Boolean Operations
// ============================================================================

/// Returns whether both `a` and `b` are true. Both are already evaluated, so nothing short-circuits.
bool and_(bool a, bool b);

/// Returns whether `a` or `b` is true. Both are already evaluated, so nothing short-circuits.
bool or_(bool a, bool b);

/// Returns whether exactly one of `a` and `b` is true.
bool xor_(bool a, bool b);

/// Returns the negation of `a`.
bool not_(bool a);

} // namespace Elm::Kernel::Basics

#endif // ECO_BASICS_HPP
