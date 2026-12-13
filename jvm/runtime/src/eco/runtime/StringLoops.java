package eco.runtime;

/**
 * The small helpers that the String template loops generated at the call site use (JVM phase 5 H12;
 * runtime/src/codegen/jvm/EcoToJvmString.cpp): the flat form of a String operand, its length, a
 * code-point append that returns nothing, and the two halves of elm/parser's {@code isSubChar}.
 * The loops themselves read code points through {@link EStr#codePointAt} and
 * {@link EStr#codePointBefore}, which decode as native (a high surrogate followed by a low one is
 * one Char; any other unit, a lone surrogate included, is a Char of its own value).
 */
public final class StringLoops {
    private StringLoops() {}

    /** The flat form of the Elm String {@code s} (a rope flattened once and cached), or null for Empty. */
    public static EStr flat(Object s) {
        if (s instanceof EStr e) {
            return e;
        }
        return EStrs.flat(s);
    }

    /** The length in UTF-16 units of a {@link #flat} result (0 for null, the empty String). */
    public static int length(EStr e) {
        return e == null ? 0 : e.length();
    }

    /** Appends the Char {@code cp} to {@code b} ({@link EStrBuilder#appendCodePoint}). */
    public static void append(EStrBuilder b, int cp) {
        b.appendCodePoint(cp);
    }

    /**
     * The Char that {@code isSubChar} passes to its predicate at {@code offset} of the flat String
     * {@code e} (ParserExports.cpp:188-232), or -1 when {@code offset} is outside it.
     */
    public static int subCharAt(EStr e, long offset) {
        if (e == null || offset < 0 || offset >= e.length()) {
            return -1;
        }
        return e.codePointAt((int) offset);
    }

    /**
     * {@code isSubChar}'s result after its predicate accepted the Char {@code cp} at {@code offset}:
     * -2 for a newline, else the offset after it, 2 units on for any surrogate first unit (a lone one
     * too), 1 otherwise.
     */
    public static long subCharNext(EStr e, long offset, int cp) {
        if (cp == '\n') {
            return -2;
        }
        return offset + ((e.unitAt((int) offset) & 0xF800) == 0xD800 ? 2 : 1);
    }
}
