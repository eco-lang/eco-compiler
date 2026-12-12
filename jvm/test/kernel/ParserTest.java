package kernel;

import static eco.kernel.elm.Parser.chompBase10;
import static eco.kernel.elm.Parser.consumeBase;
import static eco.kernel.elm.Parser.consumeBase16;
import static eco.kernel.elm.Parser.findSubString;
import static eco.kernel.elm.Parser.isAsciiCode;
import static eco.kernel.elm.Parser.isSubChar;
import static eco.kernel.elm.Parser.isSubString;

import eco.runtime.Closure;
import eco.runtime.ElmChar;
import eco.runtime.Empty;
import java.util.ArrayList;
import java.util.List;
import kernel.support.KT;

/**
 * Self-test of the elm/parser kernel (eco.kernel.elm.Parser), a port of
 * elm-kernel-cpp/src/parser/ParserExports.cpp: UTF-16 offsets, row/column rules (a newline is the
 * next row at column 1; any other character, a surrogate pair included, one column), the lone
 * surrogate quirks of {@code isSubChar}/{@code isSubString}, {@code findSubString}'s empty target and
 * position, and the 64-bit wrap of {@code consumeBase}/{@code consumeBase16} (decision D16, pinned by
 * test/eco-divergence/src/ParserIntOverflowTest.elm).
 */
public final class ParserTest {
    private ParserTest() {}

    private static final KT t = KT.start("ParserTest");

    private static final List<Integer> seen = new ArrayList<>();

    /** A predicate that records the Char it was given and accepts {@code accept}. */
    private static Object pred(java.util.function.IntPredicate accept) {
        return Closure.ofFn1(c -> {
            int code = ((ElmChar) c).code;
            seen.add(code);
            return accept.test(code) ? Boolean.TRUE : Boolean.FALSE;
        });
    }

    public static void main(String[] args) {
        // isAsciiCode
        t.shows("isAsciiCode hit", "True", isAsciiCode('b', 1, "abc"));
        t.shows("isAsciiCode miss", "False", isAsciiCode('a', 1, "abc"));
        t.shows("isAsciiCode past end", "False", isAsciiCode('c', 3, "abc"));
        t.shows("isAsciiCode negative", "False", isAsciiCode('a', -1, "abc"));
        t.shows("isAsciiCode empty", "False", isAsciiCode('a', 0, Empty.INSTANCE));
        t.shows("isAsciiCode unit of a pair", "True", isAsciiCode(0xD83D, 0, "😀"));

        // isSubChar
        Object any = pred(c -> true);
        t.eq("isSubChar ascii", 1L, isSubChar(any, 0, "ab"));
        t.eq("isSubChar newline", -2L, isSubChar(any, 1, "a\nb"));
        t.eq("isSubChar rejected", -1L, isSubChar(pred(c -> false), 0, "ab"));
        t.eq("isSubChar past end", -1L, isSubChar(any, 2, "ab"));
        t.eq("isSubChar negative", -1L, isSubChar(any, -1, "ab"));
        t.eq("isSubChar empty", -1L, isSubChar(any, 0, Empty.INSTANCE));
        seen.clear();
        t.eq("isSubChar pair advances 2", 3L, isSubChar(any, 1, "a😀"));
        t.eq("isSubChar pair decoded", List.of(0x1F600), seen);
        seen.clear();
        // A lone high surrogate at the last unit advances 2, past the end (as Elm's JS kernel).
        t.eq("isSubChar lone high at end", 3L, isSubChar(any, 1, "a\uD800"));
        t.eq("isSubChar lone high passed as itself", List.of(0xD800), seen);
        seen.clear();
        t.eq("isSubChar lone low advances 2", 2L, isSubChar(any, 0, "\uDC00x"));
        t.eq("isSubChar lone low passed as itself", List.of(0xDC00), seen);
        seen.clear();
        t.eq("isSubChar high then non-low", 2L, isSubChar(any, 0, "\uD800x"));
        t.eq("isSubChar high then non-low passes the high", List.of(0xD800), seen);

        // isSubString
        t.shows("isSubString match", "(3,1,4)", isSubString("abc", 0, 1, 1, "abcd"));
        t.shows("isSubString at offset", "(4,1,5)", isSubString("cd", 2, 1, 3, "abcd"));
        t.shows("isSubString newline", "(3,2,2)", isSubString("a\nb", 0, 1, 1, "a\nbc"));
        t.shows("isSubString pair one column", "(3,1,3)", isSubString("a😀", 0, 1, 1, "a😀"));
        t.shows("isSubString mismatch advances matched units", "(-1,1,3)", isSubString("abx", 0, 1, 1, "abcd"));
        t.shows("isSubString does not fit", "(-1,1,1)", isSubString("abcde", 0, 1, 1, "abcd"));
        t.shows("isSubString negative offset", "(-1,5,6)", isSubString("a", -1, 5, 6, "abcd"));
        t.shows("isSubString empty target", "(2,1,1)", isSubString(Empty.INSTANCE, 2, 1, 1, "abcd"));
        t.shows("isSubString empty in empty", "(0,1,1)", isSubString(Empty.INSTANCE, 0, 1, 1, Empty.INSTANCE));
        // After a surrogate the next unit is compared without a column of its own; a mismatch there
        // keeps the column already counted.
        t.shows("isSubString surrogate then mismatch", "(-1,1,2)", isSubString("😁", 0, 1, 1, "😀"));
        // A target ending in a lone high surrogate: the unit after it in the source is not compared.
        t.shows("isSubString target ends at a high surrogate", "(1,1,2)", isSubString("\uD83D", 0, 1, 1, "😀"));

        // findSubString
        t.shows("findSubString found", "(2,1,5)", findSubString("cd", 0, 1, 1, "abcde"));
        t.shows("findSubString from offset", "(4,1,7)", findSubString("ab", 3, 1, 4, "ababab"));
        t.shows("findSubString none: to end", "(-1,1,6)", findSubString("x", 0, 1, 1, "abcde"));
        t.shows("findSubString rows", "(3,2,4)", findSubString("*/", 0, 1, 1, "a\nb*/c"));
        t.shows("findSubString empty target", "(2,1,1)", findSubString(Empty.INSTANCE, 2, 1, 1, "abc"));
        t.shows("findSubString empty target at end", "(3,1,1)", findSubString(Empty.INSTANCE, 3, 1, 1, "abc"));
        t.shows("findSubString empty target past end", "(-1,1,1)", findSubString(Empty.INSTANCE, 4, 1, 1, "abc"));
        t.shows("findSubString empty target, negative offset", "(-2,7,8)", findSubString(Empty.INSTANCE, -2, 7, 8, "abc"));
        t.shows("findSubString negative offset", "(-1,7,8)", findSubString("a", -1, 7, 8, "abc"));
        t.shows("findSubString pair one column", "(3,1,4)", findSubString("z", 0, 1, 1, "😀az"));
        t.shows("findSubString in empty", "(-1,1,1)", findSubString("a", 0, 1, 1, Empty.INSTANCE));

        // chompBase10
        t.eq("chompBase10 run", 4L, chompBase10(1, "a123b"));
        t.eq("chompBase10 none", 0L, chompBase10(0, "x1"));
        t.eq("chompBase10 at end", 2L, chompBase10(2, "12"));
        t.eq("chompBase10 empty", 0L, chompBase10(0, Empty.INSTANCE));

        // consumeBase / consumeBase16
        t.shows("consumeBase 8", "(3,83)", consumeBase(8, 0, "1238"));
        t.shows("consumeBase 2", "(4,5)", consumeBase(2, 1, "b1012"));
        t.shows("consumeBase none", "(0,0)", consumeBase(10, 0, "x"));
        t.shows("consumeBase16", "(6,11259375)", consumeBase16(0, "abCDeFg"));
        t.shows("consumeBase16 none", "(1,0)", consumeBase16(1, "0x"));
        // ParserIntOverflowTest: wraps modulo 2^64.
        t.shows("consumeBase 10 wraps", "(20,-8446744073709551616)", consumeBase(10, 0, "10000000000000000000"));
        t.shows("consumeBase16 wraps", "(17,1)", consumeBase16(0, "10000000000000001"));
        t.shows("consumeBase16 to -1", "(16,-1)", consumeBase16(0, "ffffffffffffffff"));
        t.done();
    }
}
