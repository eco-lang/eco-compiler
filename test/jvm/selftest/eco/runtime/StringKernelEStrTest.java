package eco.runtime;

import eco.kernel.elm.String;
import eco.runtime.support.OldStringKernel;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.SplittableRandom;
import runtime.support.T;

/**
 * Sub-plan 03 (plans/jvm-phase5-03-string-kernels.md), group A: the String kernel working on
 * {@link EStr}/{@link ERope} directly. Every entry runs on every form of each input (byte form,
 * char form also for ASCII text, shared slices with an offset, ropes of random shape whose cuts may
 * fall inside a surrogate pair, a rope with a cached flat copy, a long shared slice) and on the
 * {@code java.lang.String} literal, and must give exactly (unit for unit, lone surrogates included)
 * what the kernel gave before sub-plan 03 ({@link OldStringKernel}, the old code, on the Java
 * text). Every String in a result must be Empty, an EStr or an ERope, never a zero-length one or a
 * {@code java.lang.String}. Also: the H9 kernels {@code unconsChar}, {@code unconsRest},
 * {@code charFrom}, {@code restFrom} against {@code uncons (dropLeft n s)}; O(1) sharing of
 * {@code slice}/{@code uncons} on long Strings; and the Debug printer's String output against an
 * independent port of {@code print_string}.
 *
 * <p>(This class shadows nothing: {@code String} here is the kernel class; Java text is
 * {@code java.lang.String}.)
 */
public final class StringKernelEStrTest {
    private StringKernelEStrTest() {}

    static final SplittableRandom RND = new SplittableRandom(Long.getLong("seed", 20261213L));
    static T t;
    static long checks;

    static final java.lang.String LONG = "The quick brown fox jumps over the lazy dog. ".repeat(7);

    static final java.lang.String[] TEXTS = {
        "", "a", "Z", "ab", "hello world", "  padded\t ", " 　x ", "a,b,,c,", "é", "naïve café",
        "日本語テキスト", "😀x😀", "\uD800", "\uDC00a", "x\uD83D", "a😀\uDE00b", "􏿿", "\uDE00\uD83D",
        "Line1\nLine2\r\nLine3\n", "\r\r\n\n", "123", "-45", "+7", "+", "-", "+-5", " 5", "007",
        "9223372036854775807", "-9223372036854775808", "9223372036854775808", "-9223372036854775809",
        "3.5e2", "-0.25", ".5", "5.", ".", "1e", "1e+", "1E-3", "0x1F", "1e400", "1e-400", "NaN", "Infinity",
        "-Infinity", "+Infinity", "Infinityx", "inf", "1d", "١٢٣",
        "\"quoted\" \\ back\u0001\u000b\u0000\t", "  many   words\there ", "abcabcabc", "ABC def", "ǅungla ß Σ ΐ",
        LONG, LONG + "é", "\u007f\u0080", "x".repeat(130), "é".repeat(129), "😀".repeat(70),
        "0".repeat(64), "1" + "0".repeat(64), "9".repeat(127), "9".repeat(128),
    };

    static final java.lang.String[] SEPS = {"", "a", ",", "ab", "abc", "é", "😀", "\uD800", "\uDE00", " ", LONG};

    public static void main(java.lang.String[] args) {
        t = T.start("StringKernelEStrTest");
        unary();
        binary();
        higherOrder();
        h9();
        sharing();
        printer();
        helpers();
        System.out.println("checks: " + checks);
        t.done();
    }

    // ---- forms -----------------------------------------------------------------------------------

    static boolean ascii(java.lang.String s) {
        for (int i = 0; i < s.length(); i++) {
            if (s.charAt(i) >= 0x80) {
                return false;
            }
        }
        return true;
    }

    /** {@code s} as the java.lang.String literal and in every EStr/ERope form (Empty for ""). */
    static List<Object> forms(java.lang.String s) {
        List<Object> out = new ArrayList<>();
        if (s.isEmpty()) {
            out.add(Empty.INSTANCE);
            return out;
        }
        out.add(EStrs.fromJava(s));
        out.add(new EStr(s.toCharArray(), 0, s.length()));
        java.lang.String padded = "##" + s + "~";
        if (ascii(s)) {
            byte[] b = padded.getBytes(java.nio.charset.StandardCharsets.ISO_8859_1);
            out.add(new EStr(b, 2, s.length()));
        }
        out.add(new EStr(padded.toCharArray(), 2, s.length()));
        // A shared slice of a long parent (H4: more than 128 units), when long enough.
        java.lang.String big = "é".repeat(150) + s + "x".repeat(150);
        Object slice = EStrs.sub(EStrs.fromJava(big), 150, 150 + s.length());
        out.add(slice);
        if (s.length() >= 2) {
            out.add(rope(s, 0, s.length(), 0));
            out.add(rope(s, 0, s.length(), 0));
            Object cached = rope(s, 0, s.length(), 0);
            if (cached instanceof ERope r) {
                EStrs.flat(r);
            }
            out.add(cached);
            Object deep = EStrs.fromUnit(s.charAt(0));
            for (int i = 1; i < s.length(); i++) {
                deep = EStrs.rope(deep, EStrs.fromUnit(s.charAt(i)), i + 1);
            }
            out.add(deep);
        }
        return out;
    }

    static Object leaf(java.lang.String s) {
        if (ascii(s) && RND.nextBoolean()) {
            byte[] b = s.getBytes(java.nio.charset.StandardCharsets.ISO_8859_1);
            return new EStr(b, 0, b.length);
        }
        return new EStr(s.toCharArray(), 0, s.length());
    }

    static Object rope(java.lang.String s, int from, int to, int depth) {
        int n = to - from;
        if (n == 1 || depth > 10 || (depth > 0 && RND.nextInt(4) == 0)) {
            return leaf(s.substring(from, to));
        }
        int cut = from + 1 + RND.nextInt(n - 1);
        return EStrs.rope(rope(s, from, cut, depth + 1), rope(s, cut, to, depth + 1), n);
    }

    static Object lit(java.lang.String s) {
        return EStrs.fromJava(s);
    }

    // ---- comparison ------------------------------------------------------------------------------

    interface Call {
        Object run(Object s);
    }

    /** Whether {@code v} holds no java.lang.String and no zero-length EStr/ERope anywhere. */
    static boolean wellFormed(Object v) {
        List<Object> work = new ArrayList<>();
        work.add(v);
        while (!work.isEmpty()) {
            Object x = work.remove(work.size() - 1);
            if (x instanceof java.lang.String) {
                return false;
            }
            if (x instanceof EStr e) {
                if (e.len < 1) {
                    return false;
                }
            } else if (x instanceof ERope r) {
                if (r.len < 2) {
                    return false;
                }
            } else if (x instanceof Cons c) {
                for (Object p = c; p instanceof Cons cc; p = cc.tail()) {
                    work.add(cc.head());
                }
            } else if (x instanceof Shape sh) {
                for (int i = 0; i < sh.arity(); i++) {
                    work.add(sh.get(i));
                }
            }
        }
        return true;
    }

    static java.lang.String show(Object v) {
        try {
            return Printer.toStringUntyped(v) + " units " + units(v);
        } catch (Throwable e) {
            return "<" + e + ">";
        }
    }

    /** The UTF-16 units of every String in {@code v}, in walk order (lone surrogates exact). */
    static java.lang.String units(Object v) {
        StringBuilder sb = new StringBuilder();
        List<Object> work = new ArrayList<>();
        work.add(v);
        while (!work.isEmpty()) {
            Object x = work.remove(work.size() - 1);
            if (x instanceof EStr || x instanceof ERope || x instanceof java.lang.String) {
                java.lang.String j = x instanceof java.lang.String js ? js : EStrs.toJava(x);
                for (int i = 0; i < j.length(); i++) {
                    sb.append(Integer.toHexString(j.charAt(i))).append(' ');
                }
                sb.append("| ");
            } else if (x instanceof Cons c) {
                List<Object> hs = new ArrayList<>();
                for (Object p = c; p instanceof Cons cc; p = cc.tail()) {
                    hs.add(cc.head());
                }
                for (int i = hs.size() - 1; i >= 0; i--) {
                    work.add(hs.get(i));
                }
            } else if (x instanceof Shape sh) {
                for (int i = sh.arity() - 1; i >= 0; i--) {
                    work.add(sh.get(i));
                }
            }
        }
        return sb.toString();
    }

    static java.lang.String outcome(Call c, Object in, boolean strict) {
        try {
            Object r = c.run(in);
            if (strict && !wellFormed(r)) {
                return "ill-formed " + show(r);
            }
            return show(r);
        } catch (Throwable e) {
            return "threw " + e.getClass().getName();
        }
    }

    /** Runs {@code name} on every form of {@code text} against the old kernel on the Java text. */
    static void check(java.lang.String name, java.lang.String text, Call neu, Call old) {
        // The old kernel could hand a java.lang.String literal back (reverse of one Char): only the
        // new results must be well formed.
        java.lang.String want = outcome(old, lit(text), false);
        for (Object f : forms(text)) {
            checks++;
            java.lang.String got = outcome(neu, f, true);

            if (!want.equals(got)) {
                t.eq(name + " " + esc(text) + " form " + f.getClass().getSimpleName(), want, got);
            }
        }
    }

    static java.lang.String esc(java.lang.String s) {
        StringBuilder sb = new StringBuilder("\"");
        for (int i = 0; i < Math.min(s.length(), 40); i++) {
            char ch = s.charAt(i);
            if (ch < 0x20 || ch > 0x7e) {
                sb.append(java.lang.String.format("\\u%04x", (int) ch));
            } else {
                sb.append(ch);
            }
        }
        return sb.append(s.length() > 40 ? "...\"" : "\"").toString();
    }

    // ---- unary and slicing ---------------------------------------------------------------------

    static void unary() {
        long[] idx = {Long.MIN_VALUE, -1000, -130, -5, -2, -1, 0, 1, 2, 3, 5, 64, 128, 129, 200, 1000, Long.MAX_VALUE};
        int[] chars = {'a', 0, 0x7f, 0x80, 0xe9, 0xD800, 0xDC00, 0xFFFF, 0x1F600, 0x10FFFF, 0x110000, -1};
        for (java.lang.String s : TEXTS) {
            check("length", s, x -> String.length(x), x -> OldStringKernel.length(x));
            check("uncons", s, String::uncons, OldStringKernel::uncons);
            check("reverse", s, String::reverse, OldStringKernel::reverse);
            check("toUpper", s, String::toUpper, OldStringKernel::toUpper);
            check("toLower", s, String::toLower, OldStringKernel::toLower);
            check("trim", s, String::trim, OldStringKernel::trim);
            check("trimLeft", s, String::trimLeft, OldStringKernel::trimLeft);
            check("trimRight", s, String::trimRight, OldStringKernel::trimRight);
            check("lines", s, String::lines, OldStringKernel::lines);
            check("words", s, String::words, OldStringKernel::words);
            check("toInt", s, String::toInt, OldStringKernel::toInt);
            check("toFloat", s, String::toFloat, OldStringKernel::toFloat);
            check("fromList.toList", s, x -> String.fromList(codeList(x)), x -> OldStringKernel.fromList(codeList(x)));
            for (long a : idx) {
                for (long b : new long[] {a, 1, -1, 0, 3, s.length(), s.length() - 1, Long.MAX_VALUE, -3}) {
                    check("slice " + a + " " + b, s, x -> String.slice(a, b, x), x -> OldStringKernel.slice(a, b, x));
                }
            }
            for (int c : chars) {
                check("cons " + c, s, x -> String.cons(c, x), x -> OldStringKernel.cons(c, x));
            }
        }
        for (long n : new long[] {Long.MIN_VALUE, -7, 0, 7, 123456789, Long.MAX_VALUE}) {
            checks++;
            t.eq("fromInt " + n, EStrs.toJava(OldStringKernel.fromNumber_Int(n)), EStrs.toJava(String.fromNumber_Int(n)));
        }
    }

    /** The Elm list of the Chars of {@code s} (by the old kernel's foldr, which is independent). */
    static Object codeList(Object s) {
        Object f = Closure.ofFn2((c, acc) -> Shapes.cons(c, acc));
        return OldStringKernel.foldr(f, Empty.INSTANCE, s);
    }

    // ---- binary -----------------------------------------------------------------------------------

    static void binary() {
        for (java.lang.String s : TEXTS) {
            for (java.lang.String p : SEPS) {
                for (Object pf : forms(p)) {
                    check("split " + esc(p), s, x -> String.split(pf, x), x -> OldStringKernel.split(lit(p), x));
                    check("startsWith " + esc(p), s, x -> String.startsWith(pf, x), x -> OldStringKernel.startsWith(lit(p), x));
                    check("endsWith " + esc(p), s, x -> String.endsWith(pf, x), x -> OldStringKernel.endsWith(lit(p), x));
                    check("contains " + esc(p), s, x -> String.contains(pf, x), x -> OldStringKernel.contains(lit(p), x));
                    check("indexes " + esc(p), s, x -> String.indexes(pf, x), x -> OldStringKernel.indexes(lit(p), x));
                    check("append " + esc(p), s, x -> String.append(x, pf), x -> OldStringKernel.append(x, lit(p)));
                    check("append' " + esc(p), s, x -> String.append(pf, x), x -> OldStringKernel.append(lit(p), x));
                    // join: the text's forms as the separator, and a list of the other's forms
                    check("join " + esc(p), s, x -> String.join(x, list(pf, x, pf, Empty.INSTANCE, pf)),
                            x -> OldStringKernel.join(x, list(lit(p), x, lit(p), Empty.INSTANCE, lit(p))));
                }
            }
            check("join empty list", s, x -> String.join(x, Empty.INSTANCE), x -> OldStringKernel.join(x, Empty.INSTANCE));
        }
        // A join and a split far past the copy limit (a balanced rope).
        java.lang.String part = "é" + "x".repeat(4000);
        Object[] parts = new Object[50];
        StringBuilder want = new StringBuilder();
        for (int i = 0; i < parts.length; i++) {
            parts[i] = i % 2 == 0 ? EStrs.fromJava(part) : new EStr(part.toCharArray(), 0, part.length());
            want.append(i > 0 ? ", " : "").append(part);
        }
        Object joined = String.join(EStrs.fromJava(", "), list(parts));
        checks++;
        t.eq("big join", want.toString(), EStrs.toJava(joined));
        t.ok("big join is a rope", joined instanceof ERope);
        Object pieces = String.split(EStrs.fromJava(", "), joined);
        int count = 0;
        boolean same = true;
        for (Object p = pieces; p instanceof Cons c; p = c.tail()) {
            same &= EStrs.toJava(c.head()).equals(part);
            count++;
        }
        t.ok("big split", same && count == 50);
    }

    static Object list(Object... xs) {
        Object r = Empty.INSTANCE;
        for (int i = xs.length - 1; i >= 0; i--) {
            r = Shapes.cons(xs[i], r);
        }
        return r;
    }

    // ---- higher order -------------------------------------------------------------------------------

    static void higherOrder() {
        Object up = Closure.ofFn1(c -> ElmChar.of(eco.kernel.elm.Char.toUpper(((ElmChar) c).code)));
        Object succ = Closure.ofFn1(c -> ElmChar.of(((ElmChar) c).code + 1));
        Object toAstral = Closure.ofFn1(c -> ElmChar.of(((ElmChar) c).code == 'x' ? 0x1F600 : ((ElmChar) c).code));
        Object toLone = Closure.ofFn1(c -> ElmChar.of(((ElmChar) c).code == 'a' ? 0xDC00 : ((ElmChar) c).code));
        Object toBad = Closure.ofFn1(c -> ElmChar.of(0x110000));
        Object odd = Closure.ofFn1(c -> (((ElmChar) c).code & 1) == 1 ? Boolean.TRUE : Boolean.FALSE);
        Object surr = Closure.ofFn1(c -> ((ElmChar) c).code >= 0xD800 && ((ElmChar) c).code <= 0xDFFF
                ? Boolean.TRUE : Boolean.FALSE);
        Object astral = Closure.ofFn1(c -> ((ElmChar) c).code > 0xFFFF ? Boolean.TRUE : Boolean.FALSE);
        Object every = Closure.ofFn1(c -> Boolean.TRUE);
        Object none = Closure.ofFn1(c -> Boolean.FALSE);
        Object[] maps = {up, succ, toAstral, toLone, toBad};
        Object[] preds = {odd, surr, astral, every, none};
        Object consO = Closure.ofFn2((c, acc) -> Shapes.cons(c, acc));
        Object hashJ = Closure.ofFn2((c, acc) -> Long.valueOf(((Long) acc) * 31 + ((ElmChar) c).code));
        Object sumD = Closure.ofFn2((c, acc) -> Double.valueOf(((Double) acc) * 0.5 + ((ElmChar) c).code));
        Object maxC = Closure.ofFn2((c, acc) -> ((ElmChar) c).code > ((ElmChar) acc).code ? c : acc);
        for (java.lang.String s : TEXTS) {
            for (Object m : maps) {
                check("map", s, x -> String.map(m, x), x -> OldStringKernel.map(m, x));
            }
            for (Object p : preds) {
                check("filter", s, x -> String.filter(p, x), x -> OldStringKernel.filter(p, x));
                check("any", s, x -> String.any(p, x), x -> OldStringKernel.any(p, x));
                check("all", s, x -> String.all(p, x), x -> OldStringKernel.all(p, x));
            }
            check("foldl O", s, x -> String.foldl(consO, Empty.INSTANCE, x), x -> OldStringKernel.foldl(consO, Empty.INSTANCE, x));
            check("foldr O", s, x -> String.foldr(consO, Empty.INSTANCE, x), x -> OldStringKernel.foldr(consO, Empty.INSTANCE, x));
            check("foldl J", s, x -> String.foldl(hashJ, 7L, x), x -> OldStringKernel.foldl(hashJ, 7L, x));
            check("foldr J", s, x -> String.foldr(hashJ, 7L, x), x -> OldStringKernel.foldr(hashJ, 7L, x));
            check("foldl D", s, x -> String.foldl(sumD, 0.25, x), x -> OldStringKernel.foldl(sumD, 0.25, x));
            check("foldr D", s, x -> String.foldr(sumD, 0.25, x), x -> OldStringKernel.foldr(sumD, 0.25, x));
            check("foldl C", s, x -> String.foldl(maxC, ElmChar.of(0), x), x -> OldStringKernel.foldl(maxC, ElmChar.of(0), x));
            check("foldr C", s, x -> String.foldr(maxC, ElmChar.of(0), x), x -> OldStringKernel.foldr(maxC, ElmChar.of(0), x));
            check("foldl$OJO_J", s, x -> String.foldl$OJO_J(hashJ, 3, x), x -> OldStringKernel.foldl$OJO_J(hashJ, 3, x));
            check("foldr$OJO_J", s, x -> String.foldr$OJO_J(hashJ, 3, x), x -> OldStringKernel.foldr$OJO_J(hashJ, 3, x));
            check("foldl$ODO_D", s, x -> String.foldl$ODO_D(sumD, 1.5, x), x -> OldStringKernel.foldl$ODO_D(sumD, 1.5, x));
            check("foldr$ODO_D", s, x -> String.foldr$ODO_D(sumD, 1.5, x), x -> OldStringKernel.foldr$ODO_D(sumD, 1.5, x));
            check("foldl$OCO_C", s, x -> String.foldl$OCO_C(maxC, 1, x), x -> OldStringKernel.foldl$OCO_C(maxC, 1, x));
            check("foldr$OCO_C", s, x -> String.foldr$OCO_C(maxC, 1, x), x -> OldStringKernel.foldr$OCO_C(maxC, 1, x));
        }
        // filter keeping everything of a flat String gives that String itself (StringOps.cpp:1491).
        Object flat = EStrs.fromJava("keep é all");
        t.ok("filter all kept is identity", String.filter(every, flat) == flat);
    }

    // ---- H9 kernels -----------------------------------------------------------------------------

    /** {@code String.dropLeft n s} as elm/core defines it, through the kernels. */
    static Object dropLeft(long n, Object s) {
        return n < 1 ? s : String.slice(n, String.length(s), s);
    }

    static void h9() {
        for (java.lang.String text : TEXTS) {
            List<Long> ns = new ArrayList<>(Arrays.asList(Long.MIN_VALUE, -1000L, -2L, -1L, 0L, 1L, 2L,
                    (long) text.length() - 1, (long) text.length(), text.length() + 1L, text.length() + 50L,
                    Long.MAX_VALUE));
            for (int i = 0; i < text.length(); i++) {
                ns.add((long) i); // every unit, so every cut inside a surrogate pair
            }
            for (Object s : forms(text)) {
                Object u = String.uncons(s);
                checks++;
                boolean ok = u == Empty.INSTANCE ? String.unconsChar(s) == -1 && String.unconsRest(s) == Empty.INSTANCE
                        : sameTuple(u, String.unconsChar(s), String.unconsRest(s));
                if (!ok) {
                    t.ok("unconsChar/unconsRest " + esc(text) + " " + s.getClass().getSimpleName(), false);
                }
                for (long n : ns) {
                    Object d = String.uncons(dropLeft(n, s));
                    int c = String.charFrom(n, s);
                    Object r = String.restFrom(n, s);
                    checks++;
                    boolean good = d == Empty.INSTANCE ? c == -1 && r == Empty.INSTANCE : sameTuple(d, c, r);
                    if (!good || !wellFormed(r)) {
                        t.ok("charFrom/restFrom " + n + " " + esc(text) + " " + s.getClass().getSimpleName()
                                + " char " + c + " rest " + show(r) + " want " + show(d), false);
                    }
                }
            }
        }
    }

    static boolean sameTuple(Object just, int c, Object rest) {
        Shape tuple = (Shape) ((Shape) just).get(0);
        return tuple.getChar(0) == c && EStrs.equal(Rt.estr(tuple.get(1)), rest)
                && (rest == Empty.INSTANCE) == (tuple.get(1) == Empty.INSTANCE);
    }

    // ---- sharing (H4) ---------------------------------------------------------------------------

    static void sharing() {
        java.lang.String ascii = "let x = 1 in x + y -- comment\n".repeat(7000); // ~210 KB
        java.lang.String wide = ("é" + ascii.substring(0, 1000)).repeat(200);
        for (Object src : new Object[] {EStrs.fromJava(ascii), EStrs.fromJava(wide)}) {
            EStr root = (EStr) src;
            int len = root.len;
            Object sl = String.slice(1000, len, src);
            t.ok("slice shares root " + root.isByteForm(), sl instanceof EStr e && sameArray(e, root));
            Object sl2 = String.slice(5, -5, sl);
            t.ok("slice of slice shares root", sl2 instanceof EStr e && sameArray(e, root) && e.off == root.off + 1005);
            Object u = String.uncons(sl2);
            Object rest = ((Shape) ((Shape) u).get(0)).get(1);
            t.ok("uncons rest shares", rest instanceof EStr e && sameArray(e, root));
            Object small = String.slice(len - 10, len, src);
            Object su = ((Shape) ((Shape) String.uncons(small)).get(0)).get(1);
            t.ok("uncons rest of a short String shares", su instanceof EStr e && sameArray(e, (EStr) small));
            t.ok("restFrom shares", String.restFrom(77, src) instanceof EStr e && sameArray(e, root));
            t.ok("dropLeft 0 is itself", dropLeft(0, src) == src);
            t.ok("short slice copies", String.slice(10, 20, src) instanceof EStr e && !sameArray(e, root));
        }
        // A rope: the first indexed read flattens once and caches; slices then share the flat copy.
        Object rope = String.append(EStrs.fromJava(ascii), EStrs.fromJava(ascii));
        t.ok("long append is a rope", rope instanceof ERope);
        Object a = String.restFrom(5, rope);
        Object b = String.restFrom(6, rope);
        t.ok("rope rests share one flat copy", a instanceof EStr x && b instanceof EStr y && x.a == y.a);
    }

    static boolean sameArray(EStr e, EStr root) {
        return e.a != null ? e.a == root.a : e.w == root.w;
    }

    // ---- EStrs / EStrBuilder helpers added for groups B and C ---------------------------------

    static void helpers() {
        for (java.lang.String s : TEXTS) {
            for (Object f : forms(s)) {
                Object v = Rt.estr(f);
                for (java.lang.String j : new java.lang.String[] {s, s + "x", s.isEmpty() ? "a" : s.substring(1), "",
                        s.isEmpty() ? "" : s.substring(0, s.length() - 1) + "\u0000"}) {
                    checks++;
                    if (EStrs.equalsJava(v, j) != s.equals(j)) {
                        t.ok("equalsJava " + esc(s) + " vs " + esc(j), false);
                    }
                }
            }
        }
        EStrBuilder sb = new EStrBuilder(2);
        sb.appendAscii("ab").appendLong(-9223372036854775808L).appendLong(0).appendAscii("");
        Object r = sb.build();
        t.eq("appendAscii/appendLong", "ab-92233720368547758080", EStrs.toJava(r));
        t.ok("appendAscii stays in the byte form", EStrs.isByteForm(r));
        sb.appendCodePoint(0xe9).appendAscii("xy").appendLong(42);
        t.eq("appendAscii after widening", "éxy42", EStrs.toJava(sb.build()));
    }

    // ---- printer ----------------------------------------------------------------------------------


    /** An independent port of print_string (RuntimeExports.cpp:3293-3334) on the Java text. */
    static java.lang.String quote(java.lang.String s) {
        StringBuilder sb = new StringBuilder("\"");
        for (int i = 0; i < s.length();) {
            int c = s.codePointAt(i);
            i += Character.charCount(c);
            switch (c) {
                case '\\' -> sb.append("\\\\");
                case '\n' -> sb.append("\\n");
                case '\t' -> sb.append("\\t");
                case '\r' -> sb.append("\\r");
                case 0x0B -> sb.append("\\v");
                case 0 -> sb.append("\\0");
                case '"' -> sb.append("\\\"");
                default -> sb.appendCodePoint(c >= 0xD800 && c <= 0xDFFF ? 0xFFFD : c);
            }
        }
        return sb.append('"').toString();
    }

    static void printer() {
        for (java.lang.String s : TEXTS) {
            for (Object f : forms(s)) {
                checks++;
                java.lang.String got = Printer.toStringUntyped(f);
                java.lang.String want = s.isEmpty() ? Printer.toStringUntyped(Empty.INSTANCE) : quote(s);
                if (!want.equals(got)) {
                    t.eq("print " + esc(s) + " " + f.getClass().getSimpleName(), want, got);
                }
                if (!s.isEmpty()) {
                    // A String in a structure, and Debug.toString's Elm String result.
                    java.lang.String inList = Printer.toStringUntyped(list(f, f));
                    if (!inList.equals("[" + want + "," + want + "]")) {
                        t.eq("print in list " + esc(s), "[" + want + "," + want + "]", inList);
                    }
                    Object ds = Rt.debugToStringUntyped(f);
                    if (!(ds instanceof EStr) || !EStrs.toJava(ds).equals(DebugOutput.sanitize(want))) {
                        t.eq("Debug.toString " + esc(s), want, show(ds));
                    }
                }
            }
        }
        t.ok("printer forms", true);
    }
}
