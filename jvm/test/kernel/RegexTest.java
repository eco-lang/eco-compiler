package kernel;

import eco.kernel.elm.Regex;
import eco.kernel.elm.regex.Engine;
import eco.runtime.Closure;
import eco.runtime.Cons;
import eco.runtime.Custom;
import eco.runtime.Empty;
import eco.runtime.Record;
import eco.runtime.Rt;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.List;
import kernel.support.KT;
import kernel.support.RegexCorpus;

/**
 * Self-test of the elm/regex kernel (eco.kernel.elm.Regex) and its engine (eco.kernel.elm.regex, a
 * port of the vendored SRELL 4.140). Expected values come from the native engine: the corpus
 * ({@link RegexCorpus}, recorded by RegexCorpusGen.py through RegexOracle.cpp) and the
 * {@code -- CHECK:} lines of test/elm-regex, test/eco-elm-regex, test/elm-conformance/src/Regex*
 * and test/eco-divergence/src/RegexCatchRootingTest.elm, plus the patterns the compiler itself
 * uses (compiler/src/Compiler/IR/Source/Shader.elm; andre-dietrich/parser-combinators' Combine
 * whitespace and Combine.Num, truqu/elm-base64's validity check).
 */
public final class RegexTest {
    private RegexTest() {}

    private static final KT t = KT.start("RegexTest");

    public static void main(String[] args) throws Exception {
        corpus();
        suiteChecks();
        conformanceChecks();
        compilerPatterns();
        counts();
        values();
        failures();
        deep();
        t.done();
    }

    // --- the native corpus ------------------------------------------------------------------------

    private static String unhex(String s) {
        if (s.startsWith("~")) {
            StringBuilder sb = new StringBuilder();
            for (String run : s.substring(1).split("\\.")) {
                int star = run.indexOf('*');
                String block = unhex(run.substring(star + 1));
                sb.append(block.repeat(Integer.parseInt(run.substring(0, star))));
            }
            return sb.toString();
        }
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i + 4 <= s.length(); i += 4) {
            sb.append((char) Integer.parseInt(s.substring(i, i + 4), 16));
        }
        return sb.toString();
    }

    /** The engine's result in RegexOracle.cpp's format. */
    private static String oracleLine(String flags, String pattern, String subject) {
        long id;
        try {
            id = Engine.internRegex(pattern, flags.contains("i"), flags.contains("m"));
        } catch (Engine.RegexError e) {
            return "C" + e.code;
        }
        StringBuilder sb = new StringBuilder("M");
        try {
            Engine.Iterator it = new Engine.Iterator(Engine.lookup(id), subject);
            int count = 0;
            for (; !it.done(); it.next()) {
                sb.append(' ').append(it.position()).append(':').append(it.length()).append(':');
                for (int i = 1; i <= it.groupCount(); i++) {
                    if (i > 1) {
                        sb.append(',');
                    }
                    if (it.groupStart(i) >= 0) {
                        sb.append(it.groupStart(i)).append('+').append(it.groupEnd(i) - it.groupStart(i));
                    } else {
                        sb.append('-');
                    }
                }
                if (++count > 10000) {
                    break;
                }
            }
        } catch (Engine.RegexError e) {
            sb.append(" E").append(e.code);
        }
        return sb.toString();
    }

    private static String digest(String s) throws Exception {
        byte[] d = MessageDigest.getInstance("SHA-256").digest(s.getBytes(StandardCharsets.UTF_8));
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < 16; i++) {
            sb.append(String.format("%02x", d[i] & 0xff));
        }
        return sb.toString();
    }

    private static void corpus() throws Exception {
        String[] rows = RegexCorpus.rows();
        t.ok("corpus has rows", rows.length > 1000);
        for (String row : rows) {
            String[] f = row.split("\t", -1);
            String flags = f[0].equals("-") ? "" : f[0];
            String pattern = unhex(f[1]);
            String subject = unhex(f[2]);
            String got = oracleLine(flags, pattern, subject);
            String want = f[3];
            if (want.startsWith("#")) {
                got = "#" + digest(got);
            }
            t.eq("corpus /" + pattern + "/" + flags + " on " + (subject.length() > 40
                    ? subject.substring(0, 40) + "...(" + subject.length() + ")" : subject), want, got);
        }
    }

    // --- kernel values -----------------------------------------------------------------------------

    private static Object opts(boolean ci, boolean ml) {
        return Rt.record(new Object[] {Boolean.valueOf(ci), Boolean.valueOf(ml)});
    }

    /** {@code Regex.fromString s |> Maybe.withDefault Regex.never}. */
    private static Object re(String pattern) {
        Object m = Regex.fromStringWith(opts(false, false), Rt.fromJavaString(pattern));
        return m == Empty.INSTANCE ? Regex.never() : ((Custom) m).fields[0];
    }

    private static Object s(String v) {
        return Rt.fromJavaString(v);
    }

    private static List<Object> elems(Object l) {
        List<Object> out = new ArrayList<>();
        for (Object p = l; p instanceof Cons c; p = c.tail) {
            out.add(c.head);
        }
        return out;
    }

    /** A Match record as Elm's Debug.toString shows it. */
    private static String showMatch(Object m) {
        Object[] f = ((Record) m).fields;
        StringBuilder sb = new StringBuilder("{ index = ").append(f[0]).append(", match = ")
                .append(showStr(f[2])).append(", number = ").append(f[1]).append(", submatches = [");
        boolean first = true;
        for (Object sub : elems(f[3])) {
            if (!first) {
                sb.append(',');
            }
            first = false;
            sb.append(sub == Empty.INSTANCE ? "Nothing" : "Just " + showStr(((Custom) sub).fields[0]));
        }
        return sb.append("] }").toString();
    }

    private static String showStr(Object v) {
        return "\"" + Rt.str(v) + "\"";
    }

    private static String showMatches(Object l) {
        List<String> parts = new ArrayList<>();
        for (Object m : elems(l)) {
            parts.add(showMatch(m));
        }
        return "[" + String.join(",", parts) + "]";
    }

    private static String showStrings(Object l) {
        List<String> parts = new ArrayList<>();
        for (Object v : elems(l)) {
            parts.add(showStr(v));
        }
        return "[" + String.join(",", parts) + "]";
    }

    private static Object field(Object match, int slot) {
        return ((Record) match).fields[slot];
    }

    private static Object find(Object re, String subject) {
        return Regex.findAtMost(Regex.infinity(), re, s(subject));
    }

    private static Object replace(Object re, Closure.Fn1 f, String subject) {
        return Regex.replaceAtMost(Regex.infinity(), re, Closure.ofFn1(f), s(subject));
    }

    private static Object split(Object re, String subject) {
        return Regex.splitAtMost(Regex.infinity(), re, s(subject));
    }

    // --- CHECK lines of the regex suites -------------------------------------------------------------

    private static void suiteChecks() {
        Object digits = re("[0-9]+");
        // elm-regex/RegexContainsTest.elm
        t.eq("contains_yes", Boolean.TRUE, Regex.contains(digits, s("abc123")));
        t.eq("contains_no", Boolean.FALSE, Regex.contains(digits, s("abcdef")));
        // elm-regex/RegexFindTest.elm
        t.eq("find_count", 2, elems(find(digits, "abc123def456")).size());
        // elm-regex/RegexFromStringTest.elm
        t.ok("from_string", Regex.fromStringWith(opts(false, false), s("[0-9]+")) instanceof Custom);
        t.same("invalid", Empty.INSTANCE, Regex.fromStringWith(opts(false, false), s("[invalid")));
        // elm-regex/RegexNeverTest.elm
        t.eq("never_contains", Boolean.FALSE, Regex.contains(Regex.never(), s("anything")));
        // elm-regex/RegexSplitTest.elm
        t.eq("split1", "[\"abc\",\"def\",\"ghi\"]", showStrings(split(digits, "abc123def456ghi")));
        // eco-elm-regex/RootStackRegexFindTest.elm and RootStackRegexSplitTest.elm
        StringBuilder joined = new StringBuilder();
        for (int i = 0; i < 70000; i++) {
            if (i > 0) {
                joined.append(',');
            }
            joined.append(i);
        }
        t.eq("matches", 70000, elems(find(digits, joined.toString())).size());
        t.eq("parts", 70000, elems(split(re(","), joined.toString())).size());
        // eco-divergence/RegexCatchRootingTest.elm: the budget runs out on (a+)+b; replace and split
        // return the subject, the replacer having been called for the commas first.
        Object catastrophic = re(",|(a+)+b");
        String subject = "x,".repeat(50) + "a".repeat(30);
        int[] calls = {0};
        Object replaced = Regex.replaceAtMost(-1, catastrophic, Closure.ofFn1(m -> {
            calls[0]++;
            return Rt.stringFromInt(200010000L);
        }), s(subject));
        t.eq("replace len", 130L, Rt.stringLength(replaced));
        t.eq("replace head", "x,x,x,", Rt.str(replaced).substring(0, 6));
        t.eq("replacer called per comma", 50, calls[0]);
        Object parts = split(catastrophic, subject);
        t.eq("split parts", 1, elems(parts).size());
        t.eq("split len", 130L, Rt.stringLength(elems(parts).get(0)));
    }

    private static void conformanceChecks() {
        // elm-conformance/RegexMatchRecordTest.elm
        t.eq("find", "[{ index = 0, match = \"a\", number = 1, submatches = [] }]",
                showMatches(find(re("a"), "abc")));
        List<String> matchTexts = new ArrayList<>();
        List<String> numbers = new ArrayList<>();
        List<String> indexes = new ArrayList<>();
        for (Object m : elems(find(re("a"), "bacda"))) {
            matchTexts.add(showStr(field(m, 2)));
            numbers.add(field(m, 1).toString());
            indexes.add(field(m, 0).toString());
        }
        t.eq("find match", "[\"a\",\"a\"]", "[" + String.join(",", matchTexts) + "]");
        t.eq("find number", "[1,2]", "[" + String.join(",", numbers) + "]");
        t.eq("find index", "[1,4]", "[" + String.join(",", indexes) + "]");
        t.eq("groups", "[{ index = 0, match = \"ab\", number = 1, submatches = [Just \"a\",Nothing] },"
                + "{ index = 3, match = \"c\", number = 2, submatches = [Nothing,Just \"c\"] }]",
                showMatches(find(re("(a)b|(c)"), "ab-c")));
        List<String> atMost = new ArrayList<>();
        for (Object m : elems(Regex.findAtMost(2, re("x[0-9]"), s("x1 x2 x3")))) {
            atMost.add(showStr(field(m, 2)));
        }
        t.eq("findAtMost", "[\"x1\",\"x2\"]", "[" + String.join(",", atMost) + "]");
        t.eq("replace", "b<1:a:1:0>b", Rt.str(replace(re("a"), m -> s("<" + field(m, 0) + ":" + Rt.str(field(m, 2))
                + ":" + field(m, 1) + ":" + elems(field(m, 3)).size() + ">"), "bab")));

        // elm-conformance/RegexMatchFormsTest.elm
        String text = "abc12 de3";
        t.eq("replaced 1", "[abc]12 [de]3", Rt.str(replace(re("[a-z]+"), m -> s("[" + Rt.str(field(m, 2)) + "]"), text)));
        t.eq("replaced 2", "<>12 <>3", Rt.str(replace(re("[a-z]+"), m -> s("<>"), text)));
        t.eq("wide", "(héllo) (wörld) (😀x)",
                Rt.str(replace(re("[^ ]+"), m -> s("(" + Rt.str(field(m, 2)) + ")"), "héllo wörld 😀x")));
        t.eq("wide lengths", "héllo:5 wörld:5 😀x:3", Rt.str(replace(re("[^ ]+"),
                m -> s(Rt.str(field(m, 2)) + ":" + Rt.stringLength(field(m, 2))), "héllo wörld 😀x")));
        t.eq("subs", "[{ index = 0, match = \"ab-12\", number = 1, submatches = [Just \"ab\",Just \"12\"] },"
                + "{ index = 6, match = \"cd-3\", number = 2, submatches = [Just \"cd\",Just \"3\"] }]",
                showMatches(find(re("([a-z]+)-([0-9]+)"), "ab-12 cd-3")));
        t.eq("nested", "[a:1] [bb:2] [ccc:3]", Rt.str(replace(re("[a-z]+"), m -> s("[" + Rt.str(field(m, 2)) + ":"
                + elems(find(re("."), Rt.str(field(m, 2)))).size() + "]"), "a bb ccc")));
        String bigOut = Rt.str(replace(re("[a-z]+"), m -> s("[" + Rt.str(field(m, 2)) + "]"), "xyz12 ".repeat(50000)));
        t.eq("big length", 400000, bigOut.length());
        t.ok("big head", bigOut.startsWith("[xyz]1"));

        // elm-conformance/RegexNonAsciiTest.elm
        t.eq("dot on e-acute", 1, elems(find(re("."), "é")).size());
        t.eq("dot on emoji", 2, elems(find(re("."), "😀")).size());
        t.eq("class e-acute/u-umlaut", Boolean.TRUE, Regex.contains(re("^[éü]$"), s("ü")));
        t.eq("escape u00e9", Boolean.TRUE, Regex.contains(re("\\u00e9"), s("é")));
        Object icase = ((Custom) Regex.fromStringWith(opts(true, false), s("é"))).fields[0];
        t.eq("icase e-acute", Boolean.TRUE, Regex.contains(icase, s("É")));
        t.eq("replace dots", "xx", Rt.str(replace(re("."), m -> s("x"), "é中")));
        t.eq("split cjk", "[\"é\",\"b\"]", showStrings(split(re("中"), "é中b")));

        // elm-conformance/RegexUtf16IndexTest.elm
        String emoji = "😀";
        t.eq("find indexes", "[0,3,6,9]", indexes(find(re("x"), ("x" + emoji).repeat(4))));
        t.eq("bmp indexes", "[2,4]", indexes(find(re("x"), "é中xéx")));
        t.eq("findAtMost index", "[5]", indexes(Regex.findAtMost(1, re("y"), s(emoji + emoji + "éy"))));
        t.eq("replace index", "a" + emoji + "<3>c" + emoji + emoji + "<9>", Rt.str(replace(re("[bd]"),
                m -> s("<" + field(m, 0) + ">"), "a" + emoji + "bc" + emoji + emoji + "d")));
    }

    private static String indexes(Object matches) {
        List<String> out = new ArrayList<>();
        for (Object m : elems(matches)) {
            out.add(field(m, 0).toString());
        }
        return "[" + String.join(",", out) + "]";
    }

    /** The regexes the compiler itself uses, so the JVM self-build gets native results. */
    private static void compilerPatterns() {
        // Compiler/IR/Source/Shader.elm unescape: Regex.replace on \\n|\\"|\\'|\\\\ .
        Object unescape = re("\\\\n|\\\\\"|\\\\'|\\\\\\\\");
        t.ok("shader regex compiles", unescape != Regex.never());
        Closure.Fn1 back = m -> {
            String g = Rt.str(field(m, 2));
            return s(switch (g) {
                case "\\n" -> "\n";
                case "\\\"" -> "\"";
                case "\\'" -> "'";
                case "\\\\" -> "\\";
                default -> g;
            });
        };
        t.eq("shader unescape", "a\nb\"c\\d'e\\q", Rt.str(replace(unescape, back, "a\\nb\\\"c\\\\d\\'e\\q")));
        t.eq("shader unescape none", "plain", Rt.str(replace(unescape, back, "plain")));
        // Combine.regex prefixes "^" and takes findAtMost 1 (parser-combinators 4.1.0 Combine.elm:751-760).
        t.eq("whitespace", "[{ index = 0, match = \"  \n \", number = 1, submatches = [] }]",
                showMatches(Regex.findAtMost(1, re("^\\s*"), s("  \n x  y"))));
        t.eq("whitespace empty", "[{ index = 0, match = \"\", number = 1, submatches = [] }]",
                showMatches(Regex.findAtMost(1, re("^\\s*"), s("x  y"))));
        t.eq("whitespace1 none", "[]", showMatches(Regex.findAtMost(1, re("^\\s+"), s("x  y"))));
        t.eq("int", "[{ index = 0, match = \"-120\", number = 1, submatches = [] }]",
                showMatches(Regex.findAtMost(1, re("^-?(?:0|[1-9]\\d*)"), s("-120.5x"))));
        t.eq("float", "[{ index = 0, match = \"-120.5\", number = 1, submatches = [] }]",
                showMatches(Regex.findAtMost(1, re("^-?(?:0|[1-9]\\d*)\\.\\d+"), s("-120.5x"))));
        Object base64 = re("^([A-Za-z0-9\\/+]{4})*([A-Za-z0-9\\/+]{2}[A-Za-z0-9\\/+=]{2})?$");
        t.eq("base64 valid", Boolean.TRUE, Regex.contains(base64, s("SGVsbG8gd29ybGQ=")));
        t.eq("base64 invalid", Boolean.FALSE, Regex.contains(base64, s("SGVsbG8gd29ybGQ")));
    }

    // --- counts, values, failures --------------------------------------------------------------------

    private static void counts() {
        Object x = re("x");
        Object subject = s("x1 x2 x3");
        t.eq("infinity is -1", -1L, Regex.infinity());
        t.same("findAtMost 0", Empty.INSTANCE, Regex.findAtMost(0, x, subject));
        t.eq("findAtMost -5 is unlimited", 3, elems(Regex.findAtMost(-5, x, subject)).size());
        t.eq("findAtMost 2", 2, elems(Regex.findAtMost(2, x, subject)).size());
        t.same("replaceAtMost 0 is the subject", subject, Regex.replaceAtMost(0, x, Closure.ofFn1(m -> s("y")), subject));
        t.eq("replaceAtMost 2", "y1 y2 x3", Rt.str(Regex.replaceAtMost(2, x, Closure.ofFn1(m -> s("y")), subject)));
        t.eq("replace to empty", Empty.INSTANCE, replace(re("x"), m -> Empty.INSTANCE, "xx"));
        t.eq("splitAtMost 0", "[\"x1 x2 x3\"]", showStrings(Regex.splitAtMost(0, x, subject)));
        t.same("splitAtMost 0 keeps the subject", subject, elems(Regex.splitAtMost(0, x, subject)).get(0));
        t.eq("splitAtMost 1", "[\"\",\"1 x2 x3\"]", showStrings(Regex.splitAtMost(1, x, subject)));
        t.eq("split of empty", "[\"\"]", showStrings(split(x, "")));
        t.same("split of empty is [subject]", Empty.INSTANCE, elems(split(x, "")).get(0));
        // Native empty-match iteration (srell.hpp:23559-23595), not JavaScript's.
        t.eq("split on \\b", "[\"\",\"foo\",\" \",\"bar\",\"\"]", showStrings(split(re("\\b"), "foo bar")));
        t.eq("split on empty", "[\"\",\"a\",\"b\",\"c\",\"\"]", showStrings(split(re(""), "abc")));
        t.eq("lazy star", "[0,0,1,1,2]", indexes(find(re("a*?"), "aa")));
    }

    private static void values() {
        Object a = Regex.fromStringWith(opts(false, false), s("a+"));
        Object b = Regex.fromStringWith(opts(false, false), s("a+"));
        Object c = Regex.fromStringWith(opts(true, false), s("a+"));
        Object ra = ((Custom) a).fields[0];
        t.eq("Just tag", 0, ((Custom) a).tag);
        t.eq("Regex tag", 0xFF00, ((Custom) ra).tag);
        t.eq("interned", ((Custom) ra).fields[0], ((Custom) ((Custom) b).fields[0]).fields[0]);
        t.ok("flags make another id", !((Custom) ra).fields[0].equals(((Custom) ((Custom) c).fields[0]).fields[0]));
        t.eq("options stored", "[1, 1, 0]", java.util.Arrays.toString(new Object[] {
            1, ((Custom) ((Custom) c).fields[0]).fields[1], ((Custom) ((Custom) c).fields[0]).fields[2]}));
        Object never = Regex.never();
        Object neverAgain = ((Custom) Regex.fromStringWith(opts(false, false), s("(?!)"))).fields[0];
        t.eq("never is (?!)", ((Custom) never).fields[0], ((Custom) neverAgain).fields[0]);
        t.same("empty pattern ok", Boolean.TRUE, Regex.contains(re(""), Empty.INSTANCE));
        // An empty participating capture is Just "" natively (RegexExports.cpp:228-237).
        t.eq("empty capture", "[{ index = 0, match = \"b\", number = 1, submatches = [Just \"\"] }]",
                showMatches(find(re("(a*)b"), "b")));
        t.same("empty match is Empty", Empty.INSTANCE, field(elems(find(re("x*"), "y")).get(0), 2));
        // An unknown regex value (RegexExports.cpp:205-222).
        Object bogus = Rt.custom(0xFF00, new Object[] {Long.valueOf(-7), 0L, 0L});
        t.eq("unknown contains", Boolean.FALSE, Regex.contains(bogus, s("a")));
        t.same("unknown find", Empty.INSTANCE, find(bogus, "a"));
        Object subj = s("abc");
        t.same("unknown replace", subj, Regex.replaceAtMost(-1, bogus, Closure.ofFn1(m -> s("")), subj));
        t.same("unknown split", subj, elems(Regex.splitAtMost(-1, bogus, subj)).get(0));
        // Case folding: SRELL's simple case folding (U+017F, U+212A), not JavaScript's toUpperCase.
        Object icaseK = ((Custom) Regex.fromStringWith(opts(true, false), s("k"))).fields[0];
        t.eq("icase kelvin", "[0,1,2]", indexes(find(icaseK, "kKK")));
        // Multiline.
        Object ml = ((Custom) Regex.fromStringWith(opts(false, true), s("^\\w"))).fields[0];
        t.eq("multiline", "[0,2,4]", indexes(find(ml, "a\nb\rc")));
    }

    private static void failures() {
        // The budget: contains False, find [], replace the subject, split [subject].
        Object bad = re("(a+)+b");
        String run = "a".repeat(30);
        t.eq("budget contains", Boolean.FALSE, Regex.contains(bad, s(run)));
        t.same("budget find", Empty.INSTANCE, find(bad, run));
        Object subj = s(run);
        t.same("budget replace", subj, Regex.replaceAtMost(-1, bad, Closure.ofFn1(m -> s("")), subj));
        t.same("budget split", subj, elems(Regex.splitAtMost(-1, bad, subj)).get(0));
        // findAtMost 1 still looks for the second match, and a failure there empties the result.
        Object tail = re("x|(a+)+b");
        t.same("failure after the last match used", Empty.INSTANCE, Regex.findAtMost(1, tail, s("x" + run)));
        // An exception from the replacer is not the engine's: it propagates.
        t.throwsA("replacer exception propagates", IllegalStateException.class,
                () -> Regex.replaceAtMost(-1, re("a"), Closure.ofFn1(m -> {
                    throw new IllegalStateException("boom");
                }), s("a")));
        // Patterns the native engine rejects (SRELL's u-mode grammar).
        for (String p : new String[] {"{", "]", "a{,3}", "\\-", "\\8", "(?<a>x)(?<a>y)", "\\p{Foo}", "(?=a)*", "a**"}) {
            t.same("rejects " + p, Empty.INSTANCE, Regex.fromStringWith(opts(false, false), s(p)));
        }
        // A pattern the native compiler never finishes compiling: SRELL 4.140's reorder_piece leaves
        // an uninitialised state after branch_optimisation2 (srell.hpp:20128-20183). The port drops
        // that optimisation instead, so the regex matches as written.
        Object ub = re("(?:foo|foobar)baz");
        t.eq("reorder bug pattern", "[0,7]", indexes(find(ub, "foobaz foobarbaz foo")));
    }

    /** Long subjects do not deepen the Java stack (the matcher backtracks on its own stack). */
    private static void deep() {
        String ab = "ab".repeat(200000);
        t.eq("deep alternation", 1, elems(find(re("(a|b)*c"), ab + "c")).size());
        t.eq("deep group repeat", 1, elems(find(re("(?:ab)+"), ab)).size());
        t.eq("deep lazy", 1, elems(Regex.findAtMost(1, re("(?:a|b)*?c"), s(ab + "c"))).size());
        t.eq("deep backref", 1, elems(find(re("(a)(?:\\1|b)*$"), ab)).size());
    }
}
