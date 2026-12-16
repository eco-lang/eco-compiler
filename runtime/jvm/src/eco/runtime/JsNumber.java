package eco.runtime;

import java.math.BigDecimal;
import java.math.MathContext;
import java.math.RoundingMode;

/**
 * Float to text as Elm prints it: JavaScript's {@code Number.prototype.toString} (D8, D9). The C++
 * references are {@code print_float} (runtime/src/allocator/RuntimeExports.cpp:132-195), used by
 * {@code Debug.log}, and {@code formatFloatShortest} (runtime/src/allocator/StringOps.hpp:1794-1863),
 * used by {@code String.fromFloat}; both lay out the shortest round-trip digits of
 * {@code std::to_chars} the same way.
 *
 * <p>The digits are the fewest decimal digits that parse back to the same double; among several such
 * the one closest to the exact value (std::to_chars, and ECMAScript Number::toString's note). Java's
 * {@code Double.toString} gives exactly those digits when they number at least three (JDK 19+,
 * JDK-4511638), but when one digit would do it may pick a closer two-digit decimal
 * ({@code 4.9E-324} for {@code 5e-324}), so short results are recomputed with {@link BigDecimal}.
 */
public final class JsNumber {
    private JsNumber() {}

    /** Returns {@code d} as JavaScript prints it: {@code NaN}, {@code Infinity}, {@code 0} for both zeros, {@code 1e+21}, {@code 1e-7}, ... */
    public static String toString(double d) {
        if (Double.isNaN(d)) {
            return "NaN";
        }
        if (Double.isInfinite(d)) {
            return d > 0 ? "Infinity" : "-Infinity";
        }
        if (d == 0.0) {
            return "0";
        }
        StringBuilder out = new StringBuilder(24);
        if (d < 0) {
            out.append('-');
            d = -d;
        }
        Shortest s = shortest(d);
        layout(out, s.digits, s.point);
        return out.toString();
    }

    /** The shortest digits d1..dk (no leading or trailing zero) and the point n: value = 0.d1..dk x 10^n. */
    static final class Shortest {
        final String digits;
        final int point;

        Shortest(String digits, int point) {
            this.digits = digits;
            this.point = point;
        }
    }

    /** Returns the shortest round-trip digits of the finite positive {@code d}. */
    static Shortest shortest(double d) {
        Shortest fast = fromJava(d);
        if (fast.digits.length() >= 3) {
            return fast;
        }
        for (int p = 1; p <= 17; p++) {
            Shortest s = roundTripping(d, p);
            if (s != null) {
                return s;
            }
        }
        return fast; // unreachable: 17 digits always round-trip
    }

    /** The digits of {@code Double.toString(d)}, d finite and positive. */
    private static Shortest fromJava(double d) {
        String j = Double.toString(d); // "ddd.ddd" or "d.dddE[-]n"
        int e = j.indexOf('E');
        String mant = e < 0 ? j : j.substring(0, e);
        int exp = e < 0 ? 0 : Integer.parseInt(j.substring(e + 1));
        int dot = mant.indexOf('.');
        String intPart = mant.substring(0, dot);
        String frac = mant.substring(dot + 1);
        String all = intPart + frac;
        int point = intPart.length() + exp;
        int lead = 0;
        while (lead < all.length() - 1 && all.charAt(lead) == '0') {
            lead++;
        }
        all = all.substring(lead);
        point -= lead;
        int end = all.length();
        while (end > 1 && all.charAt(end - 1) == '0') {
            end--;
        }
        return new Shortest(all.substring(0, end), point);
    }

    /**
     * Returns the {@code p}-digit decimal closest to {@code d} among those that parse back to
     * {@code d}, or null when none does. Only the two neighbours of {@code d} at {@code p} digits can.
     */
    private static Shortest roundTripping(double d, int p) {
        BigDecimal exact = new BigDecimal(d);
        BigDecimal lo = exact.round(new MathContext(p, RoundingMode.FLOOR));
        BigDecimal hi = exact.round(new MathContext(p, RoundingMode.CEILING));
        boolean loOk = Double.parseDouble(lo.toString()) == d;
        boolean hiOk = Double.parseDouble(hi.toString()) == d;
        BigDecimal pick;
        if (loOk && hiOk) {
            int c = exact.subtract(lo).compareTo(hi.subtract(exact));
            if (c < 0) {
                pick = lo;
            } else if (c > 0) {
                pick = hi;
            } else {
                pick = lo.unscaledValue().testBit(0) ? hi : lo;
            }
        } else if (loOk) {
            pick = lo;
        } else if (hiOk) {
            pick = hi;
        } else {
            return null;
        }
        BigDecimal s = pick.stripTrailingZeros();
        String digits = s.unscaledValue().toString();
        return new Shortest(digits, digits.length() - s.scale());
    }

    /** Appends {@code digits} with point {@code n} laid out by ECMAScript Number::toString (print_float). */
    private static void layout(StringBuilder out, String digits, int n) {
        int k = digits.length();
        if (k <= n && n <= 21) {
            out.append(digits);
            for (int i = k; i < n; i++) {
                out.append('0');
            }
        } else if (0 < n && n <= 21) {
            out.append(digits, 0, n).append('.').append(digits, n, k);
        } else if (-6 < n && n <= 0) {
            out.append("0.");
            for (int i = n; i < 0; i++) {
                out.append('0');
            }
            out.append(digits);
        } else {
            out.append(digits.charAt(0));
            if (k > 1) {
                out.append('.').append(digits, 1, k);
            }
            int e = n - 1;
            out.append('e').append(e < 0 ? '-' : '+').append(Math.abs(e));
        }
    }
}
