package eco.kernel.elm;

import eco.runtime.ChunkBuilder;
import eco.runtime.Closure;
import eco.runtime.Cons;
import eco.runtime.EStr;
import eco.runtime.EStrBuilder;
import eco.runtime.EStrs;
import eco.runtime.ElmChar;
import eco.runtime.Empty;
import eco.runtime.ListChunk;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import java.util.Arrays;

/**
 * The elm/core String kernel ({@code Elm_Kernel_String_*}), ported from the native kernel
 * (elm-kernel-cpp/src/core/StringExports.cpp, String.cpp, runtime/src/allocator/StringOps.*), not
 * from elm/core's JavaScript where they differ (R3 §7).
 *
 * <p>A String value is {@link Empty#INSTANCE} (the only empty String), an {@link EStr} (flat: a
 * byte form, every unit below 0x80, or a char form) or an {@code ERope} (phase-5 H1, H2). Every
 * function works on those directly ({@link EStrs}; sub-plan 03): no {@code java.lang.String} is made
 * on the way. A {@code java.lang.String} argument (a literal of generated code until H6 lands) is
 * converted once at entry ({@link Rt#estr}). Positions and lengths count UTF-16 units; slices share
 * or copy by H4 ({@link EStrs#sub}); the rest of {@code uncons} always shares. The folds,
 * {@code uncons}, {@code map}, {@code filter}, {@code any}, {@code all}, {@code reverse},
 * {@code split ""} and case mapping go by Char (code point), combining only a valid surrogate pair
 * (StringOps.hpp:449-506): a byte-form String is walked byte by byte, a char-form one unit by unit,
 * and a rope is flattened once (the copy is cached in the node, H4).
 *
 * <p>Elm closures are called through their typed entries with the Char raw as a code point
 * ({@link Closure#call_C_C}, {@link Closure#call_C_O}, the fold entries by the accumulator's kind),
 * and a Bool result is read as {@code Boolean.TRUE}. The folds have kernel twins with a raw
 * accumulator ({@code foldl$OJO_J} ..., design_docs/jvm-backend/closures-and-calls.md §14).
 *
 * <p>This class shadows {@code java.lang.String} inside package {@code eco.kernel.elm}; Java text is
 * written {@code java.lang.String} here.
 */
public final class String {
    private String() {}

    /** The flat form of a String value, or null for Empty (a rope's flat copy is cached, H4). */
    private static EStr flat(Object str) {
        return EStrs.flat(Rt.estr(str));
    }

    // --- Length and concatenation -----------------------------------------------------------------

    /** {@code String.length} (StringExports.cpp:20): UTF-16 units. */
    public static long length(Object str) {
        return EStrs.length(Rt.estr(str));
    }

    /** {@code String.append} (StringExports.cpp:31); the same as {@code eco.string.append}. */
    public static Object append(Object a, Object b) {
        return EStrs.append(Rt.estr(a), Rt.estr(b));
    }

    /**
     * {@code String.join sep strings} (StringOps.cpp:651-754): the elements with {@code sep} between
     * them; Empty for an empty list or an empty total. Up to native's flatten limit one flat copy,
     * above it a balanced rope ({@link EStrs#joinArray}).
     */
    public static Object join(Object sep, Object strings) {
        Object[] parts = new Object[8];
        int n = 0;
        for (Object p = strings; p instanceof Cons c; ) {
            ListChunk ch = c.chunk();
            if (ch == null) {
                if (n == parts.length) {
                    parts = Arrays.copyOf(parts, n * 2);
                }
                parts[n++] = Rt.estr(c.head());
                p = c.tail();
                continue;
            }
            // A chunk run (JVM phase 6 K7): read by index, no view per element.
            int r = ch.run();
            if (n + r > parts.length) {
                parts = Arrays.copyOf(parts, Math.max(n + r, n * 2));
            }
            for (int k = 0; k < r; k++) {
                parts[n++] = Rt.estr(ch.headAt(k));
            }
            p = ch.next();
        }
        return EStrs.joinArray(Rt.estr(sep), parts, 0, n);
    }

    // --- Chars ------------------------------------------------------------------------------------

    /**
     * {@code String.cons} (StringOps.hpp:1893): the Char's units, then {@code str}'s, as one new flat
     * String (native always copies; byte form when both are ASCII).
     */
    public static Object cons(int c, Object str) {
        return EStrs.cons(c, Rt.estr(str));
    }

    /**
     * {@code String.uncons} (StringOps.cpp:1335): {@code Just (c, rest)} for the first Char (a valid
     * pair combined), or {@code Nothing} for the empty String. The rest always shares the source
     * array (O(1) whatever the length; native {@code unconsRest}).
     */
    public static Object uncons(Object str) {
        Object s = Rt.estr(str);
        int c = EStrs.unconsChar(s);
        if (c < 0) {
            return Empty.INSTANCE;
        }
        return Shapes.customO(0, Shapes.tuple2CO(c, EStrs.unconsRest(s)));

    }

    /**
     * {@code unconsChar s} (H9; native {@code Elm_Kernel_String_unconsChar}, StringOps.cpp:1298): the
     * first Char of {@code s}, or -1 when {@code s} is empty. With {@link #unconsRest}, the fused
     * form of {@code String.uncons} that eco-jvmc emits.
     */
    public static int unconsChar(Object s) {
        return EStrs.unconsChar(Rt.estr(s));
    }

    /**
     * {@code unconsRest s} (H9; native {@code unconsRest}, StringOps.cpp:1306): {@code s} after its
     * first Char, sharing the source; Empty when nothing is left or {@code s} is empty.
     */
    public static Object unconsRest(Object s) {
        return EStrs.unconsRest(Rt.estr(s));
    }

    /**
     * {@code charFrom n s} (H9): {@code unconsChar (String.dropLeft n s)} without making the dropped
     * String: the Char at unit {@code max(n, 0)} (a lone low surrogate when {@code n} cuts a pair),
     * or -1 when {@code n >= length s}.
     */
    public static int charFrom(long n, Object s) {
        return EStrs.charFrom(n, Rt.estr(s));
    }

    /**
     * {@code restFrom n s} (H9): {@code unconsRest (String.dropLeft n s)}, sharing the source; Empty
     * when nothing is left after that Char.
     */
    public static Object restFrom(long n, Object s) {
        return EStrs.restFrom(n, Rt.estr(s));
    }

    /** {@code String.fromList} (String.cpp:50): each Char's units, astral Chars as a pair. */
    public static Object fromList(Object chars) {
        EStrBuilder sb = new EStrBuilder();
        for (Object p = chars; p instanceof Cons c; ) {
            ListChunk ch = c.chunk();
            if (ch == null) {
                sb.appendCodePoint(c.headChar());
                p = c.tail();
            } else {
                // A chunk run (JVM phase 6 K7): read by index, no view per element.
                for (int k = 0, r = ch.run(); k < r; k++) {
                    sb.appendCodePoint(ch.charAt(k));
                }
                p = ch.next();
            }
        }
        return sb.build();
    }

    // --- Slicing ----------------------------------------------------------------------------------

    /**
     * {@code String.slice start end str} (StringOps.cpp:433 {@code sliceMode}): JavaScript slice on
     * UTF-16 units; a negative index counts from the end; both are clamped to the length. At most
     * 128 units are copied, a longer slice shares the root array (H4): O(1).
     */
    public static Object slice(long start, long end, Object str) {
        return EStrs.slice(start, end, Rt.estr(str));
    }

    // --- Splitting --------------------------------------------------------------------------------

    /**
     * {@code String.split sep str} (StringOps.cpp:1160): the pieces between non-overlapping
     * occurrences of {@code sep}, left to right, each a slice of {@code str} (H4). The empty
     * {@code str} gives {@code [""]}; an empty {@code sep} gives one String per Char (code point),
     * where JavaScript splits units.
     */
    public static Object split(Object sep, Object str) {
        EStr s = flat(str);
        if (s == null) {
            return Shapes.cons(Empty.INSTANCE, Empty.INSTANCE);
        }
        Object p = Rt.estr(sep);
        int len = s.length();
        Parts parts = new Parts();
        if (p == Empty.INSTANCE) {
            for (int i = 0; i < len;) {
                int k = EStrs.unitCount(s.codePointAt(i));
                parts.add(EStrs.sub(s, i, i + k));
                i += k;
            }
            return parts.list();
        }
        int m = EStrs.length(p);
        int start = 0;
        int at;
        while ((at = EStrs.indexOf(s, p, start)) >= 0) {
            parts.add(EStrs.sub(s, start, at));
            start = at + m;
        }
        parts.add(EStrs.sub(s, start, len));
        return parts.list();
    }

    /**
     * {@code String.lines} (String.cpp:133): split at {@code \r\n}, {@code \r} and {@code \n}; a
     * trailing break gives a final {@code ""}, and the empty String gives {@code [""]}.
     */
    public static Object lines(Object str) {
        EStr s = flat(str);
        Parts parts = new Parts();
        if (s == null) {
            parts.add(Empty.INSTANCE);
            return parts.list();
        }
        int len = s.length();
        int start = 0;
        int i = 0;
        while (i < len) {
            int c = s.unitAt(i);
            if (c == '\r' || c == '\n') {
                parts.add(EStrs.sub(s, start, i));
                i += (c == '\r' && i + 1 < len && s.unitAt(i + 1) == '\n') ? 2 : 1;
                start = i;
            } else {
                i++;
            }
        }
        parts.add(EStrs.sub(s, start, len));
        return parts.list();
    }

    /**
     * {@code String.words} (String.cpp:231): trimmed, then split on runs of whitespace
     * ({@link #isJsWhitespace}); a String of only whitespace gives {@code [""]}.
     */
    public static Object words(Object str) {
        EStr s = flat(trim(str));
        Parts parts = new Parts();
        if (s == null) {
            parts.add(Empty.INSTANCE);
            return parts.list();
        }
        int len = s.length();
        int start = 0;
        boolean inWord = false;
        for (int i = 0; i <= len; i++) {
            boolean ws = i == len || isJsWhitespace(s.unitAt(i));
            if (ws) {
                if (inWord) {
                    parts.add(EStrs.sub(s, start, i));
                    inWord = false;
                }
            } else if (!inWord) {
                start = i;
                inWord = true;
            }
        }
        return parts.list();
    }

    /**
     * A growable array of the parts of a split, made into an Elm list: a chunk chain from
     * {@link ChunkBuilder#MIN} parts (JVM phase 6 plan 04 S4, as natively), else cells.
     */
    private static final class Parts {
        private Object[] a = new Object[8];
        private int n;

        void add(Object v) {
            if (n == a.length) {
                a = Arrays.copyOf(a, n * 2);
            }
            a[n++] = v;
        }

        Object list() {
            return ChunkBuilder.ofArray(a, 0, n, Empty.INSTANCE);
        }
    }

    // --- Transformation ---------------------------------------------------------------------------

    /**
     * {@code String.reverse} (StringOps.hpp:1383): the units reversed, then each low-high pair swapped
     * back, so a valid surrogate pair stays in order and a lone surrogate moves as a unit. A byte-form
     * String gives the reversed bytes (native: a reversed UTF-8 form).
     */
    public static Object reverse(Object str) {
        Object v = Rt.estr(str);
        EStr s = EStrs.flat(v);
        if (s == null || s.length() == 1) {
            return v;
        }
        int n = s.length();
        int o = s.offset();
        byte[] a = s.asciiArray();
        if (a != null) {
            byte[] out = new byte[n];
            for (int i = 0; i < n; i++) {
                out[i] = a[o + n - 1 - i];
            }
            return EStrs.ownAscii(out, 0, n);
        }
        char[] w = s.wideArray();
        char[] out = new char[n];
        for (int i = 0; i < n; i++) {
            out[i] = w[o + n - 1 - i];
        }
        for (int i = 0; i + 1 < n; i++) {
            if (Character.isLowSurrogate(out[i]) && Character.isHighSurrogate(out[i + 1])) {
                char t = out[i];
                out[i] = out[i + 1];
                out[i + 1] = t;
                i++;
            }
        }
        return EStrs.ownUnits(out, 0, n);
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
        EStr s = flat(str);
        if (s == null) {
            return Empty.INSTANCE;
        }
        int n = s.length();
        int o = s.offset();
        byte[] a = s.asciiArray();
        if (a != null) {
            byte[] out = new byte[n];
            int lo = upper ? 'a' : 'A';
            for (int i = 0; i < n; i++) {
                int c = a[o + i];
                out[i] = (byte) (c - lo < 26 && c >= lo ? c ^ 0x20 : c);
            }
            return EStrs.ownAscii(out, 0, n);
        }
        char[] w = s.wideArray();
        EStrBuilder sb = new EStrBuilder(n);
        for (int i = o, end = o + n; i < end;) {
            int cp = cpAt(w, i, end);
            i += EStrs.unitCount(cp);
            sb.appendCodePoint(upper ? Str.upper(cp) : Str.lower(cp));
        }
        return sb.build();
    }

    /**
     * Whether the UTF-16 unit {@code c} is whitespace as JavaScript's {@code \s} defines it
     * ({@code StringOps::isJsWhitespace}, StringOps.hpp:1429): TAB, LF, VT, FF, CR, SPACE, U+00A0,
     * U+1680, U+2000-U+200A, U+2028, U+2029, U+202F, U+205F, U+3000 and U+FEFF. Neither Java's
     * {@code trim()} nor {@code strip()} uses this set.
     */
    static boolean isJsWhitespace(int c) {
        if (c <= 0x20) {
            return c == 0x20 || (c >= 0x09 && c <= 0x0D);
        }
        if (c < 0xA0) {
            return false;
        }
        return c == 0x00A0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) || c == 0x2028
                || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000 || c == 0xFEFF;
    }

    /**
     * {@code String.trim} (StringOps.hpp:1441): without {@link #isJsWhitespace} at either end; the
     * String itself when nothing is removed, else a slice (H4).
     */
    public static Object trim(Object str) {
        Object v = Rt.estr(str);
        EStr s = EStrs.flat(v);
        if (s == null) {
            return v;
        }
        int len = s.length();
        int start = 0;
        while (start < len && isJsWhitespace(s.unitAt(start))) {
            start++;
        }
        int end = len;
        while (end > start && isJsWhitespace(s.unitAt(end - 1))) {
            end--;
        }
        return start == 0 && end == len ? v : EStrs.sub(s, start, end);
    }

    /** {@code String.trimLeft} (StringOps.hpp:1464). */
    public static Object trimLeft(Object str) {
        Object v = Rt.estr(str);
        EStr s = EStrs.flat(v);
        if (s == null) {
            return v;
        }
        int len = s.length();
        int start = 0;
        while (start < len && isJsWhitespace(s.unitAt(start))) {
            start++;
        }
        return start == 0 ? v : EStrs.sub(s, start, len);
    }

    /** {@code String.trimRight} (StringOps.hpp:1483). */
    public static Object trimRight(Object str) {
        Object v = Rt.estr(str);
        EStr s = EStrs.flat(v);
        if (s == null) {
            return v;
        }
        int len = s.length();
        int end = len;
        while (end > 0 && isJsWhitespace(s.unitAt(end - 1))) {
            end--;
        }
        return end == len ? v : EStrs.sub(s, 0, end);
    }

    // --- Searching (by UTF-16 units) --------------------------------------------------------------

    /** {@code String.startsWith prefix str} (StringOps.cpp:1038); the empty prefix is always true. */
    public static Object startsWith(Object prefix, Object str) {
        return EStrs.startsWith(Rt.estr(str), Rt.estr(prefix)) ? Boolean.TRUE : Boolean.FALSE;
    }

    /** {@code String.endsWith suffix str} (StringOps.cpp:1059); the empty suffix is always true. */
    public static Object endsWith(Object suffix, Object str) {
        return EStrs.endsWith(Rt.estr(str), Rt.estr(suffix)) ? Boolean.TRUE : Boolean.FALSE;
    }

    /** {@code String.contains needle haystack} (StringOps.cpp:1007); the empty needle is always true. */
    public static Object contains(Object needle, Object haystack) {
        return EStrs.indexOf(Rt.estr(haystack), Rt.estr(needle), 0) >= 0 ? Boolean.TRUE : Boolean.FALSE;
    }

    /**
     * {@code String.indexes needle haystack} (StringOps.cpp:1082): the unit indices of the
     * non-overlapping occurrences, the search resuming after each match ({@code indexes "aa" "aaaa"}
     * is {@code [0,2]}); the empty needle gives {@code []}.
     */
    public static Object indexes(Object needle, Object haystack) {
        Object n = Rt.estr(needle);
        if (n == Empty.INSTANCE) {
            return Empty.INSTANCE;
        }
        EStr h = flat(haystack);
        if (h == null) {
            return Empty.INSTANCE;
        }
        int m = EStrs.length(n);
        int[] found = new int[8];
        int count = 0;
        int at = 0;
        while ((at = EStrs.indexOf(h, n, at)) >= 0) {
            if (count == found.length) {
                found = Arrays.copyOf(found, count * 2);
            }
            found[count++] = at;
            at += m;
        }
        // A list of Ints, no box: a chunk chain from ChunkBuilder.MIN indices (plan 04 S4, as natively),
        // else ConsJ cells built from the back.
        if (ChunkBuilder.worth(count)) {
            ChunkBuilder b = ChunkBuilder.forward(count, Empty.INSTANCE);
            for (int k = 0; k < count; k++) {
                b.addJ(found[k]);
            }
            return b.finish();
        }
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
     * {@code "-"}, {@code "+-5"} and {@code " 5"} are {@code Nothing}). Read from the units directly.
     */
    public static Object toInt(Object str) {
        EStr s = flat(str);
        if (s == null || s.length() > 64) {
            return Empty.INSTANCE;
        }
        int len = s.length();
        int c0 = s.unitAt(0);
        boolean neg = c0 == '-';
        int i = (c0 == '+' || neg) ? 1 : 0;
        if (i == len) {
            return Empty.INSTANCE;
        }
        // Accumulated negative, so Long.MIN_VALUE is reachable; any overflow is Nothing.
        long v = 0;
        for (; i < len; i++) {
            int d = s.unitAt(i) - '0';
            if (d < 0 || d > 9) {
                return Empty.INSTANCE;
            }
            if (v < Long.MIN_VALUE / 10) {
                return Empty.INSTANCE;
            }
            v *= 10;
            if (v < Long.MIN_VALUE + d) {
                return Empty.INSTANCE;
            }
            v -= d;
        }
        if (!neg) {
            if (v == Long.MIN_VALUE) {
                return Empty.INSTANCE;
            }
            v = -v;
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
     * The units are validated in place; only a valid literal (at most 127 ASCII units) is handed to
     * {@link Double#parseDouble} as Java text.
     */
    public static Object toFloat(Object str) {
        EStr s = flat(str);
        if (s == null || s.length() > 127) {
            return Empty.INSTANCE;
        }
        int len = s.length();
        int body = 0;
        int c0 = s.unitAt(0);
        if (c0 == '+' || c0 == '-') {
            body = 1;
        }
        if (len == body + 8 && isInfinity(s, body)) {
            return justFloat(c0 == '-' ? Double.NEGATIVE_INFINITY : Double.POSITIVE_INFINITY);
        }
        int i = body;
        int intDigits = 0;
        while (i < len && isDigit(s.unitAt(i))) {
            i++;
            intDigits++;
        }
        int fracDigits = 0;
        if (i < len && s.unitAt(i) == '.') {
            i++;
            while (i < len && isDigit(s.unitAt(i))) {
                i++;
                fracDigits++;
            }
        }
        if (intDigits + fracDigits == 0) {
            return Empty.INSTANCE;
        }
        if (i < len && (s.unitAt(i) == 'e' || s.unitAt(i) == 'E')) {
            int j = i + 1;
            if (j < len && (s.unitAt(j) == '+' || s.unitAt(j) == '-')) {
                j++;
            }
            int expDigits = 0;
            while (j < len && isDigit(s.unitAt(j))) {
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
        return justFloat(Double.parseDouble(s.toString()));
    }

    private static boolean isInfinity(EStr s, int at) {
        for (int k = 0; k < 8; k++) {
            if (s.unitAt(at + k) != "Infinity".charAt(k)) {
                return false;
            }
        }
        return true;
    }

    private static boolean isDigit(int c) {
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

    /** {@code String.fromFloat} (StringExports.cpp:151): JavaScript {@code Number#toString}. */
    public static Object fromNumber_Float(double n) {
        return Rt.stringFromFloat(n);
    }

    // --- Higher-order: the callback's typed entries (phase 4 G8, sub-plan 04) ----------------------
    //
    // A Char is handed to the callback raw, as a code point, through the typed entry of the kinds held:
    // map `call_C_C`, the predicates `call_C_O` (Bool is O), the folds `call_C?_?` by the accumulator's
    // kind. A closure whose stage has another signature answers through the base entries (closures-and-calls.md
    // §2), so every choice is correct. Each walks the flat String's array directly: bytes (each one a
    // Char) or units (a valid pair joined by cpAt / cpBefore).

    /**
     * The Char starting at {@code w[i]} ({@code i < end}): a high surrogate followed (before
     * {@code end}) by a low one is one code point, any other unit its own value
     * ({@code nextCodePoint}, StringOps.hpp:449-480). It is two units exactly when above 0xFFFF.
     */
    private static int cpAt(char[] w, int i, int end) {
        int u = w[i];
        if (u >= 0xD800 && u <= 0xDBFF && i + 1 < end) {
            int v = w[i + 1];
            if (v >= 0xDC00 && v <= 0xDFFF) {
                return ((u - 0xD800) << 10) + (v - 0xDC00) + 0x10000;
            }
        }
        return u;
    }

    /**
     * The Char ending just before {@code w[i]} ({@code i > start}): a low surrogate joins only a high
     * one before it, at or after {@code start} ({@code prevCodePoint}, StringOps.hpp:482-506).
     */
    private static int cpBefore(char[] w, int start, int i) {
        int u = w[i - 1];
        if (u >= 0xDC00 && u <= 0xDFFF && i - 2 >= start) {
            int h = w[i - 2];
            if (h >= 0xD800 && h <= 0xDBFF) {
                return ((h - 0xD800) << 10) + (u - 0xDC00) + 0x10000;
            }
        }
        return u;
    }

    /** {@code String.map f str} (StringExports.cpp:297): {@code f} on each Char, results written out. */
    public static Object map(Object f, Object str) {
        EStr s = flat(str);
        if (s == null) {
            return Empty.INSTANCE;
        }
        Closure c = (Closure) f;
        int n = s.length();
        int o = s.offset();
        EStrBuilder sb = new EStrBuilder(n);
        byte[] a = s.asciiArray();
        if (a != null) {
            for (int i = o, end = o + n; i < end; i++) {
                sb.appendCodePoint(c.call_C_C(a[i]));
            }
            return sb.build();
        }
        char[] w = s.wideArray();
        for (int i = o, end = o + n; i < end;) {
            int cp = cpAt(w, i, end);
            i += EStrs.unitCount(cp);
            sb.appendCodePoint(c.call_C_C(cp));
        }
        return sb.build();
    }

    /**
     * {@code String.filter p str} (StringOps.cpp:1453): the Chars for which {@code p} is True, each
     * kept as its own units (a lone surrogate stays as it was); {@code str} itself when every Char
     * is kept and {@code str} is flat.
     */
    public static Object filter(Object p, Object str) {
        Object v = Rt.estr(str);
        EStr s = EStrs.flat(v);
        if (s == null) {
            return Empty.INSTANCE;
        }
        Closure c = (Closure) p;
        int n = s.length();
        int o = s.offset();
        EStrBuilder sb = new EStrBuilder(n);
        byte[] a = s.asciiArray();
        if (a != null) {
            for (int i = o, end = o + n; i < end; i++) {
                int b = a[i];
                if (c.call_C_O(b) == Boolean.TRUE) {
                    sb.appendUnit(b);
                }
            }
        } else {
            char[] w = s.wideArray();
            for (int i = o, end = o + n; i < end;) {
                int cp = cpAt(w, i, end);
                if (c.call_C_O(cp) == Boolean.TRUE) {
                    sb.appendUnit(w[i]);
                    if (cp > 0xFFFF) {
                        sb.appendUnit(w[i + 1]);
                    }
                }
                i += EStrs.unitCount(cp);
            }
        }
        if (sb.length() == n && v == s) {
            return v;
        }
        return sb.build();
    }

    /** {@code String.any p str} (StringExports.cpp:364): stops at the first True. */
    public static Object any(Object p, Object str) {
        EStr s = flat(str);
        if (s == null) {
            return Boolean.FALSE;
        }
        Closure c = (Closure) p;
        int o = s.offset();
        int end = o + s.length();
        byte[] a = s.asciiArray();
        if (a != null) {
            for (int i = o; i < end; i++) {
                if (c.call_C_O(a[i]) == Boolean.TRUE) {
                    return Boolean.TRUE;
                }
            }
            return Boolean.FALSE;
        }
        char[] w = s.wideArray();
        for (int i = o; i < end;) {
            int cp = cpAt(w, i, end);
            i += EStrs.unitCount(cp);
            if (c.call_C_O(cp) == Boolean.TRUE) {
                return Boolean.TRUE;
            }
        }
        return Boolean.FALSE;
    }

    /** {@code String.all p str} (StringExports.cpp:394): stops at the first False. */
    public static Object all(Object p, Object str) {
        EStr s = flat(str);
        if (s == null) {
            return Boolean.TRUE;
        }
        Closure c = (Closure) p;
        int o = s.offset();
        int end = o + s.length();
        byte[] a = s.asciiArray();
        if (a != null) {
            for (int i = o; i < end; i++) {
                if (c.call_C_O(a[i]) != Boolean.TRUE) {
                    return Boolean.FALSE;
                }
            }
            return Boolean.TRUE;
        }
        char[] w = s.wideArray();
        for (int i = o; i < end;) {
            int cp = cpAt(w, i, end);
            i += EStrs.unitCount(cp);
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
     * its kind (closures-and-calls.md §14) and boxed once at the end.
     */
    public static Object foldl(Object f, Object acc, Object str) {
        if (acc instanceof Long l) {
            return Long.valueOf(foldl$OJO_J(f, l.longValue(), str));
        }
        if (acc instanceof Double d) {
            return Double.valueOf(foldl$ODO_D(f, d.doubleValue(), str));
        }
        if (acc instanceof ElmChar ch) {
            return ElmChar.of(foldl$OCO_C(f, ch.code, str));
        }
        EStr s = flat(str);
        if (s == null) {
            return acc;
        }
        Closure c = (Closure) f;
        int o = s.offset();
        int end = o + s.length();
        byte[] a = s.asciiArray();
        if (a != null) {
            for (int i = o; i < end; i++) {
                acc = c.call_CO_O(a[i], acc);
            }
            return acc;
        }
        char[] w = s.wideArray();
        for (int i = o; i < end;) {
            int cp = cpAt(w, i, end);
            i += EStrs.unitCount(cp);
            acc = c.call_CO_O(cp, acc);
        }
        return acc;
    }

    /** Twin of {@link #foldl} with an Int accumulator and result (closures-and-calls.md §14): {@code call_CJ_J}. */
    public static long foldl$OJO_J(Object f, long acc, Object str) {
        EStr s = flat(str);
        if (s == null) {
            return acc;
        }
        Closure c = (Closure) f;
        int o = s.offset();
        int end = o + s.length();
        byte[] a = s.asciiArray();
        if (a != null) {
            for (int i = o; i < end; i++) {
                acc = c.call_CJ_J(a[i], acc);
            }
            return acc;
        }
        char[] w = s.wideArray();
        for (int i = o; i < end;) {
            int cp = cpAt(w, i, end);
            i += EStrs.unitCount(cp);
            acc = c.call_CJ_J(cp, acc);
        }
        return acc;
    }

    /** Twin of {@link #foldl} with a Float accumulator and result: {@code call_CD_D}. */
    public static double foldl$ODO_D(Object f, double acc, Object str) {
        EStr s = flat(str);
        if (s == null) {
            return acc;
        }
        Closure c = (Closure) f;
        int o = s.offset();
        int end = o + s.length();
        byte[] a = s.asciiArray();
        if (a != null) {
            for (int i = o; i < end; i++) {
                acc = c.call_CD_D(a[i], acc);
            }
            return acc;
        }
        char[] w = s.wideArray();
        for (int i = o; i < end;) {
            int cp = cpAt(w, i, end);
            i += EStrs.unitCount(cp);
            acc = c.call_CD_D(cp, acc);
        }
        return acc;
    }

    /** Twin of {@link #foldl} with a Char accumulator and result: {@code call_CC_C}. */
    public static int foldl$OCO_C(Object f, int acc, Object str) {
        EStr s = flat(str);
        if (s == null) {
            return acc;
        }
        Closure c = (Closure) f;
        int o = s.offset();
        int end = o + s.length();
        byte[] a = s.asciiArray();
        if (a != null) {
            for (int i = o; i < end; i++) {
                acc = c.call_CC_C(a[i], acc);
            }
            return acc;
        }
        char[] w = s.wideArray();
        for (int i = o; i < end;) {
            int cp = cpAt(w, i, end);
            i += EStrs.unitCount(cp);
            acc = c.call_CC_C(cp, acc);
        }
        return acc;
    }

    /**
     * {@code String.foldr f acc str} (StringExports.cpp:457): {@code f c acc} for each Char from the
     * end; a low surrogate combines only with a high one before it. Accumulator kinds as {@link #foldl}.
     */
    public static Object foldr(Object f, Object acc, Object str) {
        if (acc instanceof Long l) {
            return Long.valueOf(foldr$OJO_J(f, l.longValue(), str));
        }
        if (acc instanceof Double d) {
            return Double.valueOf(foldr$ODO_D(f, d.doubleValue(), str));
        }
        if (acc instanceof ElmChar ch) {
            return ElmChar.of(foldr$OCO_C(f, ch.code, str));
        }
        EStr s = flat(str);
        if (s == null) {
            return acc;
        }
        Closure c = (Closure) f;
        int o = s.offset();
        byte[] a = s.asciiArray();
        if (a != null) {
            for (int i = o + s.length() - 1; i >= o; i--) {
                acc = c.call_CO_O(a[i], acc);
            }
            return acc;
        }
        char[] w = s.wideArray();
        for (int i = o + s.length(); i > o;) {
            int cp = cpBefore(w, o, i);
            i -= EStrs.unitCount(cp);
            acc = c.call_CO_O(cp, acc);
        }
        return acc;
    }

    /** Twin of {@link #foldr} with an Int accumulator and result: {@code call_CJ_J}. */
    public static long foldr$OJO_J(Object f, long acc, Object str) {
        EStr s = flat(str);
        if (s == null) {
            return acc;
        }
        Closure c = (Closure) f;
        int o = s.offset();
        byte[] a = s.asciiArray();
        if (a != null) {
            for (int i = o + s.length() - 1; i >= o; i--) {
                acc = c.call_CJ_J(a[i], acc);
            }
            return acc;
        }
        char[] w = s.wideArray();
        for (int i = o + s.length(); i > o;) {
            int cp = cpBefore(w, o, i);
            i -= EStrs.unitCount(cp);
            acc = c.call_CJ_J(cp, acc);
        }
        return acc;
    }

    /** Twin of {@link #foldr} with a Float accumulator and result: {@code call_CD_D}. */
    public static double foldr$ODO_D(Object f, double acc, Object str) {
        EStr s = flat(str);
        if (s == null) {
            return acc;
        }
        Closure c = (Closure) f;
        int o = s.offset();
        byte[] a = s.asciiArray();
        if (a != null) {
            for (int i = o + s.length() - 1; i >= o; i--) {
                acc = c.call_CD_D(a[i], acc);
            }
            return acc;
        }
        char[] w = s.wideArray();
        for (int i = o + s.length(); i > o;) {
            int cp = cpBefore(w, o, i);
            i -= EStrs.unitCount(cp);
            acc = c.call_CD_D(cp, acc);
        }
        return acc;
    }

    /** Twin of {@link #foldr} with a Char accumulator and result: {@code call_CC_C}. */
    public static int foldr$OCO_C(Object f, int acc, Object str) {
        EStr s = flat(str);
        if (s == null) {
            return acc;
        }
        Closure c = (Closure) f;
        int o = s.offset();
        byte[] a = s.asciiArray();
        if (a != null) {
            for (int i = o + s.length() - 1; i >= o; i--) {
                acc = c.call_CC_C(a[i], acc);
            }
            return acc;
        }
        char[] w = s.wideArray();
        for (int i = o + s.length(); i > o;) {
            int cp = cpBefore(w, o, i);
            i -= EStrs.unitCount(cp);
            acc = c.call_CC_C(cp, acc);
        }
        return acc;
    }
}
