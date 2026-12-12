package eco.kernel.elm;

import eco.runtime.Cons;
import eco.runtime.Empty;
import eco.runtime.Rt;

/**
 * The elm/core {@code Utils} kernel ({@code Elm_Kernel_Utils_*}, sub-plan 06), a port of
 * elm-kernel-cpp/src/core/UtilsExports.cpp over the runtime's {@link Rt} equality and ordering, so
 * that a kernel call and the eco op it stands for ({@code eco.value.eq}, {@code eco.*.cmp_order},
 * {@code eco.string.append}, {@code eco.list.append}) cannot differ.
 *
 * <p>Bool results are {@code Boolean.TRUE}/{@code FALSE} (D4). The {@code _Int}, {@code _Float} and
 * {@code _Char} variants take their operands raw: Floats compare by IEEE operators (a NaN is unequal
 * to itself and orders with nothing), except {@code compare_Float}, which uses Float's total order.
 */
public final class Utils {
    private Utils() {}

    private static Object bool(boolean b) {
        return b ? Boolean.TRUE : Boolean.FALSE;
    }

    // --- Polymorphic roots (UtilsExports.cpp:24-37, 123-145, 173-182) ----------------------------------

    /** {@code Elm_Kernel_Utils_equal}: structural equality ({@link Rt#valueEq}). */
    public static Object equal(Object a, Object b) {
        return bool(Rt.valueEq(a, b) != 0);
    }

    /** {@code Elm_Kernel_Utils_notEqual}. */
    public static Object notEqual(Object a, Object b) {
        return bool(Rt.valueEq(a, b) == 0);
    }

    /** {@code Elm_Kernel_Utils_compare}: the Order of {@code a} and {@code b}. */
    public static Object compare(Object a, Object b) {
        return Rt.compare(a, b);
    }

    /** {@code Elm_Kernel_Utils_cmp3}: the unclamped sign of {@code compare}, as an Int. */
    public static long cmp3(Object a, Object b) {
        return Rt.cmp3(a, b);
    }

    /**
     * {@code Utils::lt} and friends (Utils.cpp:928-950): two Floats use IEEE comparison (NaN orders
     * with nothing); anything else the sign of {@code compare}.
     */
    public static Object lt(Object a, Object b) {
        if (a instanceof Double x && b instanceof Double y) {
            return bool(x.doubleValue() < y.doubleValue());
        }
        return bool(Rt.cmp3(a, b) < 0);
    }

    /** {@code Elm_Kernel_Utils_le}. */
    public static Object le(Object a, Object b) {
        if (a instanceof Double x && b instanceof Double y) {
            return bool(x.doubleValue() <= y.doubleValue());
        }
        return bool(Rt.cmp3(a, b) <= 0);
    }

    /** {@code Elm_Kernel_Utils_gt}. */
    public static Object gt(Object a, Object b) {
        if (a instanceof Double x && b instanceof Double y) {
            return bool(x.doubleValue() > y.doubleValue());
        }
        return bool(Rt.cmp3(a, b) > 0);
    }

    /** {@code Elm_Kernel_Utils_ge}. */
    public static Object ge(Object a, Object b) {
        if (a instanceof Double x && b instanceof Double y) {
            return bool(x.doubleValue() >= y.doubleValue());
        }
        return bool(Rt.cmp3(a, b) >= 0);
    }

    /**
     * {@code Elm_Kernel_Utils_append}: {@code ++} on Strings or Lists, decided at run time. An empty
     * side ({@link Empty#INSTANCE}, which is both {@code ""} and {@code []}) gives the other side.
     */
    public static Object append(Object a, Object b) {
        if (a == Empty.INSTANCE) {
            return b;
        }
        if (b == Empty.INSTANCE) {
            return a;
        }
        if (a instanceof java.lang.String) {
            return Rt.stringAppend(a, b);
        }
        if (a instanceof Cons) {
            return Rt.listAppend(a, b);
        }
        // Elm's ++ takes only Strings and Lists; a well-typed program does not reach this (Utils.cpp:975).
        return a;
    }

    // --- Typed variants (UtilsExports.cpp:62-90, 149-171) ---------------------------------------------

    /** {@code Elm_Kernel_Utils_compare_Int}. */
    public static Object compare_Int(long a, long b) {
        return Rt.intCmpOrder(a, b);
    }

    /** {@code Elm_Kernel_Utils_compare_Float}: Float's total order (NaN above all, -0 == +0). */
    public static Object compare_Float(double a, double b) {
        return Rt.floatCmpOrder(a, b);
    }

    /** {@code Elm_Kernel_Utils_compare_Char}: code-point order. */
    public static Object compare_Char(int a, int b) {
        return Rt.charCmpOrder(a, b);
    }

    public static Object equal_Int(long a, long b) {
        return bool(a == b);
    }

    public static Object equal_Float(double a, double b) {
        return bool(a == b);
    }

    public static Object equal_Char(int a, int b) {
        return bool(a == b);
    }

    public static Object notEqual_Int(long a, long b) {
        return bool(a != b);
    }

    public static Object notEqual_Float(double a, double b) {
        return bool(a != b);
    }

    public static Object notEqual_Char(int a, int b) {
        return bool(a != b);
    }

    public static Object lt_Int(long a, long b) {
        return bool(a < b);
    }

    public static Object lt_Float(double a, double b) {
        return bool(a < b);
    }

    public static Object lt_Char(int a, int b) {
        return bool(Integer.compareUnsigned(a, b) < 0);
    }

    public static Object le_Int(long a, long b) {
        return bool(a <= b);
    }

    public static Object le_Float(double a, double b) {
        return bool(a <= b);
    }

    public static Object le_Char(int a, int b) {
        return bool(Integer.compareUnsigned(a, b) <= 0);
    }

    public static Object gt_Int(long a, long b) {
        return bool(a > b);
    }

    public static Object gt_Float(double a, double b) {
        return bool(a > b);
    }

    public static Object gt_Char(int a, int b) {
        return bool(Integer.compareUnsigned(a, b) > 0);
    }

    public static Object ge_Int(long a, long b) {
        return bool(a >= b);
    }

    public static Object ge_Float(double a, double b) {
        return bool(a >= b);
    }

    public static Object ge_Char(int a, int b) {
        return bool(Integer.compareUnsigned(a, b) >= 0);
    }
}
