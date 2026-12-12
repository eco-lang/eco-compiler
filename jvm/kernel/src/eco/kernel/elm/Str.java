package eco.kernel.elm;

import eco.runtime.Cons;
import eco.runtime.Empty;
import eco.runtime.Rt;
import eco.runtime.Shapes;

/**
 * Helpers the String and Char kernels share: the String boundary (D4: the empty String is only ever
 * {@link Empty#INSTANCE}, never a zero-length {@code java.lang.String}), Char to UTF-16 encoding and
 * Unicode simple case mapping (KERN_008).
 *
 * <p>Decoding UTF-16 to Chars combines only a valid high-then-low surrogate pair; a lone surrogate is
 * its own Char ({@code StringOps::nextCodePoint}/{@code prevCodePoint}, StringOps.hpp:460-480).
 * {@link Character#codePointAt(CharSequence, int)} and {@link Character#codePointBefore(CharSequence,
 * int)} do exactly that, and a decoded Char is two units exactly when it is above 0xFFFF.
 */
public final class Str {
    private Str() {}

    /** The Java text of a String value: {@code ""} for Empty ({@link Rt#str}). */
    public static java.lang.String in(Object v) {
        return Rt.str(v);
    }

    /** The String value of {@code s}: Empty for {@code ""} ({@link Rt#fromJavaString}). */
    public static Object out(java.lang.String s) {
        return Rt.fromJavaString(s);
    }

    /** The String value of the text in {@code sb}: Empty when it is empty. */
    public static Object out(StringBuilder sb) {
        return sb.length() == 0 ? Empty.INSTANCE : sb.toString();
    }

    /**
     * Appends the Char {@code cp} as UTF-16 ({@code CaseMap::writeUnits}, CaseMap.hpp:45-58): one unit
     * below 0x10000 (a surrogate value as its own unit), a pair up to 0x10FFFF, and U+FFFD for a value
     * above that (read unsigned, so a negative int is above it).
     */
    public static void appendChar(StringBuilder sb, int cp) {
        if (cp < 0 || cp > 0x10FFFF) {
            sb.append('�');
        } else if (cp < 0x10000) {
            sb.append((char) cp);
        } else {
            int v = cp - 0x10000;
            sb.append((char) (0xD800 + (v >>> 10)));
            sb.append((char) (0xDC00 + (v & 0x3FF)));
        }
    }

    /** The one-Char String of {@code cp} ({@code String.fromChar}, {@code StringOps::fromChar}). */
    public static Object fromChar(int cp) {
        StringBuilder sb = new StringBuilder(2);
        appendChar(sb, cp);
        return sb.toString();
    }

    /** {@code Char.toUpper}: the simple uppercase mapping of {@code cp} ({@code CaseMap::upper}). */
    public static int upper(int cp) {
        if (cp >= 0 && cp < 0x80) {
            return (cp >= 'a' && cp <= 'z') ? cp - 32 : cp;
        }
        return lookup(CaseTables.UPPER_FROM, CaseTables.UPPER_TO, cp);
    }

    /** {@code Char.toLower}: the simple lowercase mapping of {@code cp} ({@code CaseMap::lower}). */
    public static int lower(int cp) {
        if (cp >= 0 && cp < 0x80) {
            return (cp >= 'A' && cp <= 'Z') ? cp + 32 : cp;
        }
        return lookup(CaseTables.LOWER_FROM, CaseTables.LOWER_TO, cp);
    }

    private static int lookup(int[] from, int[] to, int cp) {
        int i = java.util.Arrays.binarySearch(from, cp);
        return i >= 0 ? to[i] : cp;
    }

    /** The Elm list of {@code items} in order, ending in Empty; built from the end, without recursion. */
    static Object list(java.util.List<Object> items) {
        Object result = Empty.INSTANCE;
        for (int i = items.size() - 1; i >= 0; i--) {
            result = Shapes.cons(items.get(i), result);
        }
        return result;
    }
}
