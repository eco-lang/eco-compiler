package kernel;

import static eco.kernel.elm.Url.percentDecode;
import static eco.kernel.elm.Url.percentEncode;

import eco.runtime.Rt;
import eco.runtime.Custom;
import eco.runtime.Empty;
import kernel.support.KT;

/**
 * Self-test of the elm/url kernel (eco.kernel.elm.Url), a port of
 * elm-kernel-cpp/src/url/UrlExports.cpp. Cases from the {@code -- CHECK:} lines of test/elm-url/src,
 * test/elm-conformance/src/UrlPercent*.elm and test/elm-bugs/src/UrlIssue54*.elm, plus the native
 * edge rules (lone surrogates as 3-byte sequences, a {@code %} too near the end, strict UTF-8).
 */
public final class UrlTest {
    private UrlTest() {}

    private static final KT t = KT.start("UrlTest");

    /** {@code Just "s"} / {@code Nothing} rendered. */
    private static String maybe(Object v) {
        if (v == Empty.INSTANCE) {
            return "Nothing";
        }
        Custom c = (Custom) v;
        if (c.tag() != 0 || c.arity() != 1) {
            return "BAD " + v;
        }
        return "Just " + KT.show(c.get(0));
    }

    private static void dec(String what, String want, String in) {
        t.eq(what, want, maybe(percentDecode(KT.s(in))));
    }

    public static void main(String[] args) {
        // UrlPercentEncodeTest, UrlPercentEncodeReservedTest
        t.shows("encode1", "\"hello%20world\"", percentEncode(KT.s("hello world")));
        t.shows("encode2", "\"a%26b%3Dc\"", percentEncode(KT.s("a&b=c")));
        t.shows("encode3 unreserved kept", "\"a(b)!*'~\"", percentEncode(KT.s("a(b)!*'~")));
        t.shows("encode space", "\"a%20b%26c\"", percentEncode(KT.s("a b&c")));
        t.shows("encode -_. kept", "\"Az09-_.\"", percentEncode(KT.s("Az09-_.")));
        t.shows("encode reserved", "\"%2F%3F%23%5B%5D%40%24%2B%2C%3B%3A%25\"", percentEncode(KT.s("/?#[]@$+,;:%")));
        t.shows("encode euro as UTF-8", "\"%E2%82%AC\"", percentEncode(KT.s("€")));
        t.shows("encode astral", "\"%F0%9F%98%80\"", percentEncode(KT.s("😀")));
        // UrlIssue54: a lone surrogate is encoded as its own 3-byte sequence (StringOps::toStdString).
        t.shows("encode lone high surrogate", "\"a%ED%A0%80b\"", percentEncode(KT.s("a\uD800b")));
        t.shows("encode lone low surrogate", "\"%ED%B0%80\"", percentEncode(KT.s("\uDC00")));
        t.shows("encode reversed pair", "\"%ED%B8%80%ED%A0%BD\"", percentEncode(KT.s("\uDE00\uD83D")));
        t.same("encode empty", Empty.INSTANCE, percentEncode(Empty.INSTANCE));
        t.shows("encode NUL", "\"%00\"", percentEncode(KT.s("\0")));

        // UrlPercentDecodeTest, UrlPercentDecodePlusTest
        dec("decode1", "Just \"hello world\"", "hello%20world");
        dec("decode2", "Just \"a&b=c\"", "a%26b%3Dc");
        dec("decode plus kept", "Just \"a+b\"", "a+b");
        dec("decode encoded plus", "Just \"c++\"", "c%2B%2B");
        dec("decode lower hex", "Just \"é\"", "%c3%a9");
        dec("decode empty", "Just <>", "");
        dec("decode only an escape", "Just \" \"", "%20");
        // UrlPercentDecodeInvalidUtf8Test
        dec("bad lead FF", "Nothing", "%FF");
        dec("truncated E282", "Nothing", "%E2%82");
        dec("surrogate EDA080", "Nothing", "%ED%A0%80");
        dec("overlong C0AF", "Nothing", "%C0%AF");
        dec("valid euro", "Just \"€\"", "%E2%82%AC");
        dec("above 10FFFF", "Nothing", "%F4%90%80%80");
        dec("bad continuation", "Nothing", "%C3%28");
        dec("lead F8", "Nothing", "%F8%80%80%80%80");
        // A `%` needs two following bytes, both hex.
        dec("% at end", "Nothing", "abc%");
        dec("% one char", "Nothing", "%4");
        dec("% then end at i+2", "Nothing", "a%4");
        dec("%41 at the very end", "Just \"aA\"", "a%41");
        dec("% non-hex", "Nothing", "%G1");
        dec("% non-ASCII after", "Nothing", "%é");
        // Non-ASCII text passes through its UTF-8; a lone surrogate's 3 bytes are not valid UTF-8.
        dec("non-ASCII passes", "Just \"é😀\"", "é😀");
        dec("lone surrogate in input", "Nothing", "a\uD800");
        // UrlRoundTripTest
        dec("roundtrip1", "Just \"hello world\"", Rt.str(percentEncode(KT.s("hello world"))));
        dec("roundtrip2", "Just \"a/b?c=d&e=f\"", Rt.str(percentEncode(KT.s("a/b?c=d&e=f"))));
        t.done();
    }
}
