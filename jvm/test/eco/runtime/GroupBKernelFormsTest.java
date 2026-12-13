package eco.runtime;

import eco.kernel.eco.Hash;
import eco.kernel.elm.Json;
import eco.kernel.elm.Parser;
import eco.kernel.elm.Regex;
import eco.kernel.elm.Url;
import eco.kernel.elm.bytes.Utf8;
import eco.kernel.elm.json.JsonWriter;
import eco.runtime.support.GroupBOracle;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.SplittableRandom;
import runtime.support.T;

/**
 * Phase-5 sub-plan 03, group B (parsing and data): the kernels that now read and build Strings in
 * place (elm/parser, elm/url, the Bytes UTF-8 codec, eco/kernel's string hashes, elm/regex, elm/json)
 * give, on every String form (byte form, char form, shared slices of a larger array, ropes of
 * several shapes, a {@code java.lang.String} literal), what the kernels gave before the change
 * ({@link GroupBOracle}, the old code working on {@code java.lang.String}). Inputs cover ASCII,
 * Latin-1, BMP, astral pairs, lone surrogates, newlines, digits, and lengths around the slice-copy
 * limit (128) and the append-copy limit (1024). Also checks H4 for JSON strings: a parsed string of
 * at most 128 units does not keep the document's array alive, a longer one shares it.
 */
public final class GroupBKernelFormsTest {
    private GroupBKernelFormsTest() {}

    static final SplittableRandom RND = new SplittableRandom(Long.getLong("seed", 20261213L));
    static final T t = T.start("GroupBKernelFormsTest");
    static int checks;

    static final String LONG = "The quick brown fox jumps over the lazy dog.\n".repeat(30);

    static final String[] TEXTS = {
        "", "a", "ab", "(x)", "hello world", "Line1\nLine2\r\nLine3\n", "123abc", "0x1Fg", "777 8",
        "deadBEEF!", "99999999999999999999999", "é", "naïve café", "日本語\nテキスト", "😀x😀", "\uD800",
        "\uDC00a", "x\uD83D", "a😀\uDE00b", "\uD83D\n", "\"q\" \\ \u0001\u001f\b\f\t/", "a+b%20c%C3%A9",
        "%E2%82%AC", "%ED%A0%80", "%C0%80", "%", "%G1", "%4", "-_.!~*'()", "\u007f\u0080߿ࠀ￿",
        LONG, LONG + "é😀", "x".repeat(128), "x".repeat(129), "é".repeat(129), "y".repeat(1100) + "\nz",
    };

    public static void main(String[] args) {
        parser();
        url();
        utf8();
        hash();
        regex();
        json();
        jsonSlices();
        System.out.println("checks: " + checks);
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

    /** {@code s} in every form: the Java literal, byte/char leaves, slices of a padded array, ropes. */
    static List<Object> forms(String s) {
        List<Object> out = new ArrayList<>();
        if (s.isEmpty()) {
            out.add(Empty.INSTANCE);
            return out;
        }
        out.add(EStrs.fromJava(s));
        out.add(new EStr(s.toCharArray(), 0, s.length()));
        String padded = "#\n" + s + "~9";
        if (ascii(s)) {
            out.add(new EStr(padded.getBytes(java.nio.charset.StandardCharsets.ISO_8859_1), 2, s.length()));
        }
        out.add(new EStr(padded.toCharArray(), 2, s.length()));
        if (s.length() >= 2) {
            out.add(rope(s, 0, s.length(), 0));
            Object deep = EStrs.fromUnit(s.charAt(0));
            for (int i = 1; i < Math.min(s.length(), 300); i++) {
                deep = EStrs.rope(deep, EStrs.fromUnit(s.charAt(i)), i + 1);
            }
            if (s.length() > 300) {
                deep = EStrs.rope(deep, EStrs.fromJava(s.substring(300)), s.length());
            }
            out.add(deep);
        }
        return out;
    }

    static Object leaf(String s) {
        if (ascii(s) && RND.nextBoolean()) {
            byte[] b = s.getBytes(java.nio.charset.StandardCharsets.ISO_8859_1);
            return new EStr(b, 0, b.length);
        }
        return new EStr(s.toCharArray(), 0, s.length());
    }

    static Object rope(String s, int from, int to, int depth) {
        int n = to - from;
        if (n == 1 || depth > 10 || (depth > 0 && RND.nextInt(4) == 0)) {
            return leaf(s.substring(from, to));
        }
        int cut = from + 1 + RND.nextInt(n - 1);
        return EStrs.rope(rope(s, from, cut, depth + 1), rope(s, cut, to, depth + 1), n);
    }

    interface Call {
        Object run(Object s) throws Exception;
    }

    /** The printed outcome of {@code c}: its value (Debug's untyped printer) or what it threw. */
    static String outcome(Call c, Object in) {
        try {
            Object v = c.run(in);
            if (v instanceof byte[] b) {
                return Arrays.toString(b);
            }
            return v == null ? "null" : Printer.toStringUntyped(v);
        } catch (Throwable e) {
            return "threw " + e.getClass().getSimpleName();
        }
    }

    /** {@code now} on every form of {@code s} prints as {@code old} on the Java text. */
    static void same(String name, String s, Call old, Call now) {
        String want = outcome(old, EStrs.fromJava(s));
        List<Object> fs = forms(s);
        for (int k = 0; k < fs.size(); k++) {
            checks++;
            String got = outcome(now, fs.get(k));
            if (!want.equals(got)) {
                t.eq(name + " " + esc(s) + " form " + k, want, got);
            }
        }
    }

    static String esc(String s) {
        StringBuilder sb = new StringBuilder("\"");
        for (int i = 0; i < Math.min(s.length(), 30); i++) {
            char ch = s.charAt(i);
            if (ch < 0x20 || ch > 0x7e) {
                sb.append(String.format("\\u%04x", (int) ch));
            } else {
                sb.append(ch);
            }
        }
        return sb.append(s.length() > 30 ? "...\"" : "\"").toString();
    }

    // ---- elm/parser -------------------------------------------------------------------------------

    static Object recorder(List<Integer> seen, boolean accept) {
        return Closure.ofFn1(c -> {
            seen.add(((ElmChar) c).code);
            return accept ? Boolean.TRUE : Boolean.FALSE;
        });
    }

    static void parser() {
        for (String s : TEXTS) {
            int n = s.length();
            for (int off = -1; off <= Math.min(n + 1, 140); off++) {
                final long o = off;
                for (int code : new int[] {'a', '\n', 'x', 0xD83D, 0xDC00, 'é'}) {
                    same("isAsciiCode " + code + " " + o, s, x -> GroupBOracle.isAsciiCode(code, o, x),
                            x -> Parser.isAsciiCode(code, o, x));
                }
                for (boolean accept : new boolean[] {true, false}) {
                    same("isSubChar " + accept + " " + o, s, x -> {
                        List<Integer> seen = new ArrayList<>();
                        long r = GroupBOracle.isSubChar(recorder(seen, accept), o, x);
                        return r + " " + seen;
                    }, x -> {
                        List<Integer> seen = new ArrayList<>();
                        long r = Parser.isSubChar(recorder(seen, accept), o, x);
                        return r + " " + seen;
                    });
                }
                if (off >= 0) {
                    same("chompBase10 " + o, s, x -> GroupBOracle.chompBase10(o, x), x -> Parser.chompBase10(o, x));
                    for (long base : new long[] {2, 8, 10}) {
                        same("consumeBase " + base + " " + o, s, x -> GroupBOracle.consumeBase(base, o, x),
                                x -> Parser.consumeBase(base, o, x));
                    }
                    same("consumeBase16 " + o, s, x -> GroupBOracle.consumeBase16(o, x),
                            x -> Parser.consumeBase16(o, x));
                }
            }
            // Targets: pieces of the text itself (in every form too), and some that are not in it.
            List<String> targets = new ArrayList<>(List.of("", "a", "\n", "😀", "\uD83D", "zz", "Line2", "dog.\nThe"));
            if (n > 0) {
                targets.add(s);
                targets.add(s.substring(n / 2));
                targets.add(s.substring(0, Math.min(n, 3)));
                targets.add(s.substring(Math.min(n - 1, 1), n) + "!");
            }
            for (String tg : targets) {
                for (long off : new long[] {-1, 0, 1, 2, n / 2, n - 1, n, n + 1}) {
                    for (Object target : forms(tg)) {
                        same("isSubString " + esc(tg) + " " + off, s,
                                x -> GroupBOracle.isSubString(target, off, 3, 4, x),
                                x -> Parser.isSubString(target, off, 3, 4, x));
                        same("findSubString " + esc(tg) + " " + off, s,
                                x -> GroupBOracle.findSubString(target, off, 3, 4, x),
                                x -> Parser.findSubString(target, off, 3, 4, x));
                    }
                }
            }
        }
        // A negative offset to chompBase10 throws (it must never read before a slice's start).
        Object slice = new EStr("12345".getBytes(java.nio.charset.StandardCharsets.ISO_8859_1), 2, 3);
        t.throwsA("chompBase10 negative", IndexOutOfBoundsException.class, () -> Parser.chompBase10(-1, slice));
        t.throwsA("consumeBase16 negative", IndexOutOfBoundsException.class, () -> Parser.consumeBase16(-1, slice));
        // A rope source is flattened once: the flat copy is cached in the node.
        ERope r = EStrs.rope(EStrs.fromJava("x".repeat(600)), EStrs.fromJava("1".repeat(600)), 1200);
        Parser.chompBase10(600, r);
        EStr f1 = r.flat;
        Parser.isSubChar(Closure.ofFn1(c -> Boolean.TRUE), 3, r);
        t.ok("rope flattened once and cached", f1 != null && r.flat == f1);
    }

    // ---- elm/url ----------------------------------------------------------------------------------

    static void url() {
        for (String s : TEXTS) {
            same("percentEncode", s, GroupBOracle::percentEncode, Url::percentEncode);
            same("percentDecode", s, GroupBOracle::percentDecode, Url::percentDecode);
        }
        for (int i = 0; i < 300; i++) {
            String s = randomText(RND.nextInt(12));
            same("percentEncode random", s, GroupBOracle::percentEncode, Url::percentEncode);
            String enc = EStrs.toJava(Url.percentEncode(EStrs.fromJava(s)));
            same("percentDecode random", enc, GroupBOracle::percentDecode, Url::percentDecode);
            String bytes = randomPercent(RND.nextInt(6));
            same("percentDecode bytes", bytes, GroupBOracle::percentDecode, Url::percentDecode);
        }
        t.ok("percentEncode result is byte form", EStrs.isByteForm(Url.percentEncode(EStrs.fromJava("日本"))));
    }

    static String randomText(int n) {
        StringBuilder sb = new StringBuilder();
        int[] pool = {'a', 'Z', '0', ' ', '%', '+', '/', '\n', 'é', 0x7ff, 0x800, 0xffff, 0x1F600, 0xD800, 0xDC00};
        for (int i = 0; i < n; i++) {
            sb.appendCodePoint(pool[RND.nextInt(pool.length)]);
        }
        return sb.toString();
    }

    static String randomPercent(int n) {
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < n; i++) {
            sb.append(String.format("%%%02X", RND.nextInt(256)));
        }
        return sb.toString();
    }

    // ---- Bytes UTF-8 ------------------------------------------------------------------------------

    static void utf8() {
        for (String s : TEXTS) {
            same("width", s, x -> GroupBOracle.utf8Width(x), x -> Utf8.width(x));
            same("encodeInto", s, x -> {
                byte[] b = new byte[(int) GroupBOracle.utf8Width(x) + 3];
                int end = GroupBOracle.utf8EncodeInto(x, b, 2);
                return Arrays.toString(b) + end;
            }, x -> {
                byte[] b = new byte[(int) Utf8.width(x) + 3];
                int end = Utf8.encodeInto(x, b, 2);
                return Arrays.toString(b) + end;
            });
        }
        for (int i = 0; i < 3000; i++) {
            byte[] b = new byte[RND.nextInt(10)];
            for (int k = 0; k < b.length; k++) {
                int pick = RND.nextInt(4);
                b[k] = (byte) (pick == 0 ? RND.nextInt(0x80) : pick == 1 ? 0x80 + RND.nextInt(0x40)
                        : 0xC0 + RND.nextInt(0x40));
            }
            int from = b.length == 0 ? 0 : RND.nextInt(b.length);
            int len = b.length - from;
            checks++;
            String want = outcome(x -> GroupBOracle.utf8Decode(b, from, len), null);
            String got = outcome(x -> Utf8.decode(b, from, len), null);
            if (!want.equals(got)) {
                t.eq("decode " + Arrays.toString(b) + " " + from, want, got);
            }
        }
        byte[] valid = (LONG + "é😀").getBytes(java.nio.charset.StandardCharsets.UTF_8);
        t.eq("decode valid", LONG + "é😀", EStrs.toJava(Utf8.decode(valid, 0, valid.length)));
        t.ok("decode ASCII to byte form", EStrs.isByteForm(Utf8.decode(valid, 0, 100)));
    }

    // ---- eco/kernel Hash --------------------------------------------------------------------------

    static void hash() {
        for (String s : TEXTS) {
            for (long seed : new long[] {0, 5381, -7, 1L << 40}) {
                same("stringWithSeed " + seed, s, x -> GroupBOracle.hashStringWithSeed(seed, x),
                        x -> Hash.stringWithSeed(seed, x));
                same("string64 " + seed, s, x -> GroupBOracle.hashString64(seed, x), x -> Hash.string64(seed, x));
            }
        }
    }

    // ---- elm/regex --------------------------------------------------------------------------------

    static Object regexOf(String p, boolean ci, boolean ml) {
        Object opts = Rt.record(new Object[] {Boolean.valueOf(ci), Boolean.valueOf(ml)});
        Object m = Regex.fromStringWith(opts, EStrs.fromJava(p));
        return ((Custom) m).get(0);
    }

    static void regex() {
        Object[] res = {
            regexOf("o", false, false), regexOf("(\\w+)( )?", false, false), regexOf("^L", false, true),
            regexOf("", false, false), regexOf("[\\uD800-\\uDBFF]", false, false), regexOf("x*", false, false),
            regexOf("(a)|(é)", true, false), regexOf("\\n", false, false), regexOf(".", false, false),
        };
        Object rep = Closure.ofFn1(m -> EStrs.fromJava("<" + EStrs.toJava(((Record) m).get(2)) + ">"));
        for (String s : TEXTS) {
            for (Object re : res) {
                same("contains", s, x -> GroupBOracle.regexContains(re, x), x -> Regex.contains(re, x));
                for (long n : new long[] {-1, 0, 1, 2}) {
                    same("findAtMost " + n, s, x -> GroupBOracle.regexFindAtMost(n, re, x),
                            x -> Regex.findAtMost(n, re, x));
                    same("replaceAtMost " + n, s, x -> GroupBOracle.regexReplaceAtMost(n, re, rep, x),
                            x -> Regex.replaceAtMost(n, re, rep, x));
                    same("splitAtMost " + n, s, x -> GroupBOracle.regexSplitAtMost(n, re, x),
                            x -> Regex.splitAtMost(n, re, x));
                }
            }
        }
    }

    // ---- elm/json ---------------------------------------------------------------------------------

    static String oldQuoted(String s) {
        StringBuilder sb = new StringBuilder();
        JsonWriter.writeString(s, sb); // the Java-text writer, unchanged (Json.Auto's view writer)
        return sb.toString();
    }

    static void json() {
        Object dec = Json.decodeValue();
        Object str = Json.decodeString();
        for (String s : TEXTS) {
            // Encoding a String Value: the escaped text, the same from every form.
            same("encode string", s, x -> EStrs.fromJava(oldQuoted(s)), x -> Json.encode(0, x));
            // As an object key and a value, indented.
            same("encode object", s,
                    x -> EStrs.fromJava("{\n  " + oldQuoted(s) + ": [\n    " + oldQuoted(s) + "\n  ]\n}"),
                    x -> Json.encode(2, eco.kernel.elm.json.JsonValue.objectForm(new Object[] {x},
                            new Object[] {eco.kernel.elm.json.JsonValue.arrayForm(new Object[] {x})})));
            // Parsing the encoded document from every form gives the text back.
            String doc = "[" + oldQuoted(s) + ", {" + oldQuoted(s) + ": 1.5e3, \"k\": -0}]";
            same("decode roundtrip", doc, x -> "Ok " + EStrs.toJava(EStrs.fromJava(s)) + " 1500",
                    x -> {
                        Object v = ((Custom) Json.runOnString(dec, x)).get(0);
                        Object[] els = eco.kernel.elm.json.JsonValue.elements(v);
                        Object back = ((Custom) Json.run(str, els[0])).get(0);
                        Object obj = els[1];
                        Object[] keys = eco.kernel.elm.json.JsonValue.keys(obj);
                        return "Ok " + EStrs.toJava(back) + " "
                                + Json.encode(0, eco.kernel.elm.json.JsonValue.values(obj)[0])
                                + (EStrs.equal(Rt.estr(keys[0]), Rt.estr(EStrs.fromJava(s))) ? "" : " key!");
                    });
            // Errors carry UTF-16 positions, whatever the form.
            same("decode error", s + "}", x -> {
                Object o = Json.runOnString(dec, EStrs.fromJava(s + "}"));
                return Printer.toStringUntyped(o);
            }, x -> Printer.toStringUntyped(Json.runOnString(dec, x)));
        }
        // Field lookup compares keys by units across forms.
        Object fieldDec = Json.decodeField(EStrs.fromJava("naïve"), Json.decodeInt());
        for (Object doc : forms("{\"a\":1,\"na\\u00efve\":7,\"naïve\":8}")) {
            checks++;
            t.eq("field by units", "Ctor0 8", Printer.toStringUntyped(Json.runOnString(fieldDec, doc)));
        }
    }

    /** H4 for parsed strings: at most 128 units are copied, a longer run shares the document's array. */
    static void jsonSlices() {
        String shortS = "k".repeat(128);
        String longS = "v".repeat(129);
        String docText = "{\"" + shortS + "\":\"" + longS + "\",\"e\":\"a\\nb\"}";
        EStr doc = (EStr) EStrs.fromJava(docText);
        Object v = ((Custom) Json.runOnString(Json.decodeValue(), doc)).get(0);
        Object[] keys = eco.kernel.elm.json.JsonValue.keys(v);
        Object[] vals = eco.kernel.elm.json.JsonValue.values(v);
        EStr k0 = (EStr) keys[0];
        EStr v0 = (EStr) vals[0];
        t.ok("128-unit key copied", k0.a != doc.a);
        t.ok("129-unit value shares the document", v0.a == doc.a);
        t.eq("escaped value", "a\nb", EStrs.toJava(vals[1]));
        t.ok("escaped ASCII value in byte form", EStrs.isByteForm(vals[1]));
        t.ok("encode result in byte form", EStrs.isByteForm(Json.encode(0, v)));
    }
}
