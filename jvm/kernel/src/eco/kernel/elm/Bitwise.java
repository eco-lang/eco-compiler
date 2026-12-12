package eco.kernel.elm;

/**
 * The elm/core {@code Bitwise} kernel ({@code Elm_Kernel_Bitwise_*}, sub-plan 06; C++ reference
 * elm-kernel-cpp/src/core/Bitwise.cpp). 64-bit, as eco's Int is (elm/core's JavaScript is 32-bit);
 * a shift count is taken modulo 64, which is Java's {@code long} shift rule and the C++'s
 * {@code offset & 63}. The compiler replaces calls by {@code eco.int.*} ops; these are for any that
 * survive. The shift kernels take the count first, as elm/core does.
 */
public final class Bitwise {
    private Bitwise() {}

    public static long and(long a, long b) {
        return a & b;
    }

    public static long or(long a, long b) {
        return a | b;
    }

    public static long xor(long a, long b) {
        return a ^ b;
    }

    public static long complement(long a) {
        return ~a;
    }

    public static long shiftLeftBy(long offset, long a) {
        return a << offset;
    }

    public static long shiftRightBy(long offset, long a) {
        return a >> offset;
    }

    public static long shiftRightZfBy(long offset, long a) {
        return a >>> offset;
    }
}
