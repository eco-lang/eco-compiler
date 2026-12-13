package kernel;

import static eco.kernel.elm.String.*;
import static kernel.support.StrCheck.codes;
import static kernel.support.StrCheck.list;
import static kernel.support.StrCheck.s;
import static kernel.support.StrCheck.units;

import eco.runtime.Rt;
import eco.runtime.Closure;
import eco.runtime.ElmChar;
import eco.runtime.Empty;
import eco.runtime.Shapes;
import java.util.ArrayList;
import java.util.List;
import kernel.support.StrCheck;

/**
 * Self-test of the String kernel (eco.kernel.elm.String). Expected values come from the native
 * kernel (elm-kernel-cpp/src/core/StringExports.cpp, runtime/src/allocator/StringOps.*) and, where
 * cited, from the {@code -- CHECK:} lines of the E2E tests under test/elm-core/src and
 * test/eco-divergence/src.
 */
public final class StringTest {
    private StringTest() {}

    private static final StrCheck t = StrCheck.start("StringTest");

    private static void shows(String what, String want, Object got) {
        t.shows(what, want, got);
    }

    /** {@code \c -> c} with the Char boxed (D4). */
    private static final Object CONS_CODE = Closure.ofFn2((c, acc) -> Shapes.cons(
            Long.valueOf(((ElmChar) c).code), acc));

    public static void main(String[] args) {
        lengthAppendJoin();
        consUnconsFromList();
        slicing();
        splitting();
        linesWords();
        reverseCase();
        trimming();
        searching();
        toIntTests();
        toFloatTests();
        fromNumberTests();
        higherOrder();
        t.done();
    }

    private static void lengthAppendJoin() {
        t.eq("length empty", 0L, length(Empty.INSTANCE));
        t.eq("length ascii", 5L, length(s("hello")));
        // StringAstralToListFromListTest: "a😀b" is 4 units.
        t.eq("length astral units", 4L, length(s("a\uD83D\uDE00b")));
        shows("append", "\"ab\"", append(s("a"), s("b")));
        shows("append empty empty", "<empty>", append(Empty.INSTANCE, Empty.INSTANCE));
        shows("append left empty", "\"b\"", append(Empty.INSTANCE, s("b")));
        // StringJoinTest
        shows("join1", "\"a, b, c\"", join(s(", "), list(s("a"), s("b"), s("c"))));
        shows("join_empty_sep", "\"xy\"", join(Empty.INSTANCE, list(s("x"), s("y"))));
        shows("join_empty_list", "<empty>", join(s("-"), Empty.INSTANCE));
        shows("join_single", "\"only\"", join(s("-"), list(s("only"))));
        shows("join_all_empty", "<empty>", join(s("-"), list(Empty.INSTANCE)));
        shows("join_empties_no_sep", "<empty>", join(Empty.INSTANCE, list(Empty.INSTANCE, Empty.INSTANCE)));
        shows("join two empties with sep", "\"-\"", join(s("-"), list(Empty.INSTANCE, Empty.INSTANCE)));
    }

    private static void consUnconsFromList() {
        shows("cons ascii", "\"abc\"", cons('a', s("bc")));
        shows("cons onto empty", "\"a\"", cons('a', Empty.INSTANCE));
        // StringAstralUnconsTest: cons_len 3 for 😀 onto a one-unit String.
        t.eq("cons astral pair", "D83D DE00 62", units(cons(0x1F600, s("b"))));
        t.eq("cons lone surrogate", "D800 62", units(cons(0xD800, s("b"))));
        t.eq("cons above range is FFFD", "FFFD", units(cons(0x110000, Empty.INSTANCE)));
        t.eq("cons negative is FFFD", "FFFD", units(cons(-1, Empty.INSTANCE)));
        shows("uncons empty", "<empty>", uncons(Empty.INSTANCE));
        shows("uncons one", "Just ('a',<empty>)", uncons(s("a")));
        shows("uncons ascii", "Just ('a',\"bc\")", uncons(s("abc")));
        // StringAstralUnconsTest: uncons_code 128512, rest length 1.
        shows("uncons astral", "Just (U+1F600,\"b\")", uncons(s("\uD83D\uDE00b")));
        shows("uncons lone high", "Just (U+D800,\"b\")", uncons(s("\uD800b")));
        shows("uncons lone low then high", "Just (U+DC00,\"\\uD800\")", uncons(s("\uDC00\uD800")));
        // StringAstralToListFromListTest: fromlist_units 4.
        Object fl = fromList(list(ElmChar.of('a'), ElmChar.of(0x1F600), ElmChar.of('b')));
        t.eq("fromList astral", "61 D83D DE00 62", units(fl));
        shows("fromList empty", "<empty>", fromList(Empty.INSTANCE));
        t.eq("fromList lone surrogates kept", "DC00 D800",
                units(fromList(list(ElmChar.of(0xDC00), ElmChar.of(0xD800)))));
    }

    private static void slicing() {
        // StringSliceTest
        shows("slice1", "\"ell\"", slice(1, 4, s("Hello")));
        shows("slice_neg", "\"ell\"", slice(1, -1, s("Hello")));
        shows("slice_start", "\"Hel\"", slice(0, 3, s("Hello World")));
        shows("slice_end", "\"rld\"", slice(-3, 5, s("World")));
        shows("slice whole", "\"Hello\"", slice(0, 5, s("Hello")));
        shows("slice empty range", "<empty>", slice(3, 3, s("Hello")));
        shows("slice reversed range", "<empty>", slice(4, 1, s("Hello")));
        shows("slice clamp", "\"llo\"", slice(2, 100, s("Hello")));
        shows("slice far negative", "\"He\"", slice(-100, 2, s("Hello")));
        shows("slice of empty", "<empty>", slice(0, 3, Empty.INSTANCE));
        shows("slice huge", "<empty>", slice(Long.MAX_VALUE, Long.MAX_VALUE, s("Hello")));
        shows("slice min", "\"Hello\"", slice(Long.MIN_VALUE, Long.MAX_VALUE, s("Hello")));
        // UTF-16 units: cuts a pair.
        t.eq("slice cuts pair", "D83D", units(slice(1, 2, s("a\uD83D\uDE00b"))));
        // StringLeftRightDropTest via slice: left 3, right 3, dropLeft 3, dropRight 2 of "Hello".
        shows("left1", "\"Hel\"", slice(0, 3, s("Hello")));
        shows("right1", "\"llo\"", slice(5 - 3, 5, s("Hello")));
        shows("dropLeft1", "\"lo\"", slice(3, 5, s("Hello")));
        shows("dropRight1", "\"Hel\"", slice(0, 5 - 2, s("Hello")));
    }

    private static void splitting() {
        // StringSplitTest
        t.eq("split_comma", "a|b|c", show(join(s("|"), split(s(","), s("a,b,c")))));
        t.eq("split_multichar", "ab|cd", show(join(s("|"), split(s("::"), s("ab::cd")))));
        shows("split_trailing", "[\"a\",<empty>]", split(s(","), s("a,")));
        // StringZeroLenSplitTest: empty parts are Empty.
        shows("split_ascii", "[<empty>,<empty>]", split(s(","), s(",")));
        shows("split_ascii_mixed", "[<empty>,\"a\",<empty>,\"b\",<empty>]", split(s(","), s(",a,,b,")));
        shows("split_ascii_long_sep", "[<empty>,<empty>,<empty>]", split(s("abcd"), s("abcdabcd")));
        shows("split_utf16_mixed", "[<empty>,\"a\",<empty>,\"b\",<empty>]",
                split(s("\u00E9"), s("\u00E9a\u00E9\u00E9b\u00E9")));
        shows("split_utf16_long_sep", "[<empty>,<empty>,<empty>]",
                split(s("\u00E9\u00E9\u00E9\u00E9"), s("\u00E9".repeat(8))));
        shows("split_empty_input", "[<empty>]", split(s(","), Empty.INSTANCE));
        shows("split_empty_both", "[<empty>]", split(Empty.INSTANCE, Empty.INSTANCE));
        t.eq("split_big", 2001, StrCheck.elems(split(s(","), s(",".repeat(2000)))).size());
        shows("split no match", "[\"abc\"]", split(s("x"), s("abc")));
        shows("split sep longer", "[\"ab\"]", split(s("abc"), s("ab")));
        shows("split overlap left first", "[<empty>,\"a\"]", split(s("aa"), s("aaa")));
        // Empty separator: one String per code point (StringOps.cpp:1160; JS splits units).
        shows("split empty sep", "[\"a\",\"\\uD83D\\uDE00\",\"b\"]", split(Empty.INSTANCE, s("a\uD83D\uDE00b")));
        shows("split empty sep lone", "[\"\\uDE00\",\"\\uD83D\"]", split(Empty.INSTANCE, s("\uDE00\uD83D")));
    }

    private static String show(Object v) {
        return Rt.str(v);
    }

    private static void linesWords() {
        // StringWordsLinesTest
        shows("words1", "[\"hello\",\"world\"]", words(s("hello world")));
        shows("lines1", "[\"line1\",\"line2\"]", lines(s("line1\nline2")));
        // StringZeroLenSplitTest: lines_ascii, lines_utf16, lines_empty.
        shows("lines_ascii", "[<empty>,<empty>,<empty>,<empty>]", lines(s("\n\n\r\n")));
        shows("lines_utf16", "[<empty>,\"\\u00E9\",<empty>]", lines(s("\n\u00E9\n")));
        shows("lines_empty", "[<empty>]", lines(Empty.INSTANCE));
        shows("lines cr", "[\"a\",\"b\",\"c\"]", lines(s("a\rb\r\nc")));
        shows("lines cr cr", "[\"a\",<empty>,\"b\"]", lines(s("a\r\rb")));
        shows("lines lf cr", "[\"a\",<empty>,\"b\"]", lines(s("a\n\rb")));
        shows("lines no break", "[\"abc\"]", lines(s("abc")));
        shows("words empty", "[<empty>]", words(Empty.INSTANCE));
        shows("words all space", "[<empty>]", words(s(" \t\n ")));
        shows("words runs", "[\"a\",\"b\",\"c\"]", words(s("  a \t\n b\u00A0\u3000c\uFEFF")));
        shows("words js set", "[\"a\",\"b\",\"c\",\"d\",\"e\"]",
                words(s("a\u1680b\u2007c\u2028d\u205Fe")));
        // U+0085, U+180E, U+200B and U+001C are not in JavaScript's \s.
        shows("words not ws", "[\"a\\u0085b\\u200Bc\\u001Cd\\u180Ee\"]", words(s("a\u0085b\u200Bc\u001Cd\u180Ee")));
    }

    private static void reverseCase() {
        shows("reverse empty", "<empty>", reverse(Empty.INSTANCE));
        shows("reverse ascii", "\"olleh\"", reverse(s("hello")));
        // StringAstralReverseTest: rev_pair_kept.
        t.eq("reverse pair kept", "62 D83D DE00 61", units(reverse(s("a\uD83D\uDE00b"))));
        t.eq("reverse twice id", "x\uD83D\uDE00\uD834\uDD1Ey",
                reverse(reverse(s("x\uD83D\uDE00\uD834\uDD1Ey"))));
        t.eq("reverse lone surrogates", "DC00 61 D800", units(reverse(s("\uD800a\uDC00"))));
        // Two lone surrogates in reverse order become a valid pair, as reversing the Chars gives.
        t.eq("reverse low-high", "D800 DC00", units(reverse(s("\uDC00\uD800"))));

        // CharSimpleCaseTest (test/eco-divergence/src): str up / str lo sigma / fi / istanbul /
        // deseret / lone / ascii.
        t.eq("str up", "53 54 52 41 DF 45", units(toUpper(s(codes(0x73, 0x74, 0x72, 0x61, 0xDF, 0x65)))));
        t.eq("str lo sigma", "3BF 3B4 3BF 3C3", units(toLower(s(codes(0x39F, 0x394, 0x39F, 0x3A3)))));
        t.eq("str up fi", "FB01 58", units(toUpper(s(codes(0xFB01, 0x78)))));
        t.eq("str lo istanbul", "69 73 74 61 6E 62 75 6C",
                units(toLower(s(codes(0x130, 0x73, 0x74, 0x61, 0x6E, 0x62, 0x75, 0x6C)))));
        t.eq("str up deseret", "D801 DC00 58", units(toUpper(s(codes(0x10428, 0x78)))));
        t.eq("str up deseret len", 3L, length(toUpper(s(codes(0x10428, 0x78)))));
        t.eq("str up lone", "D800 41", units(toUpper(s(codes(0xD800, 0x61)))));
        t.eq("str ascii", "SI", toUpper(s(codes(0x17F, 0x131))));
        shows("toUpper empty", "<empty>", toUpper(Empty.INSTANCE));
        shows("toLower empty", "<empty>", toLower(Empty.INSTANCE));
        shows("toLower ascii", "\"hello world!\"", toLower(s("HeLLo WORLD!")));
        // The String functions agree with String.map Char.toUpper/toLower (KERN_008).
        Object mixed = s(codes(0x1F80, 0x1FB3, 0x1FF3, 0x1C4, 0x1C5, 0x1C6, 0x1E9E, 0xDF, 0x10429, 0xD801));
        Object up = Closure.ofFn1(c -> ElmChar.of(eco.kernel.elm.Char.toUpper(((ElmChar) c).code)));
        Object lo = Closure.ofFn1(c -> ElmChar.of(eco.kernel.elm.Char.toLower(((ElmChar) c).code)));
        t.eq("toUpper == map Char.toUpper", map(up, mixed), toUpper(mixed));
        t.eq("toLower == map Char.toLower", map(lo, mixed), toLower(mixed));
        t.eq("case keeps length", 11L, length(toUpper(mixed)));
    }

    private static void trimming() {
        // StringTrimTest
        shows("trim1", "\"hello\"", trim(s("  hello  ")));
        shows("trimLeft1", "\"hello  \"", trimLeft(s("  hello  ")));
        shows("trimRight1", "\"  hello\"", trimRight(s("  hello  ")));
        shows("trim all ws", "<empty>", trim(s(" \t\r\n\u000B\f\u00A0\u2000\u200A\u2029\u202F\u3000\uFEFF")));
        shows("trimLeft all ws", "<empty>", trimLeft(s("   ")));
        shows("trimRight all ws", "<empty>", trimRight(s("   ")));
        shows("trim empty", "<empty>", trim(Empty.INSTANCE));
        shows("trim js set only", "\"\\u0085x\\u200B\"", trim(s("\u00A0\u0085x\u200B\uFEFF")));
        shows("trim keeps 1C", "\"\\u001Cx\"", trim(s("\u001Cx ")));
    }

    private static void searching() {
        // StringStartsEndsTest, StringContainsTest
        t.eq("starts_yes", Boolean.TRUE, startsWith(s("He"), s("Hello")));
        t.eq("starts_no", Boolean.FALSE, startsWith(s("lo"), s("Hello")));
        t.eq("ends_yes", Boolean.TRUE, endsWith(s("lo"), s("Hello")));
        t.eq("ends_no", Boolean.FALSE, endsWith(s("He"), s("Hello")));
        t.eq("contains_yes", Boolean.TRUE, contains(s("ell"), s("Hello")));
        t.eq("contains_no", Boolean.FALSE, contains(s("xyz"), s("Hello")));
        t.eq("contains_empty", Boolean.TRUE, contains(Empty.INSTANCE, s("Hello")));
        t.eq("contains empty in empty", Boolean.TRUE, contains(Empty.INSTANCE, Empty.INSTANCE));
        t.eq("contains in empty", Boolean.FALSE, contains(s("a"), Empty.INSTANCE));
        t.eq("startsWith empty", Boolean.TRUE, startsWith(Empty.INSTANCE, Empty.INSTANCE));
        t.eq("endsWith empty", Boolean.TRUE, endsWith(Empty.INSTANCE, s("x")));
        t.eq("startsWith longer", Boolean.FALSE, startsWith(s("Hello!"), s("Hello")));
        // StringIndexesTest
        shows("indexes1", "[0,8]", indexes(s("he"), s("he says hello")));
        shows("indexes_none", "<empty>", indexes(s("xyz"), s("hello")));
        shows("indexes_no_overlap", "[0,2]", indexes(s("aa"), s("aaaa")));
        shows("indexes_utf16", "[1,4]", indexes(s("<"), s("\u00E9<ab<")));
        shows("indexes empty needle", "<empty>", indexes(Empty.INSTANCE, s("abc")));
        shows("indexes astral units", "[3]", indexes(s("b"), s("a\uD83D\uDE00b")));
    }

    private static void toIntTests() {
        // StringToIntFloatTest: toInt_ok / toInt_fail; edge cases from StringOps.hpp:1685-1718.
        shows("toInt_ok", "Just 42", toInt(s("42")));
        shows("toInt_fail", "<empty>", toInt(s("abc")));
        shows("toInt plus", "Just 5", toInt(s("+5")));
        shows("toInt minus", "Just -5", toInt(s("-5")));
        shows("toInt plus alone", "<empty>", toInt(s("+")));
        shows("toInt minus alone", "<empty>", toInt(s("-")));
        shows("toInt plus minus", "<empty>", toInt(s("+-5")));
        shows("toInt plus plus", "<empty>", toInt(s("++5")));
        shows("toInt space", "<empty>", toInt(s(" 5")));
        shows("toInt trailing", "<empty>", toInt(s("5 ")));
        shows("toInt empty", "<empty>", toInt(Empty.INSTANCE));
        shows("toInt leading zeros", "Just 7", toInt(s("007")));
        shows("toInt -0", "Just 0", toInt(s("-0")));
        shows("toInt max", "Just 9223372036854775807", toInt(s("9223372036854775807")));
        shows("toInt min", "Just -9223372036854775808", toInt(s("-9223372036854775808")));
        shows("toInt overflow", "<empty>", toInt(s("9223372036854775808")));
        shows("toInt underflow", "<empty>", toInt(s("-9223372036854775809")));
        shows("toInt float", "<empty>", toInt(s("1.0")));
        shows("toInt exp", "<empty>", toInt(s("1e3")));
        shows("toInt hex", "<empty>", toInt(s("0x10")));
        // Non-ASCII digits: Long.parseLong would accept them.
        shows("toInt arabic digits", "<empty>", toInt(s("\u0661\u0662")));
        shows("toInt fullwidth", "<empty>", toInt(s("\uFF11")));
        shows("toInt 64 zeros then 1", "<empty>", toInt(s("0".repeat(64) + "1")));
        shows("toInt 63 zeros then 1", "Just 1", toInt(s("0".repeat(63) + "1")));
    }

    private static void toFloatTests() {
        // StringToIntFloatTest, StringToFloatOutOfRangeTest
        shows("toFloat_ok", "Just 3.14", toFloat(s("3.14")));
        shows("toFloat_fail", "<empty>", toFloat(s("xyz")));
        shows("overflow", "Just Infinity", toFloat(s("1e400")));
        shows("negOverflow", "Just -Infinity", toFloat(s("-1e400")));
        shows("underflow", "Just 0.0", toFloat(s("1.5e-400")));
        shows("inRange", "Just 1.0E300", toFloat(s("1e300")));
        shows("Infinity", "Just Infinity", toFloat(s("Infinity")));
        shows("+Infinity", "Just Infinity", toFloat(s("+Infinity")));
        shows("-Infinity", "Just -Infinity", toFloat(s("-Infinity")));
        shows("infinity", "<empty>", toFloat(s("infinity")));
        shows("inf", "<empty>", toFloat(s("inf")));
        shows("NaN", "<empty>", toFloat(s("NaN")));
        shows("nan", "<empty>", toFloat(s("nan")));
        shows("+-Infinity", "<empty>", toFloat(s("+-Infinity")));
        shows("Infinityx", "<empty>", toFloat(s("Infinity1")));
        shows("hex", "<empty>", toFloat(s("0x10")));
        shows("hexfloat", "<empty>", toFloat(s("0x1p3")));
        shows("binary", "<empty>", toFloat(s("0b1")));
        shows("octal", "<empty>", toFloat(s("0o7")));
        shows("java suffix d", "<empty>", toFloat(s("1d")));
        shows("java suffix f", "<empty>", toFloat(s("1.5f")));
        shows("space", "<empty>", toFloat(s(" 1")));
        shows("trailing space", "<empty>", toFloat(s("1 ")));
        shows("empty", "<empty>", toFloat(Empty.INSTANCE));
        shows(".5", "Just 0.5", toFloat(s(".5")));
        shows("5.", "Just 5.0", toFloat(s("5.")));
        shows("-.5", "Just -0.5", toFloat(s("-.5")));
        shows(".", "<empty>", toFloat(s(".")));
        shows("-", "<empty>", toFloat(s("-")));
        shows("+", "<empty>", toFloat(s("+")));
        shows("1e", "<empty>", toFloat(s("1e")));
        shows("1e+", "<empty>", toFloat(s("1e+")));
        shows("1E5", "Just 100000.0", toFloat(s("1E5")));
        shows("1e-2", "Just 0.01", toFloat(s("1e-2")));
        shows("int", "Just 42.0", toFloat(s("42")));
        shows("+1", "Just 1.0", toFloat(s("+1")));
        shows("-0", "Just -0.0", toFloat(s("-0")));
        shows("double sign", "<empty>", toFloat(s("--1")));
        shows("two dots", "<empty>", toFloat(s("1.2.3")));
        shows("e only", "<empty>", toFloat(s("e5")));
        shows(".e5", "<empty>", toFloat(s(".e5")));
        shows("underscore", "<empty>", toFloat(s("1_000")));
        shows("non-ascii", "<empty>", toFloat(s("\u0661")));
        shows("127 units ok", "Just 1.0", toFloat(s("0".repeat(126) + "1")));
        shows("128 units too long", "<empty>", toFloat(s("0".repeat(127) + "1")));
        shows("huge exponent", "Just Infinity", toFloat(s("1e99999999999999999999")));
        shows("tiny exponent", "Just 0.0", toFloat(s("1e-99999999999999999999")));
        shows("subnormal", "Just 4.9E-324", toFloat(s("5e-324")));
    }

    private static void fromNumberTests() {
        // StringFromIntFloatTest
        t.eq("fromInt1", "42", fromNumber_Int(42));
        t.eq("fromFloat1", "3.14", fromNumber_Float(3.14));
        t.eq("fromInt neg", "-9223372036854775808", fromNumber_Int(Long.MIN_VALUE));
        t.eq("fromFloat 1e21", "1e+21", fromNumber_Float(1e21));
        t.eq("fromFloat whole", "1", fromNumber_Float(1.0));
        t.eq("fromFloat NaN", "NaN", fromNumber_Float(Double.NaN));
        t.eq("fromNumber Long", "7", fromNumber(Long.valueOf(7)));
        t.eq("fromNumber Double", "0.5", fromNumber(Double.valueOf(0.5)));
    }

    private static void higherOrder() {
        Object astral = s("a\uD83D\uDE00b");
        // StringAstralFoldTest: foldl_codes [98,128512,97], foldr_codes [97,128512,98].
        shows("foldl_codes", "[98,128512,97]", foldl(CONS_CODE, Empty.INSTANCE, astral));
        shows("foldr_codes", "[97,128512,98]", foldr(CONS_CODE, Empty.INSTANCE, astral));
        shows("foldl empty", "<empty>", foldl(CONS_CODE, Empty.INSTANCE, Empty.INSTANCE));
        // Lone surrogates are their own Chars; foldr combines a low only with a high before it.
        shows("foldl lone", "[55357,56832,56320]", foldl(CONS_CODE, Empty.INSTANCE, s("\uDC00\uDE00\uD83D")));
        shows("foldr lone", "[56320,56832,55357]", foldr(CONS_CODE, Empty.INSTANCE, s("\uDC00\uDE00\uD83D")));
        shows("foldl low then pair", "[128512,56832]", foldl(CONS_CODE, Empty.INSTANCE, s("\uDE00\uD83D\uDE00")));
        shows("foldr low then pair", "[56832,128512]", foldr(CONS_CODE, Empty.INSTANCE, s("\uDE00\uD83D\uDE00")));
        // StringFoldlTest: foldl1 "olleh", foldr1 "hello".
        Object consChar = Closure.ofFn2((c, acc) -> cons(((ElmChar) c).code, acc));
        shows("foldl1", "\"olleh\"", foldl(consChar, Empty.INSTANCE, s("hello")));
        shows("foldr1", "\"hello\"", foldr(consChar, Empty.INSTANCE, s("hello")));
        // Curried closure (stage arity 1 returning a closure): Closure.apply handles it.
        Object curried = Closure.ofFn1(c -> Closure.ofFn1(acc -> cons(((ElmChar) c).code, acc)));
        shows("foldl curried", "\"cba\"", foldl(curried, Empty.INSTANCE, s("abc")));

        // StringMapFilterTest: map1 "HELLO", filter1 "hll".
        Object up = Closure.ofFn1(c -> ElmChar.of(eco.kernel.elm.Char.toUpper(((ElmChar) c).code)));
        shows("map1", "\"HELLO\"", map(up, s("hello")));
        Object notVowel = Closure.ofFn1(c -> "aeiou".indexOf(((ElmChar) c).code) < 0 ? Boolean.TRUE : Boolean.FALSE);
        shows("filter1", "\"hll\"", filter(notVowel, s("hello")));
        shows("map empty", "<empty>", map(up, Empty.INSTANCE));
        Object none = Closure.ofFn1(c -> Boolean.FALSE);
        Object every = Closure.ofFn1(c -> Boolean.TRUE);
        shows("filter none", "<empty>", filter(none, s("abc")));
        // StringAstralMapTest: astral Chars are one call each and written back as pairs.
        List<Integer> seen = new ArrayList<>();
        Object record = Closure.ofFn1(c -> {
            seen.add(((ElmChar) c).code);
            return c;
        });
        t.eq("map astral identity", astral, map(record, astral));
        t.eq("map astral calls", List.of(0x61, 0x1F600, 0x62), seen);
        Object toAstral = Closure.ofFn1(c -> ElmChar.of(0x1F600));
        t.eq("map to astral", "D83D DE00 D83D DE00", units(map(toAstral, s("ab"))));
        Object toBad = Closure.ofFn1(c -> ElmChar.of(0x110000));
        t.eq("map to out of range", "FFFD", units(map(toBad, s("a"))));
        // StringAstralAnyAllFilterTest: filter keeps each Char's own units; lone surrogates kept.
        Object isAstral = Closure.ofFn1(c -> ((ElmChar) c).code > 0xFFFF ? Boolean.TRUE : Boolean.FALSE);
        t.eq("filter astral", "D83D DE00", units(filter(isAstral, astral)));
        t.eq("filter keeps lone", "D800 61", units(filter(every, s("\uD800a"))));
        // any / all: StringAnyAllTest, StringAstralAnyAllFilterTest (any_emoji, any_half, all_astral).
        Object isO = Closure.ofFn1(c -> ((ElmChar) c).code == 'o' ? Boolean.TRUE : Boolean.FALSE);
        t.eq("any_yes", Boolean.TRUE, any(isO, s("hello")));
        t.eq("any_no", Boolean.FALSE, any(isO, s("hi")));
        t.eq("any empty", Boolean.FALSE, any(every, Empty.INSTANCE));
        t.eq("all empty", Boolean.TRUE, all(none, Empty.INSTANCE));
        t.eq("any_emoji", Boolean.TRUE, any(isAstral, astral));
        Object isHalf = Closure.ofFn1(c -> {
            int k = ((ElmChar) c).code;
            return k >= 0xD800 && k <= 0xDFFF ? Boolean.TRUE : Boolean.FALSE;
        });
        t.eq("any_half", Boolean.FALSE, any(isHalf, astral));
        t.eq("any lone half", Boolean.TRUE, any(isHalf, s("a\uD83D")));
        t.eq("all_astral", Boolean.TRUE, all(isAstral, s("\uD83D\uDE00\uD834\uDD1E")));
        t.eq("all_bmp", Boolean.FALSE, all(isAstral, astral));
        // any stops at the first True.
        int[] calls = {0};
        Object countingTrue = Closure.ofFn1(c -> {
            calls[0]++;
            return Boolean.TRUE;
        });
        any(countingTrue, s("abc"));
        t.eq("any stops", 1, calls[0]);
        calls[0] = 0;
        Object countingFalse = Closure.ofFn1(c -> {
            calls[0]++;
            return Boolean.FALSE;
        });
        all(countingFalse, s("abc"));
        t.eq("all stops", 1, calls[0]);

        // Long input: iteration, not recursion.
        Object big = s("x".repeat(1_000_000));
        Object count = Closure.ofFn2((c, acc) -> (Long) acc + 1);
        t.eq("foldl long", 1_000_000L, foldl(count, 0L, big));
        t.eq("foldr long", 1_000_000L, foldr(count, 0L, big));
        t.eq("split long", 1_000_001, StrCheck.elems(split(s(","), s(",".repeat(1_000_000)))).size());
    }
}
