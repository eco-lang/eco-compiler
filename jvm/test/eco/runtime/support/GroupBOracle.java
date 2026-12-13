package eco.runtime.support;

import eco.kernel.elm.regex.Engine;
import eco.kernel.elm.regex.Program;
import eco.runtime.Closure;
import eco.runtime.Custom;
import eco.runtime.EStrs;
import eco.runtime.Empty;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import java.io.ByteArrayOutputStream;

/**
 * Oracle copies of the group-B string kernels as they were before phase-5 sub-plan 03 (every input
 * converted to a {@code java.lang.String}, every output built from one): elm/parser, elm/url, the
 * Bytes UTF-8 codec, eco/kernel's string hashes and elm/regex. {@code eco.runtime.GroupBKernelFormsTest}
 * compares the current kernels, on every String form, against these.
 */
public final class GroupBOracle {
    private GroupBOracle() {}

    private static final long BASE = 67108864L;

    static String txt(Object s) {
        return s instanceof String j ? j : EStrs.toJava(s);
    }

    static Object out(String s) {
        return EStrs.fromJava(s);
    }

    private static Program getCompiledRegex(Object regex) {
        if (!(regex instanceof Custom c) || c.tag() != 0xFF00) {
            return null;
        }
        return Engine.lookup(c.getLong(0));
    }

    /** {@code isSurrogate} (ParserExports.cpp:136-140): 0xD800-0xDFFF, as JS's {@code (code & 0xF800) === 0xD800}. */
    private static boolean isSurrogate(char c) {
        return (c & 0xF800) == 0xD800;
    }

    /**
     * {@code isAsciiCode : Int -> Int -> String -> Bool} (ParserExports.cpp:177-186): True when
     * {@code offset} is inside the string and the unit there equals {@code code}.
     */
    public static Object isAsciiCode(long code, long offset, Object str) {
        java.lang.String s = txt(str);
        boolean result = offset >= 0 && offset < s.length() && s.charAt((int) offset) == code;
        return result ? Boolean.TRUE : Boolean.FALSE;
    }

    /**
     * {@code isSubChar : (Char -> Bool) -> Int -> String -> Int} (ParserExports.cpp:188-232): -1 when
     * {@code offset} is outside the string or the predicate gives False, -2 when it accepts a newline,
     * else the offset after the character: 2 on for any surrogate (a lone one too, even at the last
     * unit), 1 otherwise. A high surrogate followed by a low one is passed as one Char; any other unit
     * as a Char of its own value.
     */
    public static long isSubChar(Object predicate, long offset, Object str) {
        java.lang.String s = txt(str);
        int len = s.length();
        if (offset < 0 || offset >= len) {
            return -1;
        }
        int off = (int) offset;
        char c0 = s.charAt(off);
        long advance = isSurrogate(c0) ? 2 : 1;
        int codePoint = c0;
        if ((c0 & 0xFC00) == 0xD800 && off + 1 < len) {
            char c1 = s.charAt(off + 1);
            if ((c1 & 0xFC00) == 0xDC00) {
                codePoint = 0x10000 + ((c0 - 0xD800) << 10) + (c1 - 0xDC00);
            }
        }
        Object result = ((Closure) predicate).call_C_O(codePoint); // the Char raw (04)
        if (result != Boolean.TRUE) {
            return -1;
        }
        if (codePoint == '\n') {
            return -2;
        }
        return offset + advance;
    }

    /**
     * {@code isSubString : String -> Int -> Int -> Int -> String -> (Int, Int, Int)}
     * (ParserExports.cpp:234-269): {@code (offset', row', col')}; {@code offset'} is the end of the
     * match, or -1. When {@code offset} is negative or the target does not fit, {@code row} and
     * {@code col} come back unchanged; otherwise they are advanced over the units matched before the
     * first mismatch. After a surrogate the next unit is compared without a column of its own.
     */
    public static Object isSubString(Object target, long offset, long row, long col, Object str) {
        java.lang.String small = txt(target);
        java.lang.String big = txt(str);
        long smallLen = small.length();
        long bigLen = big.length();

        boolean isGood = offset >= 0 && offset + smallLen <= bigLen;
        int i = 0;
        int off = (int) Math.max(0, Math.min(offset, Integer.MAX_VALUE));
        while (isGood && i < smallLen) {
            char code = big.charAt(off);
            isGood = small.charAt(i++) == big.charAt(off++);
            if (!isGood) {
                break;
            }
            if (code == '\n') {
                row++;
                col = 1;
            } else {
                col++;
                if (isSurrogate(code) && i < smallLen) {
                    isGood = small.charAt(i++) == big.charAt(off++);
                }
            }
        }
        long resultOffset = isGood ? off : -1;
        return Shapes.tuple3JJJ(resultOffset, row, col);
    }

    /**
     * {@code findSubString : String -> Int -> Int -> Int -> String -> (Int, Int, Int)}
     * (ParserExports.cpp:271-309): {@code (index, row', col')}; {@code index} is where the first
     * occurrence at or after a non-negative {@code offset} starts, or -1 (an empty target is found at
     * {@code offset} when that is at most the length, even a negative one). The position is advanced to
     * the end of the occurrence, or to the end of the string when there is none; a negative
     * {@code offset} leaves it unchanged. A naive scan, as natively.
     */
    public static Object findSubString(Object target, long offset, long row, long col, Object str) {
        java.lang.String small = txt(target);
        java.lang.String big = txt(str);
        int smallLen = small.length();
        int bigLen = big.length();

        long index = -1;
        if (smallLen == 0) {
            index = offset <= bigLen ? offset : -1;
        } else if (offset >= 0) {
            for (long pos = offset; pos + smallLen <= bigLen; pos++) {
                boolean match = true;
                for (int j = 0; j < smallLen; j++) {
                    if (small.charAt(j) != big.charAt((int) pos + j)) {
                        match = false;
                        break;
                    }
                }
                if (match) {
                    index = pos;
                    break;
                }
            }
        }

        long targetEnd = index < 0 ? bigLen : index + smallLen;
        // `big.valid()` (ParserExports.cpp:302): the empty-string constant has no view; advancing over
        // it is a no-op anyway, as targetEnd is then at most 0.
        if (offset >= 0) {
            // advancePosition (ParserExports.cpp:142-160).
            long o = offset;
            while (o < targetEnd) {
                char code = big.charAt((int) o++);
                if (code == '\n') {
                    col = 1;
                    row++;
                } else {
                    col++;
                    if (isSurrogate(code) && o < targetEnd) {
                        o++;
                    }
                }
            }
        }
        return Shapes.tuple3JJJ(index, row, col);
    }

    /**
     * {@code chompBase10 : Int -> String -> Int} (ParserExports.cpp:311-324): the offset after the run
     * of ASCII digits starting at {@code offset}. {@code offset} must be non-negative (unchecked
     * natively; here a negative one throws).
     */
    public static long chompBase10(long offset, Object str) {
        java.lang.String s = txt(str);
        int len = s.length();
        while (offset < len) {
            char code = s.charAt((int) offset);
            if (code < 0x30 || code > 0x39) {
                break;
            }
            offset++;
        }
        return offset;
    }

    /**
     * {@code consumeBase : Int -> Int -> String -> (Int, Int)} (ParserExports.cpp:326-347):
     * {@code (offset', value)} of the run of base-{@code base} digits (a unit whose value minus '0' is
     * below {@code base}); the value wraps modulo 2^64 (decision D16).
     */
    public static Object consumeBase(long base, long offset, Object str) {
        java.lang.String s = txt(str);
        int len = s.length();
        long total = 0;
        while (offset < len) {
            long digit = (long) s.charAt((int) offset) - 0x30;
            if (digit < 0 || digit >= base) {
                break;
            }
            total = base * total + digit;
            offset++;
        }
        return Shapes.tuple2JJ(offset, total);
    }

    /**
     * {@code consumeBase16 : Int -> String -> (Int, Int)} (ParserExports.cpp:349-372): as
     * {@link #consumeBase} over {@code 0-9 A-F a-f}, wrapping modulo 2^64.
     */
    public static Object consumeBase16(long offset, Object str) {
        java.lang.String s = txt(str);
        int len = s.length();
        long total = 0;
        while (offset < len) {
            char code = s.charAt((int) offset);
            long digit;
            if (code >= 0x30 && code <= 0x39) {
                digit = code - 0x30;
            } else if (code >= 0x41 && code <= 0x46) {
                digit = code - 55;
            } else if (code >= 0x61 && code <= 0x66) {
                digit = code - 87;
            } else {
                break;
            }
            total = 16 * total + digit;
            offset++;
        }
        return Shapes.tuple2JJ(offset, total);
    }

    /** {@code StringOps::toStdString}: the UTF-8 of {@code s}, a lone surrogate as 3 bytes (no U+FFFD). */
    static byte[] utf8(java.lang.String s) {
        ByteArrayOutputStream out = new ByteArrayOutputStream(s.length() + 8);
        int n = s.length();
        for (int i = 0; i < n; i++) {
            char c = s.charAt(i);
            if (c >= 0xD800 && c <= 0xDBFF && i + 1 < n) {
                char c2 = s.charAt(i + 1);
                if (c2 >= 0xDC00 && c2 <= 0xDFFF) {
                    int cp = 0x10000 + ((c - 0xD800) << 10) + (c2 - 0xDC00);
                    out.write(0xF0 | ((cp >> 18) & 0x07));
                    out.write(0x80 | ((cp >> 12) & 0x3F));
                    out.write(0x80 | ((cp >> 6) & 0x3F));
                    out.write(0x80 | (cp & 0x3F));
                    i++;
                    continue;
                }
            }
            if (c < 0x80) {
                out.write(c);
            } else if (c < 0x800) {
                out.write(0xC0 | (c >> 6));
                out.write(0x80 | (c & 0x3F));
            } else {
                out.write(0xE0 | (c >> 12));
                out.write(0x80 | ((c >> 6) & 0x3F));
                out.write(0x80 | (c & 0x3F));
            }
        }
        return out.toByteArray();
    }

    /** {@code shouldEncode} (UrlExports.cpp:36-48): whether byte {@code c} is outside {@code A-Za-z0-9-_.!~*'()}. */
    private static boolean shouldEncode(int c) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
            return false;
        }
        switch (c) {
            case '-', '_', '.', '!', '~', '*', '\'', '(', ')' -> {
                return false;
            }
            default -> {
                return true;
            }
        }
    }

    /** {@code hexToInt} (UrlExports.cpp:50-56): the value of a hexadecimal digit, or -1. */
    private static int hexToInt(int c) {
        if (c >= '0' && c <= '9') {
            return c - '0';
        }
        if (c >= 'A' && c <= 'F') {
            return 10 + (c - 'A');
        }
        if (c >= 'a' && c <= 'f') {
            return 10 + (c - 'a');
        }
        return -1;
    }

    private static final char[] HEX = "0123456789ABCDEF".toCharArray();

    /**
     * {@code percentEncode : String -> String} (UrlExports.cpp:110-126): every byte of the UTF-8 copy
     * outside the unreserved set as {@code %XX}, upper-case hex.
     */
    public static Object percentEncode(Object str) {
        byte[] input = utf8(txt(str));
        StringBuilder sb = new StringBuilder(input.length * 3);
        for (byte b : input) {
            int c = b & 0xFF;
            if (shouldEncode(c)) {
                sb.append('%').append(HEX[c >> 4]).append(HEX[c & 0xF]);
            } else {
                sb.append((char) c);
            }
        }
        return out(sb.toString());
    }

    /**
     * {@code percentDecode : String -> Maybe String} (UrlExports.cpp:128-153): {@code Nothing} for a
     * {@code %} followed by fewer than two bytes or by a non-hex byte, and for decoded bytes that are not
     * strict UTF-8; a {@code +} is kept.
     */
    public static Object percentDecode(Object str) {
        byte[] input = utf8(txt(str));
        ByteArrayOutputStream decoded = new ByteArrayOutputStream(input.length);
        for (int i = 0; i < input.length; i++) {
            if (input[i] == '%') {
                if (i + 2 >= input.length) {
                    return Empty.INSTANCE;
                }
                int high = hexToInt(input[i + 1] & 0xFF);
                int low = hexToInt(input[i + 2] & 0xFF);
                if (high < 0 || low < 0) {
                    return Empty.INSTANCE;
                }
                decoded.write((high << 4) | low);
                i += 2;
            } else {
                decoded.write(input[i]);
            }
        }
        StringBuilder units = utf8ToUtf16(decoded.toByteArray());
        if (units == null) {
            return Empty.INSTANCE;
        }
        return Shapes.custom(0, new Object[] {out(units.toString())});
    }

    /**
     * {@code utf8ToUtf16} (UrlExports.cpp:58-108): strict UTF-8 to UTF-16, or null for an overlong
     * form, an encoded surrogate, a value above U+10FFFF, a bad lead or continuation byte, or a
     * sequence cut off by the end.
     */
    static StringBuilder utf8ToUtf16(byte[] bytes) {
        StringBuilder result = new StringBuilder(bytes.length);
        int i = 0;
        int n = bytes.length;
        while (i < n) {
            int b0 = bytes[i++] & 0xFF;
            int cp;
            if ((b0 & 0x80) == 0) {
                cp = b0;
            } else if ((b0 & 0xE0) == 0xC0) {
                if (i >= n) {
                    return null;
                }
                int b1 = bytes[i++] & 0xFF;
                if ((b1 & 0xC0) != 0x80) {
                    return null;
                }
                cp = ((b0 & 0x1F) << 6) | (b1 & 0x3F);
                if (cp < 0x80) {
                    return null;
                }
            } else if ((b0 & 0xF0) == 0xE0) {
                if (i + 1 >= n) {
                    return null;
                }
                int b1 = bytes[i++] & 0xFF;
                int b2 = bytes[i++] & 0xFF;
                if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80) {
                    return null;
                }
                cp = ((b0 & 0x0F) << 12) | ((b1 & 0x3F) << 6) | (b2 & 0x3F);
                if (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF)) {
                    return null;
                }
            } else if ((b0 & 0xF8) == 0xF0) {
                if (i + 2 >= n) {
                    return null;
                }
                int b1 = bytes[i++] & 0xFF;
                int b2 = bytes[i++] & 0xFF;
                int b3 = bytes[i++] & 0xFF;
                if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80 || (b3 & 0xC0) != 0x80) {
                    return null;
                }
                cp = ((b0 & 0x07) << 18) | ((b1 & 0x3F) << 12) | ((b2 & 0x3F) << 6) | (b3 & 0x3F);
                if (cp < 0x10000 || cp > 0x10FFFF) {
                    return null;
                }
            } else {
                return null;
            }
            if (cp < 0x10000) {
                result.append((char) cp);
            } else {
                cp -= 0x10000;
                result.append((char) (0xD800 | (cp >> 10)));
                result.append((char) (0xDC00 | (cp & 0x3FF)));
            }
        }
        return result;
    }

    public static long utf8Width(Object s) {
        String str = txt(s);
        int n = str.length();
        long w = 0;
        for (int i = 0; i < n; i++) {
            char u = str.charAt(i);
            if (u >= 0xD800 && u <= 0xDBFF) {
                if (i + 1 < n) {
                    char lo = str.charAt(i + 1);
                    if (lo >= 0xDC00 && lo <= 0xDFFF) {
                        w += 4;
                        i++;
                        continue;
                    }
                }
                w += 3;
            } else if (u >= 0xDC00 && u <= 0xDFFF) {
                w += 3;
            } else if (u < 0x80) {
                w += 1;
            } else if (u < 0x800) {
                w += 2;
            } else {
                w += 3;
            }
        }
        return w;
    }

    /**
     * Writes the String value {@code s} as generalized UTF-8 into {@code buf} at {@code at} and returns
     * the offset after it ({@code writeEncoder}'s {@code ENC_UTF8} case, BytesExports.cpp:235-292).
     */
    public static int utf8EncodeInto(Object s, byte[] buf, int at) {
        String str = txt(s);
        int n = str.length();
        int o = at;
        for (int i = 0; i < n; i++) {
            char ch = str.charAt(i);
            if (ch >= 0xD800 && ch <= 0xDBFF && i + 1 < n) {
                char lo = str.charAt(i + 1);
                if (lo >= 0xDC00 && lo <= 0xDFFF) {
                    int cp = 0x10000 + ((ch - 0xD800) << 10) + (lo - 0xDC00);
                    buf[o++] = (byte) (0xF0 | ((cp >> 18) & 0x07));
                    buf[o++] = (byte) (0x80 | ((cp >> 12) & 0x3F));
                    buf[o++] = (byte) (0x80 | ((cp >> 6) & 0x3F));
                    buf[o++] = (byte) (0x80 | (cp & 0x3F));
                    i++;
                    continue;
                }
            }
            if (ch < 0x80) {
                buf[o++] = (byte) ch;
            } else if (ch < 0x800) {
                buf[o++] = (byte) (0xC0 | ((ch >> 6) & 0x1F));
                buf[o++] = (byte) (0x80 | (ch & 0x3F));
            } else {
                buf[o++] = (byte) (0xE0 | ((ch >> 12) & 0x0F));
                buf[o++] = (byte) (0x80 | ((ch >> 6) & 0x3F));
                buf[o++] = (byte) (0x80 | (ch & 0x3F));
            }
        }
        return o;
    }

    /**
     * Decodes {@code len} bytes of {@code a} from {@code from} as strict UTF-8 and returns the String
     * value (Empty for {@code len} 0), or null when the bytes are not strictly valid
     * ({@code decodeUtf8Bytes}, ElmBytesRuntime.cpp:253-330, with {@code Utf8::scan}'s checks in its
     * order, Utf8.hpp:51-98). The range must lie inside {@code a}; no byte outside it is read.
     */
    public static Object utf8Decode(byte[] a, int from, int len) {
        if (len == 0) {
            return Empty.INSTANCE;
        }
        char[] out = new char[len]; // never more UTF-16 units than bytes
        int n = 0;
        int i = 0;
        while (i < len) {
            int c = a[from + i] & 0xFF;
            if ((c & 0x80) == 0) {
                out[n++] = (char) c;
                i += 1;
            } else if ((c & 0xE0) == 0xC0) {
                if (i + 1 >= len) {
                    return null;
                }
                int c2 = a[from + i + 1] & 0xFF;
                if ((c2 & 0xC0) != 0x80) {
                    return null;
                }
                int cp = ((c & 0x1F) << 6) | (c2 & 0x3F);
                if (cp < 0x80) {
                    return null; // overlong
                }
                out[n++] = (char) cp;
                i += 2;
            } else if ((c & 0xF0) == 0xE0) {
                if (i + 2 >= len) {
                    return null;
                }
                int c2 = a[from + i + 1] & 0xFF;
                int c3 = a[from + i + 2] & 0xFF;
                if ((c2 & 0xC0) != 0x80 || (c3 & 0xC0) != 0x80) {
                    return null;
                }
                int cp = ((c & 0x0F) << 12) | ((c2 & 0x3F) << 6) | (c3 & 0x3F);
                if (cp < 0x800) {
                    return null; // overlong
                }
                if (cp >= 0xD800 && cp <= 0xDFFF) {
                    return null; // surrogate
                }
                out[n++] = (char) cp;
                i += 3;
            } else if ((c & 0xF8) == 0xF0) {
                if (i + 3 >= len) {
                    return null;
                }
                int c2 = a[from + i + 1] & 0xFF;
                int c3 = a[from + i + 2] & 0xFF;
                int c4 = a[from + i + 3] & 0xFF;
                if ((c2 & 0xC0) != 0x80 || (c3 & 0xC0) != 0x80 || (c4 & 0xC0) != 0x80) {
                    return null;
                }
                int cp = ((c & 0x07) << 18) | ((c2 & 0x3F) << 12) | ((c3 & 0x3F) << 6) | (c4 & 0x3F);
                if (cp < 0x10000 || cp > 0x10FFFF) {
                    return null;
                }
                int v = cp - 0x10000;
                out[n++] = (char) (0xD800 + (v >> 10));
                out[n++] = (char) (0xDC00 + (v & 0x3FF));
                i += 4;
            } else {
                return null; // a stray continuation byte or a 0xF8+ lead
            }
        }
        return EStrs.fromUnits(out, 0, n); // narrowed to the byte form when all ASCII
    }


    public static long hashStringWithSeed(long seed, Object str) {
        long h = ((seed % BASE) + BASE) % BASE;
        str = txt(str);
        if (str == Empty.INSTANCE || "".equals(str)) {
            return h;
        }
        if (str instanceof String s) {
            for (int i = 0, n = s.length(); i < n; i++) {
                h = (h * 33 + (s.charAt(i) % BASE) + 7) % BASE;
            }
            return h;
        }
        for (int i = 0, n = EStrs.length(str); i < n; i++) {
            h = (h * 33 + (EStrs.unitAt(str, i) % BASE) + 7) % BASE;
        }
        return h;
    }

    /**
     * {@code Eco_Kernel_Hash_string64 seed str}: 64-bit FNV-1a over the units from
     * {@code 0xcbf29ce484222325 ^ seed}, prime 1099511628211, as a signed Int.
     */
    public static long hashString64(long seed, Object str) {
        long h = 0xcbf29ce484222325L ^ seed;
        str = txt(str);
        if (str == Empty.INSTANCE || "".equals(str)) {
            return h;
        }
        if (!(str instanceof String s)) {
            return EStrs.fnv1a64(h, str); // EStr, ERope (phase-5 step A: both representations)
        }
        for (int i = 0, n = s.length(); i < n; i++) {
            h ^= s.charAt(i);
            h *= 1099511628211L;
        }
        return h;
    }

    /**
     * {@code Elm_Kernel_Regex_contains} (RegexExports.cpp:349-367): whether {@code regex} matches
     * anywhere in {@code str}; False for an unknown regex or when the engine fails.
     */
    public static Object regexContains(Object regex, Object str) {
        Program re = getCompiledRegex(regex);
        if (re == null) {
            return Boolean.FALSE;
        }
        try {
            return Engine.search(re, txt(str)) ? Boolean.TRUE : Boolean.FALSE;
        } catch (Engine.RegexError e) {
            return Boolean.FALSE;
        }
    }

    /**
     * {@code createMatch} (RegexExports.cpp:240-293): the record
     * {@code { match, index, number, submatches }} in the compiler's slot order index, number,
     * match, submatches; a group that did not participate is Nothing, one that matched the empty
     * string {@code Just ""}.
     */
    private static Object createMatch(java.lang.String subject, Engine.Iterator it, long number) {
        Object submatches = Empty.INSTANCE;
        for (int i = it.groupCount(); i >= 1; --i) {
            int s = it.groupStart(i);
            Object v = s >= 0
                    ? Shapes.custom(0, new Object[] {out(subject.substring(s, it.groupEnd(i)))})
                    : Empty.INSTANCE;
            submatches = Shapes.cons(v, submatches);
        }
        int at = it.position();
        Object match = out(subject.substring(at, at + it.length()));
        return Shapes.recordJJOO(at, number, match, submatches);
    }

    /** The Elm list of {@code items}, in order. */
    private static Object list(java.util.ArrayList<Object> items) {
        Object out = Empty.INSTANCE;
        for (int i = items.size() - 1; i >= 0; --i) {
            out = Shapes.cons(items.get(i), out);
        }
        return out;
    }

    /**
     * {@code Elm_Kernel_Regex_findAtMost} (RegexExports.cpp:369-413): the Match records of the first
     * {@code n} matches, numbered from 1; the empty list for an unknown regex or when the engine
     * fails anywhere, including while looking for the match after the last one used.
     */
    public static Object regexFindAtMost(long n, Object regex, Object str) {
        if (n == 0) {
            return Empty.INSTANCE;
        }
        Program re = getCompiledRegex(regex);
        if (re == null) {
            return Empty.INSTANCE;
        }
        java.lang.String subject = txt(str);
        java.util.ArrayList<Object> matches = new java.util.ArrayList<>();
        long matchNum = 0;
        try {
            for (Engine.Iterator it = new Engine.Iterator(re, subject); !it.done(); it.next()) {
                if (n > 0 && matchNum >= n) {
                    break;
                }
                matches.add(createMatch(subject, it, matchNum + 1));
                ++matchNum;
            }
        } catch (Engine.RegexError e) {
            return Empty.INSTANCE;
        }
        return list(matches);
    }

    /**
     * {@code Elm_Kernel_Regex_replaceAtMost} (RegexExports.cpp:415-487): {@code str} with its first
     * {@code n} matches replaced by what {@code closure} (Match -> String) returns for each, called
     * once per match in order; {@code str} itself for an unknown regex, {@code n == 0}, or when the
     * engine fails part-way.
     */
    public static Object regexReplaceAtMost(long n, Object regex, Object closure, Object str) {
        Program re = getCompiledRegex(regex);
        if (re == null) {
            return str;
        }
        if (n == 0) {
            return str;
        }
        java.lang.String subject = txt(str);
        StringBuilder result = new StringBuilder();
        int lastEnd = 0;
        long matchNum = 0;
        try {
            for (Engine.Iterator it = new Engine.Iterator(re, subject); !it.done(); it.next()) {
                if (n > 0 && matchNum >= n) {
                    break;
                }
                int matchStart = it.position();
                int matchLen = it.length();
                result.append(subject, lastEnd, matchStart);
                Object matchRecord = createMatch(subject, it, matchNum + 1);
                Object replacement = ((Closure) closure).call1(matchRecord);
                result.append(txt(replacement));
                lastEnd = matchStart + matchLen;
                ++matchNum;
            }
            result.append(subject, lastEnd, subject.length());
        } catch (Engine.RegexError e) {
            return str;
        }
        return out(result.toString());
    }

    /**
     * {@code Elm_Kernel_Regex_splitAtMost} (RegexExports.cpp:489-548): the parts of {@code str}
     * between its first {@code n} matches; {@code [str]} for an unknown regex, {@code n == 0}, an
     * empty {@code str}, or when the engine fails part-way.
     */
    public static Object regexSplitAtMost(long n, Object regex, Object str) {
        Program re = getCompiledRegex(regex);
        if (re == null) {
            return Shapes.cons(str, Empty.INSTANCE);
        }
        java.lang.String subject = txt(str);
        if (n == 0 || subject.isEmpty()) {
            return Shapes.cons(str, Empty.INSTANCE);
        }
        java.util.ArrayList<Object> parts = new java.util.ArrayList<>();
        int lastEnd = 0;
        long splitCount = 0;
        try {
            for (Engine.Iterator it = new Engine.Iterator(re, subject); !it.done(); it.next()) {
                if (n > 0 && splitCount >= n) {
                    break;
                }
                int matchStart = it.position();
                int matchLen = it.length();
                parts.add(out(subject.substring(lastEnd, matchStart)));
                lastEnd = matchStart + matchLen;
                ++splitCount;
            }
            parts.add(out(subject.substring(lastEnd)));
        } catch (Engine.RegexError e) {
            return Shapes.cons(str, Empty.INSTANCE);
        }
        return list(parts);
    }
}
