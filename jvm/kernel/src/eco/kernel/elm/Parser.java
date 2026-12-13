package eco.kernel.elm;

import eco.runtime.Closure;
import eco.runtime.EStr;
import eco.runtime.EStrs;
import eco.runtime.Rt;
import eco.runtime.Shapes;

/**
 * The elm/parser kernel ({@code Elm_Kernel_Parser_*}), a port of
 * elm-kernel-cpp/src/parser/ParserExports.cpp. Every offset, taken or returned, counts UTF-16 code
 * units. The source is read in place (phase-5 H1, H4): an {@link EStr} through its units (byte or
 * char form, with its offset), a rope flattened once (the flat copy is cached in the node, so a
 * parser's repeated calls on the same source pay it once; ParserExports.cpp:35-120 views a rope
 * through its flattened form too). A newline moves to column 1 of the next row; any other
 * character, a surrogate pair included, moves one column.
 *
 * <p>Tuples are {@code Tuple2}/{@code Tuple3} of boxed {@code Long} (D4); Bools are
 * {@code Boolean.TRUE}/{@code FALSE}. Ints wrap modulo 2^64 as natively ({@code long} arithmetic).
 */
public final class Parser {
    private Parser() {}

    /** The flat run of a String value, or null for Empty (a rope's flat copy is cached in it). */
    private static EStr flat(Object s) {
        if (s instanceof EStr e) {
            return e;
        }
        return flatSlow(s);
    }

    private static EStr flatSlow(Object s) {
        return EStrs.flat(Rt.estr(s));
    }

    /** {@code isSurrogate} (ParserExports.cpp:136-140): 0xD800-0xDFFF, as JS's {@code (code & 0xF800) === 0xD800}. */
    private static boolean isSurrogate(int c) {
        return (c & 0xF800) == 0xD800;
    }

    /**
     * {@code isAsciiCode : Int -> Int -> String -> Bool} (ParserExports.cpp:177-186): True when
     * {@code offset} is inside the string and the unit there equals {@code code}.
     */
    public static Object isAsciiCode(long code, long offset, Object str) {
        EStr s = flat(str);
        boolean result = s != null && offset >= 0 && offset < s.length() && s.unitAt((int) offset) == code;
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
        EStr s = flat(str);
        if (s == null || offset < 0 || offset >= s.length()) {
            return -1;
        }
        int off = (int) offset;
        int c0 = s.unitAt(off);
        long advance = 1;
        int codePoint = c0;
        if (c0 >= 0xD800) {
            advance = isSurrogate(c0) ? 2 : 1;
            codePoint = s.codePointAt(off);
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
        EStr small = flat(target);
        EStr big = flat(str);
        long smallLen = small == null ? 0 : small.length();
        long bigLen = big == null ? 0 : big.length();

        boolean isGood = offset >= 0 && offset + smallLen <= bigLen;
        int i = 0;
        int off = (int) Math.max(0, Math.min(offset, Integer.MAX_VALUE));
        while (isGood && i < smallLen) {
            int code = big.unitAt(off);
            isGood = small.unitAt(i++) == code;
            off++;
            if (!isGood) {
                break;
            }
            if (code == '\n') {
                row++;
                col = 1;
            } else {
                col++;
                if (isSurrogate(code) && i < smallLen) {
                    isGood = small.unitAt(i++) == big.unitAt(off++);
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
     * {@code offset} leaves it unchanged. The first occurrence ({@link EStrs#indexOf}), as native's
     * naive scan finds.
     */
    public static Object findSubString(Object target, long offset, long row, long col, Object str) {
        EStr small = flat(target);
        EStr big = flat(str);
        int smallLen = small == null ? 0 : small.length();
        int bigLen = big == null ? 0 : big.length();

        long index = -1;
        if (smallLen == 0) {
            index = offset <= bigLen ? offset : -1;
        } else if (offset >= 0 && offset <= bigLen - smallLen) {
            index = EStrs.indexOf(big, small, (int) offset);
        }

        long targetEnd = index < 0 ? bigLen : index + smallLen;
        // `big.valid()` (ParserExports.cpp:302): the empty-string constant has no view; advancing over
        // it is a no-op anyway, as targetEnd is then at most 0.
        if (offset >= 0 && offset < targetEnd) {
            long[] rc = advance(big, (int) offset, (int) targetEnd, row, col);
            row = rc[0];
            col = rc[1];
        }
        return Shapes.tuple3JJJ(index, row, col);
    }

    /** advancePosition (ParserExports.cpp:142-160) over units {@code [o, end)}: {row, col}. */
    private static long[] advance(EStr big, int o, int end, long row, long col) {
        byte[] b = big.asciiArray();
        int base = big.offset();
        if (b != null) {
            for (int k = base + o, e = base + end; k < e; k++) {
                if (b[k] == '\n') {
                    col = 1;
                    row++;
                } else {
                    col++;
                }
            }
            return new long[] {row, col};
        }
        char[] w = big.wideArray();
        while (o < end) {
            char code = w[base + o++];
            if (code == '\n') {
                col = 1;
                row++;
            } else {
                col++;
                if (isSurrogate(code) && o < end) {
                    o++;
                }
            }
        }
        return new long[] {row, col};
    }

    /**
     * {@code chompBase10 : Int -> String -> Int} (ParserExports.cpp:311-324): the offset after the run
     * of ASCII digits starting at {@code offset}. {@code offset} must be non-negative (unchecked
     * natively; here a negative one throws).
     */
    public static long chompBase10(long offset, Object str) {
        java.util.Objects.checkIndex(offset, Long.MAX_VALUE); // a negative offset throws, as charAt did
        EStr s = flat(str);
        int len = s == null ? 0 : s.length();
        while (offset < len) {
            int code = s.unitAt((int) offset);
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
        java.util.Objects.checkIndex(offset, Long.MAX_VALUE); // a negative offset throws, as charAt did
        EStr s = flat(str);
        int len = s == null ? 0 : s.length();
        long total = 0;
        while (offset < len) {
            long digit = (long) s.unitAt((int) offset) - 0x30;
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
        java.util.Objects.checkIndex(offset, Long.MAX_VALUE); // a negative offset throws, as charAt did
        EStr s = flat(str);
        int len = s == null ? 0 : s.length();
        long total = 0;
        while (offset < len) {
            int code = s.unitAt((int) offset);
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
