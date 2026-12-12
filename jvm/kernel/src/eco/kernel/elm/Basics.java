package eco.kernel.elm;

import eco.runtime.Rt;

/**
 * The elm/core {@code Basics} kernel ({@code Elm_Kernel_Basics_*}, sub-plan 06; C++ reference
 * elm-kernel-cpp/src/core/BasicsExports.cpp). The compiler replaces almost every call by an eco op
 * ({@code eco.int.*}, {@code eco.float.*}, {@code eco.bool.*}); these methods exist for any call that
 * survives. Where the op has a runtime helper the kernel delegates to it ({@link Rt#intDiv},
 * {@link Rt#intModBy}, {@link Rt#floatRound}, ...), so an op and its kernel twin cannot differ.
 *
 * <p>Bools are {@code Boolean.TRUE}/{@code FALSE} (D4). The boxed roots {@code add}, {@code sub},
 * {@code mul} and {@code pow} dispatch on their first operand: a {@code Long} is Int arithmetic
 * (wrapping), anything else Float.
 */
public final class Basics {
    private Basics() {}

    private static Object bool(boolean b) {
        return b ? Boolean.TRUE : Boolean.FALSE;
    }

    // --- Float functions ----------------------------------------------------------------------------

    public static double acos(double x) {
        return Math.acos(x);
    }

    public static double asin(double x) {
        return Math.asin(x);
    }

    public static double atan(double x) {
        return Math.atan(x);
    }

    public static double atan2(double y, double x) {
        return Math.atan2(y, x);
    }

    public static double cos(double x) {
        return Math.cos(x);
    }

    public static double sin(double x) {
        return Math.sin(x);
    }

    /** As {@code eco.float.tan} ({@link Rt#floatTan}). */
    public static double tan(double x) {
        return Rt.floatTan(x);
    }

    public static double sqrt(double x) {
        return Math.sqrt(x);
    }

    public static double log(double x) {
        return Math.log(x);
    }

    public static double e() {
        return Math.E;
    }

    public static double pi() {
        return Math.PI;
    }

    // --- Arithmetic ---------------------------------------------------------------------------------

    public static long add_Int(long a, long b) {
        return a + b;
    }

    public static double add_Float(double a, double b) {
        return a + b;
    }

    public static long sub_Int(long a, long b) {
        return a - b;
    }

    public static double sub_Float(double a, double b) {
        return a - b;
    }

    public static long mul_Int(long a, long b) {
        return a * b;
    }

    public static double mul_Float(double a, double b) {
        return a * b;
    }

    /** {@code eco.int.pow} ({@link Rt#intPow}). */
    public static long pow_Int(long base, long exp) {
        return Rt.intPow(base, exp);
    }

    /** {@code eco.float.pow} ({@link Rt#floatPow}, C {@code pow}). */
    public static double pow_Float(double base, double exp) {
        return Rt.floatPow(base, exp);
    }

    public static Object add(Object a, Object b) {
        if (a instanceof Long x) {
            return Long.valueOf(add_Int(x, (Long) b));
        }
        return Double.valueOf(add_Float((Double) a, (Double) b));
    }

    public static Object sub(Object a, Object b) {
        if (a instanceof Long x) {
            return Long.valueOf(sub_Int(x, (Long) b));
        }
        return Double.valueOf(sub_Float((Double) a, (Double) b));
    }

    public static Object mul(Object a, Object b) {
        if (a instanceof Long x) {
            return Long.valueOf(mul_Int(x, (Long) b));
        }
        return Double.valueOf(mul_Float((Double) a, (Double) b));
    }

    public static Object pow(Object a, Object b) {
        if (a instanceof Long x) {
            return Long.valueOf(pow_Int(x, (Long) b));
        }
        return Double.valueOf(pow_Float((Double) a, (Double) b));
    }

    public static double fdiv(double a, double b) {
        return a / b;
    }

    /** {@code eco.int.div}: truncating; {@code x // 0 = 0}. */
    public static long idiv(long a, long b) {
        return Rt.intDiv(a, b);
    }

    /** {@code eco.int.modby}: floored; {@code modBy 0 x = 0} (deliberate). */
    public static long modBy(long modulus, long x) {
        return Rt.intModBy(modulus, x);
    }

    /** {@code eco.int.remainderby}: truncated; by 0 gives 0. */
    public static long remainderBy(long divisor, long x) {
        return Rt.intRemainderBy(divisor, x);
    }

    // --- Conversions (saturating; NaN gives 0) ----------------------------------------------------------

    public static long ceiling(double x) {
        return Rt.floatCeiling(x);
    }

    public static long floor(double x) {
        return Rt.floatFloor(x);
    }

    /** JavaScript {@code Math.round}: ties toward +infinity. */
    public static long round(double x) {
        return Rt.floatRound(x);
    }

    public static long truncate(double x) {
        return Rt.floatTruncate(x);
    }

    public static double toFloat(long x) {
        return x;
    }

    public static Object isNaN(double x) {
        return bool(Double.isNaN(x));
    }

    public static Object isInfinite(double x) {
        return bool(Double.isInfinite(x));
    }

    // --- Bool ---------------------------------------------------------------------------------------

    public static Object not(Object a) {
        return bool(a != Boolean.TRUE);
    }

    public static Object and(Object a, Object b) {
        return bool(a == Boolean.TRUE && b == Boolean.TRUE);
    }

    public static Object or(Object a, Object b) {
        return bool(a == Boolean.TRUE || b == Boolean.TRUE);
    }

    public static Object xor(Object a, Object b) {
        return bool((a == Boolean.TRUE) != (b == Boolean.TRUE));
    }
}
