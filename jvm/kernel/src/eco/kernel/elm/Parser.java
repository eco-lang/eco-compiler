package eco.kernel.elm;

import eco.runtime.Closure;
import eco.runtime.ElmChar;
import eco.runtime.Rt;
import eco.runtime.Shapes;

/**
 * The elm/parser kernel ({@code Elm_Kernel_Parser_*}), a port of
 * elm-kernel-cpp/src/parser/ParserExports.cpp. Every offset, taken or returned, counts UTF-16 code
 * units, which is what a Java {@code String} indexes, so the native string views (UTF-8 forms,
 * slices, ropes; ParserExports.cpp:35-120) reduce to {@link java.lang.String#charAt}. A newline moves
 * to column 1 of the next row; any other character, a surrogate pair included, moves one column.
 *
 * <p>Tuples are {@code Tuple2}/{@code Tuple3} of boxed {@code Long} (D4); Bools are
 * {@code Boolean.TRUE}/{@code FALSE}. Ints wrap modulo 2^64 as natively ({@code long} arithmetic).
 */
public final class Parser {
    private Parser() {}

    /** The units of a String value; {@code ""} for Empty. */
    private static java.lang.String text(Object s) {
        return Rt.str(s);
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
        java.lang.String s = text(str);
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
        java.lang.String s = text(str);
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
        java.lang.String small = text(target);
        java.lang.String big = text(str);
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
        java.lang.String small = text(target);
        java.lang.String big = text(str);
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
        java.lang.String s = text(str);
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
        java.lang.String s = text(str);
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
        java.lang.String s = text(str);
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
}
