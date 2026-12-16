package eco.runtime;

import eco.kernel.elm.VirtualDom;
import eco.kernel.elm.html.HtmlWriter;
import eco.kernel.system.io.http.HttpText;
import eco.kernel.system.io.httpclient.ByteText;
import eco.kernel.system.io.stream.Utf8Text;
import eco.runtime.platform.PortJson;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.SplittableRandom;
import runtime.support.T;

/**
 * Phase 5 sub-plan 03, group C (platform and io): the byte edges of the platform kernels work on Elm
 * Strings directly ({@link Utf8Text}, the HTML writer, the port JSON quoting). Every input runs in every
 * form (byte form, char form also for ASCII text, shared slices with an offset, ropes of random shape whose
 * cuts may fall inside a surrogate pair, a left-deep append chain) and must give what the phase-4 code gave
 * on the same text as a {@code java.lang.String} (oracles: {@link ByteText}, {@link HttpText#decodeLenient},
 * which are that code), and what the flat {@link EStrs} helpers give.
 */
public final class PlatformTextTest {
    private PlatformTextTest() {}

    static final SplittableRandom RND = new SplittableRandom(Long.getLong("seed", 20261213L));
    static T t;

    static final String LONG = "The quick brown fox jumps over the lazy dog. ".repeat(30);

    static final String[] TEXTS = {
        "", "a", "ab", "hello world", "é", "naïve café", "日本語テキスト", "😀x😀", "\uD800", "\uDC00a", "x\uD83D",
        "a😀\uDE00b", "\uD83D😀", "􏿿\uDBFF", "<p>&\"'</p></style>", "</</",
        "Line1\nLine2\r\n\t\u0001\u001f", "\u007f\u0080߿ࠀ￿", LONG, LONG + "é😀", "x".repeat(1500),
        "😀".repeat(700), "a\uD800".repeat(600),
    };

    public static void main(String[] args) {
        t = T.start("PlatformTextTest");
        for (String s : TEXTS) {
            List<Object> fs = forms(s);
            for (int k = 0; k < fs.size(); k++) {
                encodeCase(s, fs.get(k), k);
                htmlCase(s, fs.get(k), k);
                quoteCase(s, fs.get(k), k);
            }
            decodeCases(s);
        }
        javaInput();
        lenientDecode();
        ownership();
        t.done();
    }

    // ---- forms -----------------------------------------------------------------------------------

    static boolean ascii(String s) {
        for (int i = 0; i < s.length(); i++) {
            if (s.charAt(i) >= 0x80) {
                return false;
            }
        }
        return true;
    }

    static List<Object> forms(String s) {
        List<Object> out = new ArrayList<>();
        out.add(EStrs.fromJava(s));
        if (s.isEmpty()) {
            return out;
        }
        out.add(new EStr(s.toCharArray(), 0, s.length()));
        String padded = "##" + s + "~";
        if (ascii(s)) {
            out.add(new EStr(padded.getBytes(StandardCharsets.ISO_8859_1), 2, s.length()));
        }
        out.add(new EStr(padded.toCharArray(), 2, s.length()));
        if (s.length() >= 2) {
            for (int r = 0; r < 3; r++) {
                out.add(rope(s, 0, s.length(), 0));
            }
            Object deep = EStrs.fromUnit(s.charAt(0));
            int step = Math.max(1, s.length() / 64);
            int at = 1;
            while (at < s.length()) {
                int to = Math.min(s.length(), at + step);
                Object piece = leaf(s.substring(at, to));
                deep = EStrs.rope(deep, piece, to);
                at = to;
            }
            out.add(deep);
            // A rope with one child already flattened (its cached copy is read as a leaf).
            ERope half = EStrs.rope(rope(s, 0, s.length(), 0), EStrs.fromUnit('z'), s.length() + 1);
            EStrs.flat(half);
            out.add(EStrs.rope(half, EStrs.fromJava(s), 2 * s.length() + 1));
        }
        return out;
    }

    /** The text of a form (the last form above is not {@code s}). */
    static String textOf(Object v) {
        return EStrs.toJava(v);
    }

    static Object leaf(String s) {
        if (ascii(s) && RND.nextBoolean()) {
            byte[] b = s.getBytes(StandardCharsets.ISO_8859_1);
            return new EStr(b, 0, b.length);
        }
        return new EStr(s.toCharArray(), 0, s.length());
    }

    static Object rope(String s, int from, int to, int depth) {
        int n = to - from;
        if (n == 1 || depth > 12 || (depth > 0 && RND.nextInt(5) == 0)) {
            return leaf(s.substring(from, to));
        }
        int cut = from + 1 + RND.nextInt(n - 1);
        return EStrs.rope(rope(s, from, cut, depth + 1), rope(s, cut, to, depth + 1), n);
    }

    static String name(String what, String s, int form) {
        String head = s.length() > 24 ? s.substring(0, 24) + "..." : s;
        StringBuilder sb = new StringBuilder(what).append(" \"");
        for (int i = 0; i < head.length(); i++) {
            char c = head.charAt(i);
            sb.append(c < 0x20 || c > 0x7e ? String.format("\\u%04x", (int) c) : String.valueOf(c));
        }
        return sb.append("\" (").append(s.length()).append(") form ").append(form).toString();
    }

    // ---- Elm String -> UTF-8 -----------------------------------------------------------------------

    static void encodeCase(String s0, Object v, int k) {
        String s = textOf(v);
        byte[] want = ByteText.utf8(s); // phase-4 encoder over Java text (toStdString's rules)
        byte[] got = Utf8Text.encode(v);
        if (!Arrays.equals(want, got)) {
            t.eq(name("encode", s0, k), Arrays.toString(want), Arrays.toString(got));
            return;
        }
        t.ok(name("encode", s0, k), Arrays.equals(EStrs.toUtf8(v), got));
        t.eq(name("width", s0, k), (long) want.length, Utf8Text.width(v));
        byte[] buf = new byte[want.length + 5];
        int end = Utf8Text.encodeInto(v, buf, 3);
        t.ok(name("encodeInto", s0, k), end == 3 + want.length
                && Arrays.equals(Arrays.copyOfRange(buf, 3, end), want));
        t.eq(name("byteString", s0, k), new String(want, StandardCharsets.ISO_8859_1), Utf8Text.byteString(v));
        t.ok(name("HttpText.utf8", s0, k), Arrays.equals(want, HttpText.utf8(v)));
    }

    // ---- UTF-8 -> Elm String -----------------------------------------------------------------------

    static void decodeCases(String s) {
        byte[] b = ByteText.utf8(s);
        String l1 = new String(b, StandardCharsets.ISO_8859_1);
        String want = HttpText.decodeLenient(l1); // phase-4 allocStringFromUTF8 over a byte string
        check("decode", s, want, Utf8Text.decode(b));
        check("decodeOwned", s, want, Utf8Text.decodeOwned(b.clone()));
        check("fromByteString", s, want, Utf8Text.fromByteString(l1));
        check("HttpText.elm", s, want, HttpText.elm(l1));
        byte[] big = Arrays.copyOf(b, b.length * 3 + 2);
        check("decodeOwned slack", s, want, Utf8Text.decodeOwned(big, b.length));
    }

    static void check(String what, String s, String want, Object got) {
        Object w = EStrs.fromJava(want);
        t.ok(name(what, s, 0), EStrs.equal(w, got) && (want.isEmpty() == (got == Empty.INSTANCE)));
    }

    /** Invalid UTF-8 decodes as native allocStringFromUTF8 (HeapHelpers.hpp:488-556), as phase 4's byte-string decoder. */
    static void lenientDecode() {
        byte[][] cases = {
            {(byte) 0x80}, {(byte) 0xff, 'a'}, {(byte) 0xc3}, {(byte) 0xe6, (byte) 0x97}, {(byte) 0xf0, (byte) 0x9f},
            {'a', (byte) 0xed, (byte) 0xa0, (byte) 0x80, 'b'}, {(byte) 0xf7, (byte) 0xbf, (byte) 0xbf, (byte) 0xbf},
            {(byte) 0xc0, (byte) 0x80}, {(byte) 0xe0, 'x', 'y'}, {(byte) 0xef, (byte) 0xbb, (byte) 0xbf, 'z'},
        };
        for (byte[] c : cases) {
            String l1 = new String(c, StandardCharsets.ISO_8859_1);
            String want = HttpText.decodeLenient(l1);
            check("lenient " + Arrays.toString(c), "", want, Utf8Text.decode(c));
            check("lenient owned " + Arrays.toString(c), "", want, Utf8Text.decodeOwned(c.clone()));
            check("lenient bytestring " + Arrays.toString(c), "", want, Utf8Text.fromByteString(l1));
        }
    }

    /** An all-ASCII owned array is kept (no copy) unless most of it is unused; other input is copied. */
    static void ownership() {
        byte[] a = "hello, world".getBytes(StandardCharsets.US_ASCII);
        Object v = Utf8Text.decodeOwned(a);
        t.ok("decodeOwned keeps an ASCII array", v instanceof EStr e && e.asciiArray() == a && e.offset() == 0);
        byte[] slack = new byte[1000];
        Arrays.fill(slack, 0, 10, (byte) 'q');
        Object w = Utf8Text.decodeOwned(slack, 10);
        t.ok("decodeOwned copies a mostly unused array", w instanceof EStr e && e.asciiArray() != slack
                && e.length() == 10);
        Object one = Utf8Text.decodeOwned(new byte[] {'x'});
        t.ok("decodeOwned of one byte is the shared unit", one == EStrs.fromUnit('x'));
    }

    /** A flat String argument made from Java text (H8 step 4: a java.lang.String is no Elm value). */
    static void javaInput() {
        t.ok("encode of a Java String", Arrays.equals(ByteText.utf8("é\uD800x"), Utf8Text.encode(EStrs.fromJava("é\uD800x"))));
        t.eq("width of a Java String", 6L, Utf8Text.width(EStrs.fromJava("é\uD800x")));
        t.eq("width of Empty", 0L, Utf8Text.width(Empty.INSTANCE));
        t.eq("encode of Empty", 0, Utf8Text.encode(Empty.INSTANCE).length);
    }

    // ---- HTML and port JSON ------------------------------------------------------------------------

    static Object list(Object... xs) {
        Object r = Empty.INSTANCE;
        for (int i = xs.length - 1; i >= 0; i--) {
            r = Rt.cons(xs[i], r);
        }
        return r;
    }

    static Object page(Object text) {
        Object div = VirtualDom.node(EStrs.fromJava("div"),
                list(VirtualDom.attribute(EStrs.fromJava("title"), text)), list(VirtualDom.text(text)));
        Object style = VirtualDom.node(EStrs.fromJava("style"), Empty.INSTANCE, list(VirtualDom.text(text)));
        return VirtualDom.node(EStrs.fromJava("body"), Empty.INSTANCE, list(div, style));
    }

    static void htmlCase(String s0, Object v, int k) {
        String s = textOf(v);
        String want = HtmlWriter.toHtml(page(EStrs.fromJava(s)));
        String got = HtmlWriter.toHtml(page(v));
        t.eq(name("html", s0, k), want, got);
        Object value = HtmlWriter.toHtmlValue(page(v));
        t.ok(name("html value", s0, k), EStrs.equal(EStrs.fromJava(want), value));
        // Native narrows: an all-ASCII page is in the byte form.
        if (ascii(want)) {
            t.ok(name("html value byte form", s0, k), EStrs.isByteForm(value));
        }
    }

    static void quoteCase(String s0, Object v, int k) {
        String s = textOf(v);
        StringBuilder want = new StringBuilder();
        PortJson.quote(s, want);
        Object e = Rt.estr(v);
        StringBuilder got = new StringBuilder();
        PortJson.quote(e == Empty.INSTANCE ? "" : EStrs.flat(e), got);
        t.eq(name("PortJson.quote", s0, k), want.toString(), got.toString());
    }
}
