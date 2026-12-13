package eco.kernel.elm;

import eco.runtime.Closure;
import eco.runtime.Cons;
import eco.runtime.ElmChar;
import eco.runtime.Empty;
import eco.runtime.JsNumber;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import java.util.ArrayList;

/**
 * The elm/core String kernel ({@code Elm_Kernel_String_*}), ported from the native kernel
 * (elm-kernel-cpp/src/core/StringExports.cpp, String.cpp, runtime/src/allocator/StringOps.*), not
 * from elm/core's JavaScript where they differ (R3 §7).
 *
 * <p>A String value is a {@code java.lang.String} (UTF-16, as Elm's), except that the empty String is
 * only ever {@link Empty#INSTANCE} (D4); every function here takes either and returns Empty for an
 * empty result. Lengths, {@code slice} and {@code indexes} count UTF-16 units. The folds,
 * {@code uncons}, {@code map}, {@code filter}, {@code any}, {@code all}, {@code reverse},
 * {@code split ""} and case mapping go by Char (code point), combining only a valid surrogate pair
 * ({@link Str}). Elm closures are called through their typed entries with the Char raw as a code point
 * ({@link Closure#call_C_C}, {@link Closure#call_C_O}, the fold entries by the accumulator's kind), and a
 * Bool result is read as {@code Boolean.TRUE}. The folds have kernel twins with a raw accumulator
 * ({@code foldl$OJO_J} ..., design_docs/jvm-backend/kernel-twins.md).
 *
 * <p>This class shadows {@code java.lang.String} inside package {@code eco.kernel.elm}; Java text is
 * written {@code java.lang.String} here.
 */
public final class String {
    private String() {}

    // --- Length and concatenation -----------------------------------------------------------------

    /** {@code String.length} (StringExports.cpp:20): UTF-16 units. */
    public static long length(Object str) {
        return Str.in(str).length();
    }

    /** {@code String.append} (StringExports.cpp:31); the same as {@code eco.string.append}. */
    public static Object append(Object a, Object b) {
        return Rt.stringAppend(a, b);
    }

    /**
     * {@code String.join sep strings} (StringOps.cpp:754): the elements with {@code sep} between them;
     * Empty for an empty list or an empty total.
     */
    public static Object join(Object sep, Object strings) {
        java.lang.String s = Str.in(sep);
        StringBuilder sb = new StringBuilder();
        boolean first = true;
        for (Object p = strings; p instanceof Cons c; p = c.tail()) {
            if (!first) {
                sb.append(s);
            }
            first = false;
            sb.append(Str.in(c.head()));
        }
        return Str.out(sb);
    }

    // --- Chars ------------------------------------------------------------------------------------

    /** {@code String.cons} (StringOps.hpp:1893): the Char's units, then {@code str}'s. */
    public static Object cons(int c, Object str) {
        java.lang.String s = Str.in(str);
        StringBuilder sb = new StringBuilder(s.length() + 2);
        Str.appendChar(sb, c);
        return sb.append(s).toString();
    }

    /**
     * {@code String.uncons} (StringOps.cpp:1335): {@code Just (c, rest)} for the first Char (a valid
     * pair combined), or {@code Nothing} for the empty String.
     */
    public static Object uncons(Object str) {
        java.lang.String s = Str.in(str);
        if (s.isEmpty()) {
            return Empty.INSTANCE;
        }
        int cp = s.codePointAt(0);
        Object rest = Str.out(s.substring(Character.charCount(cp)));
        return Shapes.custom(0, new Object[] {Shapes.tuple2CO(cp, rest)});
    }

    /** {@code String.fromList} (String.cpp:50): each Char's units, astral Chars as a pair. */
    public static Object fromList(Object chars) {
        StringBuilder sb = new StringBuilder();
        for (Object p = chars; p instanceof Cons c; p = c.tail()) {
            Str.appendChar(sb, c.headChar());
        }
        return Str.out(sb);
    }

    // --- Slicing ----------------------------------------------------------------------------------

    /**
     * {@code String.slice start end str} (StringOps.cpp:433 {@code sliceMode}): JavaScript slice on
     * UTF-16 units; a negative index counts from the end; both are clamped to the length.
     */
    public static Object slice(long start, long end, Object str) {
        java.lang.String s = Str.in(str);
        long len = s.length();
        if (start < 0) {
            start = Math.max(0, len + start);
        }
        if (end < 0) {
            end = Math.max(0, len + end);
        }
        start = Math.max(0, Math.min(start, len));
        end = Math.max(0, Math.min(end, len));
        if (start >= end) {
            return Empty.INSTANCE;
        }
        return s.substring((int) start, (int) end);
    }

    // --- Splitting --------------------------------------------------------------------------------

    /**
     * {@code String.split sep str} (StringOps.cpp:1160): the pieces between non-overlapping
     * occurrences of {@code sep}, left to right. The empty {@code str} gives {@code [""]}; an empty
     * {@code sep} gives one String per Char (code point), where JavaScript splits units.
     */
    public static Object split(Object sep, Object str) {
        java.lang.String s = Str.in(str);
        if (s.isEmpty()) {
            return Shapes.cons(Empty.INSTANCE, Empty.INSTANCE);
        }
        java.lang.String p = Str.in(sep);
        ArrayList<Object> parts = new ArrayList<>();
        if (p.isEmpty()) {
            for (int i = 0; i < s.length();) {
                int cp = s.codePointAt(i);
                int n = Character.charCount(cp);
                parts.add(s.substring(i, i + n));
                i += n;
            }
            return Str.list(parts);
        }
        int start = 0;
        int at;
        while ((at = s.indexOf(p, start)) >= 0) {
            parts.add(Str.out(s.substring(start, at)));
            start = at + p.length();
        }
        parts.add(Str.out(s.substring(start)));
        return Str.list(parts);
    }

    /**
     * {@code String.lines} (String.cpp:133): split at {@code \r\n}, {@code \r} and {@code \n}; a
     * trailing break gives a final {@code ""}, and the empty String gives {@code [""]}.
     */
    public static Object lines(Object str) {
        java.lang.String s = Str.in(str);
        ArrayList<Object> parts = new ArrayList<>();
        int len = s.length();
        int start = 0;
        int i = 0;
        while (i < len) {
            char c = s.charAt(i);
            if (c == '\r' || c == '\n') {
                parts.add(Str.out(s.substring(start, i)));
                i += (c == '\r' && i + 1 < len && s.charAt(i + 1) == '\n') ? 2 : 1;
                start = i;
            } else {
                i++;
            }
        }
        parts.add(Str.out(s.substring(start)));
        return Str.list(parts);
    }

    /**
     * {@code String.words} (String.cpp:231): trimmed, then split on runs of whitespace
     * ({@link #isJsWhitespace}); a String of only whitespace gives {@code [""]}.
     */
    public static Object words(Object str) {
        java.lang.String s = Str.in(trim(str));
        ArrayList<Object> parts = new ArrayList<>();
        if (s.isEmpty()) {
            parts.add(Empty.INSTANCE);
            return Str.list(parts);
        }
        int len = s.length();
        int start = 0;
        boolean inWord = false;
        for (int i = 0; i <= len; i++) {
            boolean ws = i == len || isJsWhitespace(s.charAt(i));
            if (ws) {
                if (inWord) {
                    parts.add(s.substring(start, i));
                    inWord = false;
                }
            } else if (!inWord) {
                start = i;
                inWord = true;
            }
        }
        return Str.list(parts);
    }

    // --- Transformation ---------------------------------------------------------------------------

    /**
     * {@code String.reverse} (StringOps.hpp:1383): the units reversed, then each low-high pair swapped
     * back, so a valid surrogate pair stays in order and a lone surrogate moves as a unit.
     */
    public static Object reverse(Object str) {
        java.lang.String s = Str.in(str);
        int n = s.length();
        if (n <= 1) {
            return str;
        }
        char[] out = new char[n];
        for (int i = 0; i < n; i++) {
            out[i] = s.charAt(n - 1 - i);
        }
        for (int i = 0; i + 1 < n; i++) {
            if (Character.isLowSurrogate(out[i]) && Character.isHighSurrogate(out[i + 1])) {
                char t = out[i];
                out[i] = out[i + 1];
                out[i + 1] = t;
                i++;
            }
        }
        return new java.lang.String(out);
    }

    /** {@code String.toUpper} (StringOps.hpp:1300): {@link Char#toUpper} per Char; length unchanged. */
    public static Object toUpper(Object str) {
        return caseMap(str, true);
    }

    /** {@code String.toLower} (StringOps.hpp:1342): {@link Char#toLower} per Char; no final-sigma rule. */
    public static Object toLower(Object str) {
        return caseMap(str, false);
    }

    private static Object caseMap(Object str, boolean upper) {
        java.lang.String s = Str.in(str);
        int n = s.length();
        if (n == 0) {
            return Empty.INSTANCE;
        }
        StringBuilder sb = new StringBuilder(n);
        for (int i = 0; i < n;) {
            int cp = s.codePointAt(i);
            i += Character.charCount(cp);
            Str.appendChar(sb, upper ? Str.upper(cp) : Str.lower(cp));
        }
        return sb.toString();
    }

    /**
     * Whether the UTF-16 unit {@code c} is whitespace as JavaScript's {@code \s} defines it
     * ({@code StringOps::isJsWhitespace}, StringOps.hpp:1429): TAB, LF, VT, FF, CR, SPACE, U+00A0,
     * U+1680, U+2000-U+200A, U+2028, U+2029, U+202F, U+205F, U+3000 and U+FEFF. Neither Java's
     * {@code trim()} nor {@code strip()} uses this set.
     */
    static boolean isJsWhitespace(char c) {
        if (c <= 0x20) {
            return c == 0x20 || (c >= 0x09 && c <= 0x0D);
        }
        if (c < 0xA0) {
            return false;
        }
        return c == 0x00A0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) || c == 0x2028
                || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000 || c == 0xFEFF;
    }

    /** {@code String.trim} (StringOps.hpp:1441): without {@link #isJsWhitespace} at either end. */
    public static Object trim(Object str) {
        java.lang.String s = Str.in(str);
        int len = s.length();
        int start = 0;
        while (start < len && isJsWhitespace(s.charAt(start))) {
            start++;
        }
        int end = len;
        while (end > start && isJsWhitespace(s.charAt(end - 1))) {
            end--;
        }
        return Str.out(s.substring(start, end));
    }

    /** {@code String.trimLeft} (StringOps.hpp:1464). */
    public static Object trimLeft(Object str) {
        java.lang.String s = Str.in(str);
        int len = s.length();
        int start = 0;
        while (start < len && isJsWhitespace(s.charAt(start))) {
            start++;
        }
        return Str.out(s.substring(start));
    }

    /** {@code String.trimRight} (StringOps.hpp:1483). */
    public static Object trimRight(Object str) {
        java.lang.String s = Str.in(str);
        int end = s.length();
        while (end > 0 && isJsWhitespace(s.charAt(end - 1))) {
            end--;
        }
        return Str.out(s.substring(0, end));
    }

    // --- Searching (by UTF-16 units) --------------------------------------------------------------

    /** {@code String.startsWith prefix str} (StringOps.cpp:1038); the empty prefix is always true. */
    public static Object startsWith(Object prefix, Object str) {
        return Str.in(str).startsWith(Str.in(prefix)) ? Boolean.TRUE : Boolean.FALSE;
    }

    /** {@code String.endsWith suffix str} (StringOps.cpp:1059); the empty suffix is always true. */
    public static Object endsWith(Object suffix, Object str) {
        return Str.in(str).endsWith(Str.in(suffix)) ? Boolean.TRUE : Boolean.FALSE;
    }

    /** {@code String.contains needle haystack} (StringOps.cpp:1007); the empty needle is always true. */
    public static Object contains(Object needle, Object haystack) {
        return Str.in(haystack).contains(Str.in(needle)) ? Boolean.TRUE : Boolean.FALSE;
    }

    /**
     * {@code String.indexes needle haystack} (StringOps.cpp:1082): the unit indices of the
     * non-overlapping occurrences, the search resuming after each match ({@code indexes "aa" "aaaa"}
     * is {@code [0,2]}); the empty needle gives {@code []}.
     */
    public static Object indexes(Object needle, Object haystack) {
        java.lang.String n = Str.in(needle);
        java.lang.String h = Str.in(haystack);
        if (n.isEmpty()) {
            return Empty.INSTANCE;
        }
        int[] found = new int[8];
        int count = 0;
        int at = 0;
        while ((at = h.indexOf(n, at)) >= 0) {
            if (count == found.length) {
                found = java.util.Arrays.copyOf(found, count * 2);
            }
            found[count++] = at;
            at += n.length();
        }
        // A list of Ints in ConsJ cells, built from the back (no box).
        Object list = Empty.INSTANCE;
        for (int k = count - 1; k >= 0; k--) {
            list = Shapes.cons((long) found[k], list);
        }
        return list;
    }

    // --- Conversion -------------------------------------------------------------------------------

    /**
     * {@code String.toInt} (StringOps.hpp:1691): {@code Just n} only for ASCII text of at most 64
     * units that is an optional {@code +} or {@code -} and then one or more decimal digits, whose value
     * fits in 64 bits; {@code Nothing} otherwise ({@code "+5"} is {@code Just 5}; {@code "+"},
     * {@code "-"}, {@code "+-5"} and {@code " 5"} are {@code Nothing}).
     */
    public static Object toInt(Object str) {
        java.lang.String s = Str.in(str);
        int len = s.length();
        if (len == 0 || len > 64) {
            return Empty.INSTANCE;
        }
        char c0 = s.charAt(0);
        int digits = (c0 == '+' || c0 == '-') ? 1 : 0;
        if (digits == len) {
            return Empty.INSTANCE;
        }
        for (int i = digits; i < len; i++) {
            char c = s.charAt(i);
            if (c < '0' || c > '9') {
                return Empty.INSTANCE;
            }
        }
        long v;
        try {
            v = Long.parseLong(s, 10);
        } catch (NumberFormatException e) {
            return Empty.INSTANCE; // out of 64-bit range
        }
        return Shapes.customJ(0, v); // Just v
    }

    /**
     * {@code String.toFloat} (StringOps.hpp:1728), elm/core's {@code _String_toFloat} on the native
     * {@code strtod}: {@code Nothing} for empty, non-ASCII or longer than 127 units, or holding white
     * space or an {@code x}, {@code b} or {@code o}; {@code Just} infinity for {@code Infinity} with an
     * optional sign; otherwise {@code Just} the value of the whole text read as a decimal
     * floating-point literal ({@code [+-]? (d+ (. d*)? | . d+) ([eE] [+-]? d+)?}), overflow giving
     * infinity and underflow 0, and {@code Nothing} when the text is not entirely such a literal
     * ({@code "1e"}, {@code "."}, {@code "inf"}, {@code "NaN"}, {@code "1d"}, {@code "0x1p3"}).
     */
    public static Object toFloat(Object str) {
        java.lang.String s = Str.in(str);
        int len = s.length();
        if (len == 0 || len > 127) {
            return Empty.INSTANCE;
        }
        int body = 0;
        char c0 = s.charAt(0);
        if (c0 == '+' || c0 == '-') {
            body = 1;
        }
        if (s.regionMatches(body, "Infinity", 0, 8) && len == body + 8) {
            return justFloat(c0 == '-' ? Double.NEGATIVE_INFINITY : Double.POSITIVE_INFINITY);
        }
        int i = body;
        int intDigits = 0;
        while (i < len && isDigit(s.charAt(i))) {
            i++;
            intDigits++;
        }
        int fracDigits = 0;
        if (i < len && s.charAt(i) == '.') {
            i++;
            while (i < len && isDigit(s.charAt(i))) {
                i++;
                fracDigits++;
            }
        }
        if (intDigits + fracDigits == 0) {
            return Empty.INSTANCE;
        }
        if (i < len && (s.charAt(i) == 'e' || s.charAt(i) == 'E')) {
            int j = i + 1;
            if (j < len && (s.charAt(j) == '+' || s.charAt(j) == '-')) {
                j++;
            }
            int expDigits = 0;
            while (j < len && isDigit(s.charAt(j))) {
                j++;
                expDigits++;
            }
            if (expDigits > 0) {
                i = j;
            }
        }
        if (i != len) {
            return Empty.INSTANCE;
        }
        // The text is now a plain decimal literal, which Double.parseDouble rounds correctly, as
        // strtod does, with overflow to infinity and underflow to 0 or a subnormal.
        return justFloat(Double.parseDouble(s));
    }

    private static boolean isDigit(char c) {
        return c >= '0' && c <= '9';
    }

    private static Object justFloat(double d) {
        return Shapes.customD(0, d); // Just d
    }

    /** {@code String.fromNumber} at an unknown number type (String.cpp:388): an Int or a Float box. */
    public static Object fromNumber(Object n) {
        if (n instanceof Long l) {
            return fromNumber_Int(l.longValue());
        }
        if (n instanceof Double d) {
            return fromNumber_Float(d.doubleValue());
        }
        return Empty.INSTANCE;
    }

    /** {@code String.fromInt} (StringExports.cpp:146): decimal; the same as {@code eco.string.from_int}. */
    public static Object fromNumber_Int(long n) {
        return Rt.stringFromInt(n);
    }

    /** {@code String.fromFloat} (StringExports.cpp:151): JavaScript {@code Number#toString} ({@link JsNumber}). */
    public static Object fromNumber_Float(double n) {
        return JsNumber.toString(n);
    }

    // --- Higher-order: the callback's typed entries (phase 4 G8, sub-plan 04) ----------------------
    //
    // A Char is handed to the callback raw, as a code point, through the typed entry of the kinds held:
    // map `call_C_C`, the predicates `call_C_O` (Bool is O), the folds `call_C?_?` by the accumulator's
    // kind. A closure whose stage has another signature answers through the base entries (closures.md
    // §2), so every choice is correct.

    /** {@code String.map f str} (StringExports.cpp:297): {@code f} on each Char, results written out. */
    public static Object map(Object f, Object str) {
        java.lang.String s = Str.in(str);
        int n = s.length();
        if (n == 0) {
            return Empty.INSTANCE;
        }
        Closure c = (Closure) f;
        StringBuilder sb = new StringBuilder(n);
        for (int i = 0; i < n;) {
            int cp = s.codePointAt(i);
            i += Character.charCount(cp);
            Str.appendChar(sb, c.call_C_C(cp));
        }
        return Str.out(sb);
    }

    /**
     * {@code String.filter p str} (StringExports.cpp:329): the Chars for which {@code p} is True, each
     * kept as its own units (a lone surrogate stays as it was).
     */
    public static Object filter(Object p, Object str) {
        java.lang.String s = Str.in(str);
        int n = s.length();
        if (n == 0) {
            return Empty.INSTANCE;
        }
        Closure c = (Closure) p;
        StringBuilder sb = new StringBuilder(n);
        for (int i = 0; i < n;) {
            int start = i;
            int cp = s.codePointAt(i);
            i += Character.charCount(cp);
            if (c.call_C_O(cp) == Boolean.TRUE) {
                sb.append(s, start, i);
            }
        }
        return Str.out(sb);
    }

    /** {@code String.any p str} (StringExports.cpp:364): stops at the first True. */
    public static Object any(Object p, Object str) {
        java.lang.String s = Str.in(str);
        Closure c = (Closure) p;
        for (int i = 0; i < s.length();) {
            int cp = s.codePointAt(i);
            i += Character.charCount(cp);
            if (c.call_C_O(cp) == Boolean.TRUE) {
                return Boolean.TRUE;
            }
        }
        return Boolean.FALSE;
    }

    /** {@code String.all p str} (StringExports.cpp:394): stops at the first False. */
    public static Object all(Object p, Object str) {
        java.lang.String s = Str.in(str);
        Closure c = (Closure) p;
        for (int i = 0; i < s.length();) {
            int cp = s.codePointAt(i);
            i += Character.charCount(cp);
            if (c.call_C_O(cp) != Boolean.TRUE) {
                return Boolean.FALSE;
            }
        }
        return Boolean.TRUE;
    }

    /**
     * {@code String.foldl f acc str} (StringExports.cpp:424): {@code f c acc} for each Char from the start.
     * The accumulator's kind is the callback's result kind ({@code b} in {@code Char -> b -> b}; a Long is
     * only ever an Int, D4), so a boxed Int, Float or Char accumulator is folded raw through the twin of
     * its kind (kernel-twins.md) and boxed once at the end.
     */
    public static Object foldl(Object f, Object acc, Object str) {
        return switch (acc) {
            case Long l -> Long.valueOf(foldl$OJO_J(f, l.longValue(), str));
            case Double d -> Double.valueOf(foldl$ODO_D(f, d.doubleValue(), str));
            case ElmChar ch -> ElmChar.of(foldl$OCO_C(f, ch.code, str));
            default -> {
                java.lang.String s = Str.in(str);
                Closure c = (Closure) f;
                Object r = acc;
                for (int i = 0; i < s.length();) {
                    int cp = s.codePointAt(i);
                    i += Character.charCount(cp);
                    r = c.call_CO_O(cp, r);
                }
                yield r;
            }
        };
    }

    /** Twin of {@link #foldl} with an Int accumulator and result (kernel-twins.md): {@code call_CJ_J}. */
    public static long foldl$OJO_J(Object f, long acc, Object str) {
        java.lang.String s = Str.in(str);
        Closure c = (Closure) f;
        for (int i = 0; i < s.length();) {
            int cp = s.codePointAt(i);
            i += Character.charCount(cp);
            acc = c.call_CJ_J(cp, acc);
        }
        return acc;
    }

    /** Twin of {@link #foldl} with a Float accumulator and result: {@code call_CD_D}. */
    public static double foldl$ODO_D(Object f, double acc, Object str) {
        java.lang.String s = Str.in(str);
        Closure c = (Closure) f;
        for (int i = 0; i < s.length();) {
            int cp = s.codePointAt(i);
            i += Character.charCount(cp);
            acc = c.call_CD_D(cp, acc);
        }
        return acc;
    }

    /** Twin of {@link #foldl} with a Char accumulator and result: {@code call_CC_C}. */
    public static int foldl$OCO_C(Object f, int acc, Object str) {
        java.lang.String s = Str.in(str);
        Closure c = (Closure) f;
        for (int i = 0; i < s.length();) {
            int cp = s.codePointAt(i);
            i += Character.charCount(cp);
            acc = c.call_CC_C(cp, acc);
        }
        return acc;
    }

    /**
     * {@code String.foldr f acc str} (StringExports.cpp:457): {@code f c acc} for each Char from the
     * end; a low surrogate combines only with a high one before it. Accumulator kinds as {@link #foldl}.
     */
    public static Object foldr(Object f, Object acc, Object str) {
        return switch (acc) {
            case Long l -> Long.valueOf(foldr$OJO_J(f, l.longValue(), str));
            case Double d -> Double.valueOf(foldr$ODO_D(f, d.doubleValue(), str));
            case ElmChar ch -> ElmChar.of(foldr$OCO_C(f, ch.code, str));
            default -> {
                java.lang.String s = Str.in(str);
                Closure c = (Closure) f;
                Object r = acc;
                for (int i = s.length(); i > 0;) {
                    int cp = s.codePointBefore(i);
                    i -= Character.charCount(cp);
                    r = c.call_CO_O(cp, r);
                }
                yield r;
            }
        };
    }

    /** Twin of {@link #foldr} with an Int accumulator and result: {@code call_CJ_J}. */
    public static long foldr$OJO_J(Object f, long acc, Object str) {
        java.lang.String s = Str.in(str);
        Closure c = (Closure) f;
        for (int i = s.length(); i > 0;) {
            int cp = s.codePointBefore(i);
            i -= Character.charCount(cp);
            acc = c.call_CJ_J(cp, acc);
        }
        return acc;
    }

    /** Twin of {@link #foldr} with a Float accumulator and result: {@code call_CD_D}. */
    public static double foldr$ODO_D(Object f, double acc, Object str) {
        java.lang.String s = Str.in(str);
        Closure c = (Closure) f;
        for (int i = s.length(); i > 0;) {
            int cp = s.codePointBefore(i);
            i -= Character.charCount(cp);
            acc = c.call_CD_D(cp, acc);
        }
        return acc;
    }

    /** Twin of {@link #foldr} with a Char accumulator and result: {@code call_CC_C}. */
    public static int foldr$OCO_C(Object f, int acc, Object str) {
        java.lang.String s = Str.in(str);
        Closure c = (Closure) f;
        for (int i = s.length(); i > 0;) {
            int cp = s.codePointBefore(i);
            i -= Character.charCount(cp);
            acc = c.call_CC_C(cp, acc);
        }
        return acc;
    }
}
