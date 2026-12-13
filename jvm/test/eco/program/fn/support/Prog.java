package eco.program.fn.support;

import eco.runtime.Closure;

/**
 * The target static methods of the hand-written closure classes in this directory: what a program class
 * {@code eco/program/P0} holds (captures first, then the stage's parameters, every value at its JVM type; a
 * wide target takes one boxed {@code Object[]}).
 */
public final class Prog {
    private Prog() {}

    /** {@code \x -> x + k}: capture k (J), stage J_J. */
    public static long add$cap(long k, long x) {
        return x + k;
    }

    /** {@code add3 a b c = a*100 + b*10 + c}: no captures, stage JJJ_J (a program signature). */
    public static long add3(long a, long b, long c) {
        return a * 100 + b * 10 + c;
    }

    /** {@code adder k = \x -> x + k}: stage J_O returning an {@link AddK}. */
    public static Object adder(long k) {
        return new AddK(k);
    }

    /** {@code fact n} through the closure itself (self capture at slot 0). */
    public static long fact$cap(Object self, long n) {
        return n <= 1 ? 1 : n * ((Closure) self).call_J_J(n - 1);
    }

    /** A group: {@code isEven}/{@code isOdd}, each capturing the other (slot 0), stage J_O (Bool boxed). */
    public static Object isEven$cap(Object odd, long n) {
        return n == 0 ? Boolean.TRUE : ((Closure) odd).call_J_O(n - 1);
    }

    public static Object isOdd$cap(Object even, long n) {
        return n == 0 ? Boolean.FALSE : ((Closure) even).call_J_O(n - 1);
    }

    /** {@code \x -> toFloat x * k}: capture k (D), stage J_D. */
    public static double scale$cap(double k, long x) {
        return x * k;
    }

    /** {@code Char.toUpper} for ASCII: stage C_C. */
    public static int upper(int c) {
        return c >= 'a' && c <= 'z' ? c - 32 : c;
    }

    /** {@code \c acc -> acc ++ [c]}-like fold step over a String accumulator: captures a separator, stage CO_O. */
    public static Object step$cap(Object sep, int c, Object acc) {
        return acc + (String) sep + Character.toString(c);
    }

    /** Five mixed parameters, stage arity 5 (no boxed entry): sat only. */
    public static double mix5(long a, double b, int c, Object d, long e) {
        return a + b + c + ((String) d).length() + e;
    }

    /** A wide target (300 parameters, over 255 slots): one boxed array. */
    public static Object sum300(Object[] a) {
        long s = 0;
        for (int i = 0; i < 300; i++) {
            s += (i + 1) * (Long) a[i];
        }
        return s;
    }

    /** A wide target of 2047 parameters, the first three of which are captures. */
    public static Object sum2047$cap(Object[] a) {
        long s = 0;
        for (int i = 0; i < 2047; i++) {
            s = s * 31 + (Long) a[i];
        }
        return s;
    }

    /** The deepest {@code n} the depth probes reached. */
    public static long deepest;

    /** Non-tail recursion through the closure itself, until the stack overflows. */
    public static long depth$cap(Object self, long n) {
        deepest = n;
        return 1 + ((Closure) self).call_J_J(n + 1);
    }

    /** The same recursion as a direct static call. */
    public static long depthDirect(long n) {
        deepest = n;
        return 1 + depthDirect(n + 1);
    }
}
