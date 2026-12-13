package eco.runtime;

import eco.kernel.eco.Hash;
import eco.kernel.elm.Bytes;
import eco.kernel.elm.Debug;
import eco.kernel.elm.Json;
import eco.kernel.elm.Parser;
import eco.kernel.elm.Regex;
import eco.kernel.elm.Url;
import eco.kernel.elm.Utils;
import eco.kernel.elm.VirtualDom;
import eco.kernel.elm.bytes.ElmBytes;
import eco.kernel.elm.html.HtmlWriter;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.SplittableRandom;
import java.util.function.Function;
import runtime.support.T;

/**
 * Phase 5 step A (plans/jvm-phase5-02-string-flip.md, H8.2), transitional: every String consumer
 * accepts a {@code java.lang.String} and an {@link EStr}/{@link ERope} alike. Each call below runs
 * once with {@code java.lang.String} inputs (the reference) and then with the inputs in every
 * EStr/ERope form (byte form, char form also for ASCII text, shared slices with an offset, ropes of
 * random shape whose cuts may fall inside a surrogate pair), and with Java and EStr inputs mixed in
 * one call. The results must print the same (Debug.toString's untyped printer, Bytes as their
 * bytes), and a call that throws must throw the same class. Retired with Java-String acceptance
 * (H8.4).
 */
public final class StringDualTest {
    private StringDualTest() {}

    static final SplittableRandom RND = new SplittableRandom(Long.getLong("seed", 20261213L));
    static T t;
    static int calls;

    /** A kernel or runtime call over String inputs. */
    interface Call {
        Object run(Object[] s) throws Exception;
    }

    static final String LONG = "The quick brown fox jumps over the lazy dog. ".repeat(7);

    static final String[] TEXTS = {
        "", "a", "Z", "ab", "hello world", "  padded\t ", "a,b,,c,", "é", "naïve café", "日本語テキスト",
        "😀x😀", "\uD800", "\uDC00a", "x\uD83D", "a😀\uDE00b", "Line1\nLine2\r\nLine3\n",
        "123", "-45", "+7", "3.5e2", "-0.25", "0x1F", "1e400", "NaN", "a+b%20c%C3%A9", "%E0%A4%A",
        "\"quoted\" \\ back\u0001", "  many   words\there ", "abcabcabc", "ABC def", "ǅungla ß",
        LONG, LONG + "é", "\u007f\u0080", "x".repeat(130), "é".repeat(129),
    };

    /** The pair texts for binary calls (a smaller set; every ordered pair is run). */
    static final String[] PAIR = {
        "", "a", "ab", "abc", "b", "abcabcabc", "é", "日本", "😀", "\uD800", "a,", ",", LONG, "ca", "bc",
    };

    public static void main(String[] args) {
        t = T.start("StringDualTest");
        unaryCalls();
        binaryCalls();
        runtimeEntries();
        System.out.println("calls: " + calls);
        t.done();
    }

    // ---- forms ---------------------------------------------------------------------------------

    static boolean ascii(String s) {
        for (int i = 0; i < s.length(); i++) {
            if (s.charAt(i) >= 0x80) {
                return false;
            }
        }
        return true;
    }

    /** {@code s} in every EStr/ERope form (Empty alone for ""). */
    static List<Object> forms(String s) {
        List<Object> out = new ArrayList<>();
        out.add(EStrs.fromJava(s));
        if (s.isEmpty()) {
            return out;
        }
        out.add(new EStr(s.toCharArray(), 0, s.length()));
        String padded = "##" + s + "~";
        if (ascii(s)) {
            byte[] b = padded.getBytes(java.nio.charset.StandardCharsets.ISO_8859_1);
            out.add(new EStr(b, 2, s.length()));
        }
        out.add(new EStr(padded.toCharArray(), 2, s.length()));
        if (s.length() >= 2) {
            out.add(rope(s, 0, s.length(), 0));
            out.add(rope(s, 0, s.length(), 0));
            Object deep = EStrs.fromUnit(s.charAt(0));
            for (int i = 1; i < s.length(); i++) {
                deep = EStrs.rope(deep, EStrs.fromUnit(s.charAt(i)), i + 1);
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

    // ---- the comparison --------------------------------------------------------------------------

    /** The printed result of a call, or the class of what it threw. */
    static String outcome(Call c, Object[] in) {
        try {
            return norm(c.run(in));
        } catch (Throwable e) {
            return "threw " + e.getClass().getName();
        }
    }

    static String norm(Object v) {
        if (v instanceof ElmBytes || v instanceof byte[]) {
            return "bytes " + Arrays.toString(ElmBytes.toByteArray(v));
        }
        if (v == null) {
            return "null";
        }
        return Printer.toStringUntyped(v);
    }

    /**
     * Runs {@code c} on {@code texts} as Java Strings, then with all inputs in each form, then with
     * the inputs alternating Java and EStr, and compares.
     */
    static void check(String name, Call c, String... texts) {
        int n = texts.length;
        Object[] java = new Object[n];
        List<List<Object>> fs = new ArrayList<>();
        int most = 0;
        for (int i = 0; i < n; i++) {
            java[i] = EStrs.fromJava(texts[i]); // the reference: the flat form (H8 step 4: no java.lang.String)

            List<Object> f = forms(texts[i]);
            fs.add(f);
            most = Math.max(most, f.size());
        }
        String want = outcome(c, java.clone());
        for (int k = 0; k < most; k++) {
            Object[] in = new Object[n];
            Object[] mixed = new Object[n];
            for (int i = 0; i < n; i++) {
                List<Object> f = fs.get(i);
                in[i] = f.get(k % f.size());
                mixed[i] = (i + k) % 2 == 0 ? java[i] : in[i];
            }
            compare(name, texts, k, want, outcome(c, in));
            if (n > 1) {
                compare(name + " (mixed)", texts, k, want, outcome(c, mixed));
            }
        }
    }

    static void compare(String name, String[] texts, int form, String want, String got) {
        calls++;
        if (!want.equals(got)) {
            t.eq(name + " " + Arrays.toString(Arrays.stream(texts).map(StringDualTest::esc).toArray())
                    + " form " + form, want, got);
        } else {
            t.ok(name, true);
        }
    }

    static String esc(String s) {
        StringBuilder sb = new StringBuilder("\"");
        for (int i = 0; i < Math.min(s.length(), 40); i++) {
            char ch = s.charAt(i);
            if (ch < 0x20 || ch > 0x7e) {
                sb.append(String.format("\\u%04x", (int) ch));
            } else {
                sb.append(ch);
            }
        }
        return sb.append(s.length() > 40 ? "...\"" : "\"").toString();
    }

    // ---- inputs ----------------------------------------------------------------------------------

    static Object list(Object... xs) {
        Object r = Empty.INSTANCE;
        for (int i = xs.length - 1; i >= 0; i--) {
            r = Shapes.cons(xs[i], r);
        }
        return r;
    }

    static Object fn1(Function<Object, Object> f) {
        return Closure.ofFn1(f::apply);
    }

    static final Object UP = fn1(c -> ElmChar.of(eco.kernel.elm.Char.toUpper(((ElmChar) c).code)));
    static final Object NOT_VOWEL = fn1(c -> "aeioué".indexOf(((ElmChar) c).code) < 0 ? Boolean.TRUE : Boolean.FALSE);
    static final Object IS_ALPHA = fn1(c -> Character.isLetter(((ElmChar) c).code) ? Boolean.TRUE : Boolean.FALSE);
    static final Object CONS_CODE = Closure.ofFn2((c, acc) -> Shapes.cons(Long.valueOf(((ElmChar) c).code), acc));

    static Object opts(boolean ci, boolean ml) {
        return Rt.record(new Object[] {Boolean.valueOf(ci), Boolean.valueOf(ml)});
    }

    // ---- the calls -------------------------------------------------------------------------------

    static void unaryCalls() {
        for (String s : TEXTS) {
            check("String.length", in -> eco.kernel.elm.String.length(in[0]), s);
            check("String.reverse", in -> eco.kernel.elm.String.reverse(in[0]), s);
            check("String.toUpper", in -> eco.kernel.elm.String.toUpper(in[0]), s);
            check("String.toLower", in -> eco.kernel.elm.String.toLower(in[0]), s);
            check("String.trim", in -> eco.kernel.elm.String.trim(in[0]), s);
            check("String.trimLeft", in -> eco.kernel.elm.String.trimLeft(in[0]), s);
            check("String.trimRight", in -> eco.kernel.elm.String.trimRight(in[0]), s);
            check("String.toInt", in -> eco.kernel.elm.String.toInt(in[0]), s);
            check("String.toFloat", in -> eco.kernel.elm.String.toFloat(in[0]), s);
            check("String.lines", in -> eco.kernel.elm.String.lines(in[0]), s);
            check("String.words", in -> eco.kernel.elm.String.words(in[0]), s);
            check("String.uncons", in -> eco.kernel.elm.String.uncons(in[0]), s);
            check("String.cons", in -> eco.kernel.elm.String.cons(0x1F600, in[0]), s);
            check("String.slice 1 -1", in -> eco.kernel.elm.String.slice(1, -1, in[0]), s);
            check("String.slice -3 200", in -> eco.kernel.elm.String.slice(-3, 200, in[0]), s);
            check("String.map", in -> eco.kernel.elm.String.map(UP, in[0]), s);
            check("String.filter", in -> eco.kernel.elm.String.filter(NOT_VOWEL, in[0]), s);
            check("String.any", in -> eco.kernel.elm.String.any(NOT_VOWEL, in[0]), s);
            check("String.all", in -> eco.kernel.elm.String.all(IS_ALPHA, in[0]), s);
            check("String.foldl", in -> eco.kernel.elm.String.foldl(CONS_CODE, Empty.INSTANCE, in[0]), s);
            check("String.foldr", in -> eco.kernel.elm.String.foldr(CONS_CODE, Empty.INSTANCE, in[0]), s);
            check("String.foldl$OJO_J", in -> eco.kernel.elm.String.foldl$OJO_J(
                    Closure.ofFn2((c, acc) -> Long.valueOf(((Long) acc).longValue() * 31 + ((ElmChar) c).code)), 7, in[0]), s);
            check("String.join", in -> eco.kernel.elm.String.join(in[0], list(in[0], Rt.fromJavaString("x"), in[0])), s);
            check("String.split ,", in -> eco.kernel.elm.String.split(Rt.fromJavaString(","), in[0]), s);
            check("String.split \"\"", in -> eco.kernel.elm.String.split(Empty.INSTANCE, in[0]), s);
            check("String.toList via foldr", in -> eco.kernel.elm.String.foldr(
                    Closure.ofFn2((c, acc) -> Shapes.cons(c, acc)), Empty.INSTANCE, in[0]), s);
            check("Debug.toString", in -> Debug.toString(in[0]), s);
            check("Debug.toString list", in -> Debug.toString(list(in[0], in[0])), s);
            check("Debug.toString tuple", in -> Debug.toString(Shapes.tuple2(in[0], Long.valueOf(1))), s);
            check("Debug.toString Just", in -> Debug.toString(Shapes.custom(0, new Object[] {in[0]})), s);
            check("Rt.debugToStringUntyped", in -> Rt.debugToStringUntyped(Rt.record(new Object[] {in[0]})), s);
            check("Hash.string64", in -> Hash.string64(0x1234, in[0]), s);
            check("ValueHash.hash", in -> eco.kernel.eco.ValueHash.hash(in[0]), s);
            check("ValueHash.hash nested", in -> eco.kernel.eco.ValueHash.hash(
                    Shapes.tuple2(list(in[0]), Shapes.custom(1, new Object[] {in[0]}))), s);

            check("Hash.stringWithSeed", in -> Hash.stringWithSeed(-99, in[0]), s);
            check("Url.percentEncode", in -> Url.percentEncode(in[0]), s);
            check("Url.percentDecode", in -> Url.percentDecode(in[0]), s);
            check("Bytes.getStringWidth", in -> Bytes.getStringWidth(in[0]), s);
            check("Bytes.encode string", in -> Bytes.encode(Bytes.write_string(in[0])), s);
            check("Json.encode", in -> Json.encode(0, Json.wrap(in[0])), s);
            check("Json.encode list", in -> Json.encode(2, Json.wrap(Json.addEntry(
                    fn1(x -> Json.wrap(x)), in[0], Json.emptyArray(Empty.INSTANCE)))), s);
            check("Json.run decodeString", in -> Json.run(Json.decodeString(), Json.wrap(in[0])), s);
            check("Json.runOnString", in -> Json.runOnString(Json.decodeValue(), in[0]), s);
            check("Json.runOnString quoted", in -> Json.runOnString(Json.decodeString(),
                    Json.encode(0, Json.wrap(in[0]))), s);
            check("Json object field", in -> Json.run(Json.decodeField(in[0], Json.decodeString()),
                    Json.wrap(Json.addField(in[0], Json.wrap(in[0]), Json.emptyObject(Empty.INSTANCE)))), s);
            check("Json.encode object", in -> Json.encode(0, Json.wrap(Json.addField(in[0], Json.wrap(in[0]),
                    Json.addField(Rt.fromJavaString("k"), Json.wrap(Long.valueOf(1)), Json.emptyObject(Empty.INSTANCE))))), s);
            check("Regex.fromString", in -> Regex.fromStringWith(opts(false, false), in[0]) == Empty.INSTANCE, s);
            check("Regex.findAtMost", in -> Regex.findAtMost(Regex.infinity(),
                    Regex.fromStringWith(opts(false, false), Rt.fromJavaString("[a-zé]+|\\d")), in[0]), s);
            check("Regex.replaceAtMost", in -> Regex.replaceAtMost(Regex.infinity(),
                    Regex.fromStringWith(opts(true, false), Rt.fromJavaString("[aeiou]")),
                    fn1(m -> in[0]), in[0]), s);
            check("Regex.splitAtMost", in -> Regex.splitAtMost(3,
                    Regex.fromStringWith(opts(false, true), Rt.fromJavaString("\\s+")), in[0]), s);
            check("Parser.isSubChar", in -> Parser.isSubChar(IS_ALPHA, 0, in[0]), s);
            check("Parser.isSubChar 1", in -> Parser.isSubChar(NOT_VOWEL, 1, in[0]), s);
            check("Parser.isAsciiCode", in -> Parser.isAsciiCode('a', 0, in[0]), s);
            check("Parser.chompBase10", in -> Parser.chompBase10(0, in[0]), s);
            check("Parser.consumeBase", in -> Parser.consumeBase(10, 0, in[0]), s);
            check("Parser.consumeBase16", in -> Parser.consumeBase16(2, in[0]), s);
            check("VirtualDom/HtmlWriter", in -> HtmlWriter.toHtml(VirtualDom.node(Rt.fromJavaString("div"),
                    list(VirtualDom.attribute(Rt.fromJavaString("title"), in[0]),
                            VirtualDom.style(Rt.fromJavaString("color"), in[0])),
                    list(VirtualDom.text(in[0])))), s);
        }
    }

    static void binaryCalls() {
        for (String a : PAIR) {
            for (String b : PAIR) {
                check("Rt.stringEq", in -> Rt.stringEq(in[0], in[1]), a, b);
                check("Rt.stringCmp3", in -> Long.signum(Rt.stringCmp3(in[0], in[1])), a, b);
                check("Rt.stringCmpOrder", in -> Rt.stringCmpOrder(in[0], in[1]), a, b);
                check("Rt.stringAppend", in -> Rt.stringAppend(in[0], in[1]), a, b);
                check("Utils.append", in -> Utils.append(in[0], in[1]), a, b);
                check("String.append", in -> eco.kernel.elm.String.append(in[0], in[1]), a, b);
                check("String.startsWith", in -> eco.kernel.elm.String.startsWith(in[0], in[1]), a, b);
                check("String.endsWith", in -> eco.kernel.elm.String.endsWith(in[0], in[1]), a, b);
                check("String.contains", in -> eco.kernel.elm.String.contains(in[0], in[1]), a, b);
                check("String.indexes", in -> eco.kernel.elm.String.indexes(in[0], in[1]), a, b);
                check("String.split", in -> eco.kernel.elm.String.split(in[0], in[1]), a, b);
                check("String.join", in -> eco.kernel.elm.String.join(in[0], list(in[1], in[1], in[0])), a, b);
                check("Parser.isSubString", in -> Parser.isSubString(in[0], 0, 1, 1, in[1]), a, b);
                check("Parser.findSubString", in -> Parser.findSubString(in[0], 0, 1, 1, in[1]), a, b);
                check("Regex.contains", in -> Regex.contains(Regex.fromStringWith(opts(false, false), in[0]), in[1]),
                        a, b);
                check("Debug.toString pair", in -> Debug.toString(Shapes.tuple2(in[0], in[1])), a, b);
                check("Json.encode pair", in -> Json.encode(0, Json.wrap(Json.addEntry(fn1(x -> x), in[1],
                        Json.addEntry(fn1(x -> x), in[0], Json.emptyArray(Empty.INSTANCE))))), a, b);
                check("Json.decodeField", in -> Json.run(Json.decodeField(in[0], Json.decodeString()),
                        Json.wrap(Json.addField(in[1], Json.wrap(in[0]), Json.emptyObject(Empty.INSTANCE)))), a, b);
                check("Json value equality", in -> JsonEq.eq(in[0], in[1]), a, b);
                check("Utils.equal", in -> Utils.equal(in[0], in[1]), a, b);
                check("Utils.compare", in -> Utils.compare(in[0], in[1]), a, b);
                check("Rt.valueEq", in -> Rt.valueEq(in[0], in[1]), a, b);
                check("Rt.cmp3", in -> Integer.signum(Rt.cmp3(in[0], in[1])), a, b);
                check("Utils.equal nested", in -> Utils.equal(
                        list(Shapes.tuple2(in[0], Shapes.custom(0, new Object[] {in[1]}))),
                        list(Shapes.tuple2(in[1], Shapes.custom(0, new Object[] {in[0]})))), a, b);
                check("Utils.compare nested", in -> Utils.compare(list(in[0], in[1]), list(in[1], in[0])), a, b);

            }
        }
    }

    /** Two Json String Values compared as JSON (eco.kernel.elm.json.JsonValue.equal through Json.wrap). */
    static final class JsonEq {
        static Object eq(Object a, Object b) {
            return eco.kernel.elm.json.JsonValue.equal(Json.wrap(a), Json.wrap(b));
        }
    }

    static void runtimeEntries() {
        for (String s : TEXTS) {
            check("Rt.str", in -> Rt.fromJavaString(Rt.str(in[0])), s);
            check("Rt.isStr", in -> Rt.isStr(in[0]), s);
            check("Rt.stringLength", in -> Rt.stringLength(in[0]), s);
            check("Rt.debugToString untyped", in -> Rt.debugToStringUntyped(list(in[0])), s);
            check("Printer.toStringUntyped", in -> Rt.fromJavaString(Printer.toStringUntyped(
                    Shapes.custom(3, new Object[] {in[0], list(in[0])}))), s);
            check("Printer.dbgText label", in -> Rt.fromJavaString(Printer.dbgText(new Object[] {in[0], in[0]},
                    new long[] {-1, -1})), s);
        }
    }
}
