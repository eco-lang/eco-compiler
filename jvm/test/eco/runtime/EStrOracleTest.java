package eco.runtime;

import java.io.ByteArrayOutputStream;
import java.util.ArrayList;
import java.util.List;
import java.util.SplittableRandom;
import java.util.zip.CRC32C;
import runtime.support.T;

/**
 * The String library (plans/jvm-phase5-01-string-library.md) against {@code java.lang.String} as
 * the oracle: every operation of {@link EStrs}, {@link EStr} and {@link EStrBuilder}, on random
 * texts (ASCII, Latin-1, BMP, lone surrogates of both kinds, astral pairs) in every form: byte,
 * char (also for ASCII text), shared slices of each, short copies, and random rope trees mixing
 * widths whose leaf cuts fall inside surrogate pairs. Then the H4 thresholds (sharing vs copying,
 * observed through the package-private fields) and the H2 rule that no value has length 0.
 * In package {@code eco.runtime} to build ropes of any shape and read the forms.
 */
public final class EStrOracleTest {
    private EStrOracleTest() {}

    static final long SEED = Long.getLong("seed", 20261213L);
    static SplittableRandom rnd = new SplittableRandom(SEED);
    static T t;

    public static void main(String[] args) {
        t = T.start("EStrOracleTest");
        System.out.println("seed " + SEED);
        for (int iter = 0; iter < 600; iter++) {
            String a = randomText(iter % 7 == 0 ? 300 : 40);
            String b = rnd.nextInt(4) == 0 ? a : randomText(40);
            List<Object> fa = forms(a);
            List<Object> fb = forms(b);
            for (Object v : fa) {
                unary(a, v);
            }
            for (int k = 0; k < 6; k++) {
                Object x = fa.get(rnd.nextInt(fa.size()));
                Object y = fb.get(rnd.nextInt(fb.size()));
                binary(a, x, b, y);
                binary(a, x, a, fa.get(rnd.nextInt(fa.size())));
            }
        }
        builders();
        utf8Decoding();
        thresholds();
        noEmptyObjects();
        search();
        hashComposition();
        mixedLong();
        t.done();
    }

    // ---- text generation --------------------------------------------------------------------

    static final String[] ATOMS = {"a", "Z", "0", " ", "\n", "\u0000", "\u007f", "\u0080", "é", "λ",
        "中", "￿", "😀", "\ud800", "\udc00", "\udbff", "\udfff", "\ud83d", "\ude00", "?", "\\"};

    static String randomText(int max) {
        int n = rnd.nextInt(max + 1);
        StringBuilder sb = new StringBuilder();
        int mode = rnd.nextInt(3); // 0: ASCII only, 1: mostly ASCII, 2: anything
        while (sb.length() < n) {
            if (mode == 0 || (mode == 1 && rnd.nextInt(8) != 0)) {
                sb.append((char) rnd.nextInt(0x80));
            } else {
                sb.append(ATOMS[rnd.nextInt(ATOMS.length)]);
            }
        }
        return sb.toString();
    }

    static boolean asciiText(String s) {
        for (int i = 0; i < s.length(); i++) {
            if (s.charAt(i) >= 0x80) {
                return false;
            }
        }
        return true;
    }

    /** The same text in every form this test can make. */
    static List<Object> forms(String s) {
        List<Object> out = new ArrayList<>();
        out.add(EStrs.fromJava(s));
        if (s.isEmpty()) {
            return out;
        }
        out.add(new EStr(s.toCharArray(), 0, s.length())); // char form, even for ASCII text
        // Shared slices: of a padded byte or char array (restFrom always shares).
        String pre = "#".repeat(1 + rnd.nextInt(5));
        String post = "~".repeat(rnd.nextInt(5));
        String padded = pre + s + post;
        Object big = new EStr(padded.toCharArray(), 0, padded.length());
        out.add(EStrs.sub(EStrs.restFrom(pre.length() - 1, big), 0, s.length()));
        if (asciiText(s)) {
            byte[] bb = padded.getBytes(java.nio.charset.StandardCharsets.ISO_8859_1);
            Object bigB = new EStr(bb, 0, bb.length);
            out.add(EStrs.sub(EStrs.restFrom(pre.length() - 1, bigB), 0, s.length()));
            out.add(new EStr(bb, pre.length(), s.length())); // a view straight over the array
        } else {
            out.add(new EStr(padded.toCharArray(), pre.length(), s.length()));
        }
        // Ropes of random shape over random cuts, leaves in random forms.
        if (s.length() >= 2) {
            out.add(randomRope(s, 0, s.length(), 0));
            out.add(randomRope(s, 0, s.length(), 0));
            Object r = randomRope(s, 0, s.length(), 0);
            if (r instanceof ERope rr) {
                EStrs.flat(rr); // a rope with its flat copy cached
            }
            out.add(r);
        }
        return out;
    }

    static Object leafForm(String s) {
        if (asciiText(s) && rnd.nextBoolean()) {
            byte[] b = s.getBytes(java.nio.charset.StandardCharsets.ISO_8859_1);
            return new EStr(b, 0, b.length);
        }
        String pad = "!" + s;
        return new EStr(pad.toCharArray(), 1, s.length());
    }

    static Object randomRope(String s, int from, int to, int depth) {
        int n = to - from;
        if (n == 1 || depth > 12 || (depth > 0 && rnd.nextInt(4) == 0)) {
            return leafForm(s.substring(from, to));
        }
        int cut = from + 1 + rnd.nextInt(n - 1);
        Object l = randomRope(s, from, cut, depth + 1);
        Object r = randomRope(s, cut, to, depth + 1);
        return EStrs.rope(l, r, n);
    }

    // ---- oracle helpers ---------------------------------------------------------------------

    static String jsSlice(String s, long a, long b) {
        long len = s.length();
        if (a < 0) {
            a = Math.max(0, len + a);
        }
        if (b < 0) {
            b = Math.max(0, len + b);
        }
        a = Math.min(a, len);
        b = Math.min(b, len);
        return a >= b ? "" : s.substring((int) a, (int) b);
    }

    static String dropLeft(long n, String s) {
        return n < 1 ? s : jsSlice(s, n, s.length());
    }

    static int crcOracle(String s) {
        CRC32C c = new CRC32C();
        byte[] b = new byte[2 * s.length()];
        for (int i = 0; i < s.length(); i++) {
            b[2 * i] = (byte) s.charAt(i);
            b[2 * i + 1] = (byte) (s.charAt(i) >>> 8);
        }
        c.update(b, 0, b.length);
        return ~(int) c.getValue();
    }

    static byte[] wtf8(String s) {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        for (int i = 0; i < s.length();) {
            int cp = Character.codePointAt(s, i);
            i += Character.charCount(cp);
            if (cp < 0x80) {
                o.write(cp);
            } else if (cp < 0x800) {
                o.write(0xC0 | (cp >> 6));
                o.write(0x80 | (cp & 0x3F));
            } else if (cp < 0x10000) {
                o.write(0xE0 | (cp >> 12));
                o.write(0x80 | ((cp >> 6) & 0x3F));
                o.write(0x80 | (cp & 0x3F));
            } else {
                o.write(0xF0 | (cp >> 18));
                o.write(0x80 | ((cp >> 12) & 0x3F));
                o.write(0x80 | ((cp >> 6) & 0x3F));
                o.write(0x80 | (cp & 0x3F));
            }
        }
        return o.toByteArray();
    }

    static boolean hasLoneSurrogate(String s) {
        for (int i = 0; i < s.length();) {
            int cp = Character.codePointAt(s, i);
            if (cp >= 0xD800 && cp <= 0xDFFF) {
                return true;
            }
            i += Character.charCount(cp);
        }
        return false;
    }

    static String j(Object v) {
        return EStrs.toJava(v);
    }

    static int sign(int x) {
        return Integer.signum(x);
    }

    /** Checks H2 and the byte-form rule on a result: Empty, or a non-empty EStr/ERope. */
    static void valid(String what, Object v) {
        if (v == Empty.INSTANCE) {
            return;
        }
        if (v instanceof EStr e) {
            boolean ok = e.len >= 1 && (e.a == null) != (e.w == null);
            if (ok && e.a != null) {
                for (int i = 0; i < e.len; i++) {
                    ok &= e.a[e.off + i] >= 0;
                }
            }
            t.ok(what + ": valid EStr", ok);
        } else if (v instanceof ERope r) {
            t.ok(what + ": valid ERope", r.len >= 2 && r.len == EStrs.length(r.left) + EStrs.length(r.right)
                    && r.left != Empty.INSTANCE && r.right != Empty.INSTANCE);
        } else {
            t.ok(what + ": a String value, got " + v.getClass(), false);
        }
    }

    // ---- unary operations -------------------------------------------------------------------

    static void unary(String s, Object v) {
        String tag = "[" + describe(v) + " " + T_show(s) + "]";
        int n = s.length();
        valid(tag, v);
        t.eq(tag + " length", n, EStrs.length(v));
        t.eq(tag + " toJava", s, j(v));
        t.eq(tag + " isEmpty", n == 0, EStrs.isEmpty(v));
        t.eq(tag + " isAscii", asciiText(s), EStrs.isAscii(v));
        boolean units = true;
        boolean cps = true;
        for (int i = 0; i < n; i++) {
            units &= EStrs.unitAt(v, i) == s.charAt(i);
            cps &= EStrs.codePointAt(v, i) == Character.codePointAt(s, i);
            cps &= EStrs.codePointBefore(v, i + 1) == Character.codePointBefore(s, i + 1);
        }
        t.ok(tag + " unitAt", units);
        t.ok(tag + " codePointAt/Before", cps);
        // uncons
        int c0 = EStrs.unconsChar(v);
        t.eq(tag + " unconsChar", n == 0 ? -1 : s.codePointAt(0), c0);
        Object rest = EStrs.unconsRest(v);
        valid(tag + " unconsRest", rest);
        t.eq(tag + " unconsRest", n == 0 ? "" : s.substring(Character.charCount(s.codePointAt(0))), j(rest));
        // charFrom / restFrom: dropLeft semantics
        for (int k = 0; k < 6; k++) {
            long d = k == 0 ? n : k == 1 ? n - 1 : rnd.nextInt(n + 7) - 3;
            if (k == 2) {
                d = Long.MIN_VALUE + rnd.nextInt(3);
            } else if (k == 3) {
                d = Long.MAX_VALUE - rnd.nextInt(3);
            }
            String dl = dropLeft(d, s);
            t.eq(tag + " charFrom " + d, dl.isEmpty() ? -1 : dl.codePointAt(0), EStrs.charFrom(d, v));
            Object rf = EStrs.restFrom(d, v);
            valid(tag + " restFrom", rf);
            t.eq(tag + " restFrom " + d, dl.isEmpty() ? "" : dl.substring(Character.charCount(dl.codePointAt(0))), j(rf));
        }
        // slices
        for (int k = 0; k < 6; k++) {
            long a = rnd.nextInt(n + 9) - 4;
            long b = rnd.nextInt(n + 9) - 4;
            if (k == 0) {
                a = 0;
                b = n;
            }
            Object sl = EStrs.slice(a, b, v);
            valid(tag + " slice", sl);
            t.eq(tag + " slice " + a + " " + b, jsSlice(s, a, b), j(sl));
            if (k == 0 && n > 0) {
                t.ok(tag + " whole slice is itself", sl == v);
            }
        }
        // hashes
        int raw = crcOracle(s);
        t.eq(tag + " hashRaw", raw, EStrs.hashRaw(v));
        t.eq(tag + " hashRaw again (cached)", raw, EStrs.hashRaw(v));
        t.eq(tag + " hash", EStrs.finishRaw(raw, n), EStrs.hash(v));
        t.eq(tag + " crcUpdate", raw, EStrs.crcUpdate(EStrs.RAW_EMPTY, v));
        long fnv = 0xcbf29ce484222325L ^ 7;
        for (int i = 0; i < n; i++) {
            fnv = (fnv ^ s.charAt(i)) * 1099511628211L;
        }
        t.eq(tag + " fnv1a64", fnv, EStrs.fnv1a64(0xcbf29ce484222325L ^ 7, v));
        // UTF-8
        byte[] u8 = wtf8(s);
        t.eq(tag + " utf8Length", (long) u8.length, EStrs.utf8Length(v));
        t.ok(tag + " toUtf8", java.util.Arrays.equals(u8, EStrs.toUtf8(v)));
        byte[] dst = new byte[u8.length + 3];
        t.eq(tag + " writeUtf8 end", u8.length + 2, EStrs.writeUtf8(v, dst, 2));
        t.ok(tag + " writeUtf8 bytes", java.util.Arrays.equals(u8, 0, u8.length, dst, 2, 2 + u8.length));
        Object back = EStrs.fromUtf8(u8, 0, u8.length);
        valid(tag + " fromUtf8", back);
        t.eq(tag + " fromUtf8 round trip", s, j(back));
        Object strict = EStrs.fromUtf8Strict(u8, 0, u8.length);
        if (hasLoneSurrogate(s)) {
            t.ok(tag + " fromUtf8Strict rejects WTF-8", strict == null);
        } else {
            t.eq(tag + " fromUtf8Strict", s, strict == null ? null : j(strict));
        }
        // flat / CharSequence / Java equality
        if (n > 0) {
            EStr f = EStrs.flat(v);
            t.eq(tag + " flat", s, f.toString());
            t.eq(tag + " CharSequence", s, new StringBuilder().append((CharSequence) f).toString());
            t.ok(tag + " equals(fromJava)", f.equals(EStrs.fromJava(s)) && v.equals(EStrs.fromJava(s))
                    && EStrs.fromJava(s).equals(v));
            t.eq(tag + " hashCode", EStrs.fromJava(s).hashCode(), v.hashCode());
            int a = rnd.nextInt(n + 1);
            int b = a + rnd.nextInt(n - a + 1);
            t.eq(tag + " subSequence", s.substring(a, b), f.subSequence(a, b).toString());
            char[] cu = new char[n + 2];
            int a2 = rnd.nextInt(n + 1);
            EStrs.copyUnits(v, a2, n, cu, 1);
            t.eq(tag + " copyUnits", s.substring(a2), new String(cu, 1, n - a2));
            int bf = 0;
            for (int i = n; i > 0; i -= Character.charCount(EStrs.codePointBefore(v, i))) {
                bf++;
            }
            t.eq(tag + " backward walk count", s.codePointCount(0, n), bf);
        } else {
            t.ok(tag + " flat(Empty) is null", EStrs.flat(v) == null);
        }
    }

    static String T_show(String s) {
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < Math.min(s.length(), 24); i++) {
            char c = s.charAt(i);
            sb.append(c >= 0x20 && c < 0x7f ? String.valueOf(c) : String.format("\\u%04x", (int) c));
        }
        return sb + (s.length() > 24 ? "..." : "") + "/" + s.length();
    }

    static String describe(Object v) {
        if (v instanceof EStr e) {
            return e.a != null ? "byte" : "char";
        }
        return v instanceof ERope r ? "rope" + r.height() : "empty";
    }

    // ---- binary operations ------------------------------------------------------------------

    static void binary(String a, Object x, String b, Object y) {
        String tag = "[" + describe(x) + "/" + describe(y) + " " + T_show(a) + " " + T_show(b) + "]";
        t.eq(tag + " equal", a.equals(b), EStrs.equal(x, y));
        t.eq(tag + " equal sym", a.equals(b), EStrs.equal(y, x));
        t.eq(tag + " compare", sign(a.compareTo(b)), sign(EStrs.compare(x, y)));
        t.eq(tag + " compare sym", sign(b.compareTo(a)), sign(EStrs.compare(y, x)));
        if (a.equals(b)) {
            t.eq(tag + " hash across forms", EStrs.hash(x), EStrs.hash(y));
        }
        Object ap = EStrs.append(x, y);
        valid(tag + " append", ap);
        cacheOk(tag + " append", ap, a + b);
        t.eq(tag + " append", a + b, j(ap));
        t.eq(tag + " startsWith", a.startsWith(b), EStrs.startsWith(x, y));
        t.eq(tag + " endsWith", a.endsWith(b), EStrs.endsWith(x, y));
        int from = rnd.nextInt(a.length() + 3) - 1;
        t.eq(tag + " indexOf", a.indexOf(b, Math.max(from, 0)), EStrs.indexOf(x, y, from));
        // a needle that occurs: a substring of a, in a random form
        if (!a.isEmpty()) {
            int p = rnd.nextInt(a.length());
            int q = p + rnd.nextInt(Math.min(a.length() - p, 12) + 1);
            String nd = a.substring(p, q);
            List<Object> nf = forms(nd);
            Object ndv = nf.get(rnd.nextInt(nf.size()));
            t.eq(tag + " indexOf sub", a.indexOf(nd), EStrs.indexOf(x, ndv, 0));
            t.eq(tag + " regionMatches", true, EStrs.regionMatches(x, p, ndv));
            t.eq(tag + " startsWith sub", a.startsWith(nd), EStrs.startsWith(x, ndv));
            t.eq(tag + " endsWith sub", a.endsWith(nd), EStrs.endsWith(x, ndv));
        }
        // concat / join of a small list
        Object sep = rnd.nextBoolean() ? Empty.INSTANCE : EStrs.fromJava(rnd.nextBoolean() ? ", " : "λ");
        Object list = Shapes.cons(x, Shapes.cons(y, Shapes.cons(Empty.INSTANCE, Shapes.cons(x, Empty.INSTANCE))));
        Object jn = EStrs.join(sep, list);
        valid(tag + " join", jn);
        cacheOk(tag + " join", jn, String.join(j(sep), a, b, "", a));
        t.eq(tag + " join", String.join(j(sep), a, b, "", a), j(jn));
        Object cc = EStrs.concat(list);
        valid(tag + " concat", cc);
        cacheOk(tag + " concat", cc, a + b + a);
        t.eq(tag + " concat", a + b + a, j(cc));
        Object ja = EStrs.joinArray(sep, new Object[] {y, x, y}, 0, 3);
        t.eq(tag + " joinArray", String.join(j(sep), b, a, b), j(ja));
    }

    /**
     * A cached raw hash (0 = none) must be the CRC32C state of the units (native checkStringHashSlot,
     * HEAP_088(e)), in a flat String and in every node of a rope (each against its own text).
     */
    static void cacheOk(String what, Object v, String text) {
        if (v instanceof EStr e) {
            if (e.hash != 0) {
                t.eq(what + ": cached hash", crcOracle(text), e.hash);
            }
        } else if (v instanceof ERope r) {
            java.util.ArrayDeque<Object[]> st = new java.util.ArrayDeque<>();
            st.push(new Object[] {r, text});
            int nodes = 0;
            while (!st.isEmpty() && nodes++ < 2000) {
                Object[] top = st.pop();
                Object x = top[0];
                String tx = (String) top[1];
                int h = x instanceof EStr e ? e.hash : ((ERope) x).hash;
                if (h != 0) {
                    t.eq(what + ": cached hash of a node", crcOracle(tx), h);
                }
                if (x instanceof ERope n) {
                    int ll = EStrs.length(n.left);
                    st.push(new Object[] {n.left, tx.substring(0, ll)});
                    st.push(new Object[] {n.right, tx.substring(ll)});
                    if (n.flat != null && n.flat.hash != 0) {
                        t.eq(what + ": cached hash of a flat copy", crcOracle(tx), n.flat.hash);
                    }
                }
            }
        }
    }

    // ---- search -----------------------------------------------------------------------------

    /** A haystack of {@code n} units over a small alphabet (so needles recur), sometimes non-ASCII. */
    static String searchText(int n, String alphabet) {
        StringBuilder sb = new StringBuilder();
        while (sb.length() < n) {
            if (rnd.nextInt(40) == 0) {
                sb.append(ATOMS[rnd.nextInt(ATOMS.length)]);
            } else {
                sb.append(alphabet.charAt(rnd.nextInt(alphabet.length())));
            }
        }
        return sb.toString();
    }

    /** Rope forms whose leaf cuts fall every {@code leaf} units, so matches straddle leaves. */
    static Object chunkRope(String s, int leaf) {
        Object acc = Empty.INSTANCE;
        for (int i = 0; i < s.length(); i += leaf) {
            Object part = leafForm(s.substring(i, Math.min(s.length(), i + leaf)));
            acc = acc == Empty.INSTANCE ? part : EStrs.rope(acc, part, EStrs.length(acc) + EStrs.length(part));
        }
        return acc;
    }

    static void searchOne(String what, String a, Object x, String nd, Object y, int from) {
        int want = nd.isEmpty() ? Math.min(Math.max(from, 0), a.length()) : a.indexOf(nd, Math.max(from, 0));
        int got = EStrs.indexOf(x, y, from);
        if (want != got) {
            t.eq(what + " [" + describe(x) + "/" + describe(y) + " from " + from + " " + T_show(nd) + " in " + T_show(a) + "]",
                    want, got);
        } else {
            t.ok(what, true);
        }
    }

    /**
     * indexOf (and so contains/indexes/split) across haystack and needle forms: haystacks below and
     * well above the block filter's size, every match found by repeated search from after the last
     * (as String.indexes does) and from random offsets, needles that occur, that occur only
     * straddling rope leaves, that start with a frequent unit (the filter's switch to the last unit),
     * one unit, Empty, longer than the haystack, non-ASCII in an ASCII haystack, and lone surrogates.
     */
    static void search() {
        String[] alphabets = {"ab", "abcdefgh", "a|<>/.o", "x\u00e9\ud800\udc00y", "ab\ud83d\ude00"};
        for (int iter = 0; iter < 160; iter++) {
            String alpha = alphabets[iter % alphabets.length];
            int n = iter % 4 == 0 ? rnd.nextInt(40) : rnd.nextInt(iter % 3 == 0 ? 3000 : 900);
            String a = searchText(n, alpha);
            List<Object> hs = new ArrayList<>(forms(a));
            if (a.length() > 8) {
                hs.add(chunkRope(a, 1 + rnd.nextInt(70)));
            }
            List<String> needles = new ArrayList<>();
            needles.add("");
            needles.add(a + "a");
            needles.add("\u00e9");
            needles.add("\udc00");
            needles.add("\ud800");
            needles.add("Q");
            needles.add(alpha.substring(0, 1).repeat(1 + rnd.nextInt(5)) + "Q");
            for (int k = 0; k < 6 && !a.isEmpty(); k++) {
                int p = rnd.nextInt(a.length());
                int q = p + 1 + rnd.nextInt(Math.min(a.length() - p, 20));
                needles.add(a.substring(p, q));
            }
            if (a.length() > 40) {
                // a frequent first unit, a rarer last one
                needles.add(alpha.substring(0, 1).repeat(3) + a.substring(a.length() - 1));
            }
            for (String nd : needles) {
                List<Object> nf = forms(nd);
                Object x = hs.get(rnd.nextInt(hs.size()));
                Object y = nf.get(rnd.nextInt(nf.size()));
                // every match, as String.indexes
                int at = 0;
                for (int c = 0; c < 400; c++) {
                    int want = nd.isEmpty() ? -1 : a.indexOf(nd, at);
                    if (nd.isEmpty()) {
                        break;
                    }
                    int got = EStrs.indexOf(x, y, at);
                    if (want != got) {
                        t.eq("indexes [" + describe(x) + "/" + describe(y) + " at " + at + " " + T_show(nd) + " in "
                                + T_show(a) + "]", want, got);
                        break;
                    }
                    if (got < 0) {
                        break;
                    }
                    at = got + nd.length();
                }
                for (int k = 0; k < 4; k++) {
                    searchOne("indexOf", a, x, nd, y, rnd.nextInt(a.length() + 4) - 2);
                }
                searchOne("indexOf from end", a, x, nd, y, a.length());
                searchOne("indexOf past end", a, x, nd, y, a.length() + 1);
            }
        }
        // a needle whose first unit is frequent and whose matches lie at every offset of a block:
        // the filter moves to the last unit, which must still find matches at block edges
        for (int shift = 0; shift < 64; shift++) {
            StringBuilder fb = new StringBuilder("abcdefgh".repeat(700));
            for (int p = 2040 + shift; p < fb.length() - 8; p += 254 + shift) {
                fb.replace(p, p + 4, "abcZ");
            }
            String fs = fb.toString();
            Object[] ff = {EStrs.fromJava(fs), new EStr(fs.toCharArray(), 0, fs.length()), chunkRope(fs, 100)};
            for (String nd : new String[] {"abcZ", "bcZ", "Z", "cZe", "hab", "abcZef"}) {
                for (Object x : ff) {
                    for (Object y : forms(nd)) {
                        int at = 0;
                        while (true) {
                            int want = fs.indexOf(nd, at);
                            int got = EStrs.indexOf(x, y, at);
                            if (want != got) {
                                t.eq("frequent first unit " + nd + " " + describe(x) + "/" + describe(y) + " at " + at, want, got);
                                break;
                            }
                            if (got < 0) {
                                break;
                            }
                            at = got + nd.length();
                        }
                    }
                }
            }
        }
        // the String.indexes/contains/split shapes of the benchmarks: long chunks, matches across leaves
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < 64; i++) {
            sb.append("abcdefgh".repeat(8), 0, 48).append('|').append(String.format("%06d", i)).append('|')
                    .append(i % 7 == 3 ? "<b>x</b>" : "ooooooo.");
        }
        String big = sb.toString();
        Object[] bigForms = {EStrs.fromJava(big), new EStr(big.toCharArray(), 0, big.length()), chunkRope(big, 64),
            chunkRope(big, 13)};
        for (String nd : new String[] {"|", "<b>", "o.", "</b>abcd", "|000001|", "|000063|", "|999999|",
            "abcdefghabcdefghZ", "abcdefgh", "h|", "Z"}) {
            for (Object x : bigForms) {
                for (Object y : forms(nd)) {
                    int at = 0;
                    while (true) {
                        int want = big.indexOf(nd, at);
                        int got = EStrs.indexOf(x, y, at);
                        if (want != got) {
                            t.eq("benchmark shape " + nd + " " + describe(x) + "/" + describe(y) + " at " + at, want, got);
                            break;
                        }
                        if (got < 0) {
                            break;
                        }
                        at = got + nd.length();
                    }
                    t.ok("benchmark shape " + nd, true);
                }
            }
        }
    }

    /**
     * equal/compare of long ASCII runs in the byte form against the char form (the chunked widening
     * compare), differing at every position class: inside the first chunk, at chunk edges, in the
     * last unit, not at all, and in length only.
     */
    static void mixedLong() {
        for (int iter = 0; iter < 200; iter++) {
            int n = 1 + rnd.nextInt(iter % 2 == 0 ? 3000 : 600);
            String a = asciiOf(n);
            StringBuilder bb = new StringBuilder(a);
            int kind = rnd.nextInt(4);
            if (kind == 0) {
                int at = rnd.nextBoolean() ? rnd.nextInt(n) : Math.min(n - 1, 256 * rnd.nextInt(12) + rnd.nextInt(3) - 1 + 1);
                bb.setCharAt(Math.max(0, at), rnd.nextBoolean() ? '!' : '~');
            } else if (kind == 1) {
                bb.setLength(rnd.nextInt(n));
            } else if (kind == 2) {
                bb.append((char) ('a' + rnd.nextInt(26)));
            }
            String b = bb.toString();
            byte[] ab = a.getBytes(java.nio.charset.StandardCharsets.ISO_8859_1);
            Object xa = new EStr(ab, 0, ab.length);
            Object yc = b.isEmpty() ? Empty.INSTANCE : new EStr(("#" + b).toCharArray(), 1, b.length());
            Object xc = new EStr(a.toCharArray(), 0, n);
            byte[] bbb = b.getBytes(java.nio.charset.StandardCharsets.ISO_8859_1);
            Object yb = b.isEmpty() ? Empty.INSTANCE : new EStr(bbb, 0, bbb.length);
            String tag = "mixed long " + n + "/" + b.length() + " kind " + kind;
            t.eq(tag + " equal b/c", a.equals(b), EStrs.equal(xa, yc));
            t.eq(tag + " equal c/b", a.equals(b), EStrs.equal(xc, yb));
            t.eq(tag + " compare b/c", sign(a.compareTo(b)), sign(EStrs.compare(xa, yc)));
            t.eq(tag + " compare c/b", sign(a.compareTo(b)), sign(EStrs.compare(xc, yb)));
            t.eq(tag + " compare raw agrees", EStrs.compare(xa, yb), EStrs.compare(xa, yc));
        }
    }

    // ---- hash composition -------------------------------------------------------------------

    /**
     * Hashes given at build and composed in ropes (HEAP_088, native policy 4 and rawFill) equal the
     * flat hash: on random rope shapes (also below and at the saturated height), on Strings built by
     * append chains, concat/join, cons, and with equal() deciding unequal long keys from their hashes
     * and still answering equal keys by their units.
     */
    static void hashComposition() {
        for (int iter = 0; iter < 300; iter++) {
            String s = randomText(iter % 5 == 0 ? 3000 : 400);
            if (s.length() < 2) {
                continue;
            }
            Object r = randomRope(s, 0, s.length(), 0);
            // fill a random subset of node caches first
            if (rnd.nextBoolean() && r instanceof ERope rr) {
                EStrs.hashRaw(rnd.nextBoolean() ? rr.left : rr.right);
            }
            t.eq("rope hash = flat hash " + T_show(s), crcOracle(s), EStrs.hashRaw(r));
            t.eq("rope finished hash = flat's", EStrs.hash(EStrs.fromJava(s)), EStrs.hash(r));
            cacheOk("rope caches", r, s);
        }
        // long flat runs (the CRC32C-intrinsic path), at offsets, alone and continuing a state
        for (int iter = 0; iter < 30; iter++) {
            int n = 200 + rnd.nextInt(iter % 3 == 0 ? 12000 : 3000);
            String s = iter % 2 == 0 ? asciiOf(n) : randomText(n) + "\u00e9";
            List<Object> fs = forms(s);
            for (Object v : fs) {
                t.eq("long run hash " + describe(v) + " " + s.length(), crcOracle(s), EStrs.crcUpdate(EStrs.RAW_EMPTY, v));
            }
            String pre = randomText(50);
            t.eq("long run continuing a state", crcOracle(pre + s),
                    EStrs.crcUpdate(EStrs.crcUpdate(EStrs.RAW_EMPTY, EStrs.fromJava(pre)), fs.get(rnd.nextInt(fs.size()))));
        }
        // append chains of every size class, left and right growing
        for (int iter = 0; iter < 40; iter++) {
            StringBuilder o = new StringBuilder();
            Object acc = Empty.INSTANCE;
            int steps = 1 + rnd.nextInt(80);
            for (int k = 0; k < steps; k++) {
                String piece = randomText(rnd.nextInt(5) == 0 ? 2500 : 60);
                List<Object> pf = forms(piece);
                Object pv = pf.get(rnd.nextInt(pf.size()));
                if (rnd.nextInt(3) == 0) {
                    EStrs.hashRaw(pv);
                }
                if (rnd.nextBoolean()) {
                    acc = EStrs.append(acc, pv);
                    o.append(piece);
                } else {
                    acc = EStrs.append(pv, acc);
                    o.insert(0, piece);
                }
                if (rnd.nextInt(4) == 0) {
                    int c = rnd.nextInt(4) == 0 ? 0x1F600 : 'a' + rnd.nextInt(26);
                    acc = EStrs.cons(c, acc);
                    o.insert(0, Character.toChars(c));
                }
                cacheOk("append chain", acc, o.toString());
            }
            t.eq("append chain content", o.toString(), j(acc));
            t.eq("append chain hash", crcOracle(o.toString()), EStrs.hashRaw(acc));
        }
        // a chain past the saturated height (read leaf by leaf)
        Object deep = Empty.INSTANCE;
        StringBuilder od = new StringBuilder();
        for (int k = 0; k < 300; k++) {
            String piece = asciiOf(40 + k % 7);
            deep = deep == Empty.INSTANCE ? EStrs.fromJava(piece)
                    : EStrs.rope(deep, EStrs.fromJava(piece), EStrs.length(deep) + piece.length());
            od.append(piece);
        }
        t.ok("deep rope is saturated", ((ERope) deep).height() == ERope.HEIGHT_MAX);
        t.eq("deep rope hash", crcOracle(od.toString()), EStrs.hashRaw(deep));
        cacheOk("deep rope caches", deep, od.toString());
        // long keys sharing a prefix: equal() by hashes and by units
        String prefix = asciiOf(3993);
        Object pv = EStrs.sub(EStrs.fromJava(prefix + "zz"), 0, 3993);
        Object[] keys = new Object[20];
        Object[] copies = new Object[20];
        for (int i = 0; i < keys.length; i++) {
            String tail = "#" + String.format("%06d", i);
            keys[i] = EStrs.append(pv, EStrs.fromJava(tail));
            copies[i] = EStrs.append(EStrs.fromJava(prefix), EStrs.fromJava(tail));
            t.ok("built key has a composed hash", EStrs.cachedRaw(keys[i]) == crcOracle(prefix + tail));
            t.ok("built key is not flattened", !(keys[i] instanceof ERope r) || r.flat == null);
        }
        for (int i = 0; i < keys.length; i++) {
            for (int k = 0; k < keys.length; k++) {
                t.eq("long keys equal " + i + " " + k, i == k, EStrs.equal(keys[i], keys[k]));
                t.eq("long keys vs copies " + i + " " + k, i == k, EStrs.equal(keys[i], copies[k]));
            }
        }
        Object fresh = EStrs.append(pv, EStrs.fromJava("#999999"));
        for (Object k : keys) {
            t.ok("unequal hashed long keys", !EStrs.equal(fresh, k));
        }
        t.ok("unequal hashed long keys are not flattened", !(fresh instanceof ERope r) || r.flat == null);
        // flat byte keys of 32+ units with filled caches; a forged differing cache would answer false
        Object f1 = EStrs.fromJava(asciiOf(40));
        Object f2 = EStrs.fromJava(asciiOf(40));
        EStrs.hashRaw(f1);
        EStrs.hashRaw(f2);
        t.ok("equal hashed flat keys", EStrs.equal(f1, f2));
        Object g1 = EStrs.fromJava(asciiOf(39) + "!");
        EStrs.hashRaw(g1);
        t.ok("unequal hashed flat keys", !EStrs.equal(f1, g1));
        // concat/join copies get the composed hash of long or hashed parts
        Object longPart = EStrs.fromJava(asciiOf(500));
        Object cj = EStrs.join(EStrs.fromJava(","), Shapes.cons(longPart, Shapes.cons(EStrs.fromJava("xy"),
                Shapes.cons(longPart, Empty.INSTANCE))));
        String cjs = asciiOf(500) + ",xy," + asciiOf(500);
        t.ok("join copy has a composed hash", EStrs.cachedRaw(cj) == crcOracle(cjs));
        t.eq("join hash", crcOracle(cjs), EStrs.hashRaw(cj));
    }

    // ---- builder ----------------------------------------------------------------------------

    static void builders() {
        for (int iter = 0; iter < 300; iter++) {
            EStrBuilder sb = new EStrBuilder(rnd.nextInt(4));
            StringBuilder o = new StringBuilder();
            int steps = rnd.nextInt(40);
            for (int k = 0; k < steps; k++) {
                switch (rnd.nextInt(5)) {
                    case 0 -> {
                        int u = rnd.nextBoolean() ? rnd.nextInt(0x80) : rnd.nextInt(0x10000);
                        sb.appendUnit(u);
                        o.append((char) u);
                    }
                    case 1 -> {
                        int cp = rnd.nextInt(8) == 0 ? 0x110000 + rnd.nextInt(5) : rnd.nextInt(0x110000);
                        sb.appendCodePoint(cp);
                        o.appendCodePoint(cp > 0x10FFFF ? 0xFFFD : cp);
                    }
                    case 2 -> {
                        String s = randomText(20);
                        List<Object> f = forms(s);
                        sb.append(f.get(rnd.nextInt(f.size())));
                        o.append(s);
                    }
                    case 3 -> {
                        String s = randomText(20);
                        sb.appendJava(s);
                        o.append(s);
                    }
                    default -> {
                        String s = randomText(20);
                        Object v = EStrs.fromJava(s);
                        int a = rnd.nextInt(s.length() + 1);
                        int b = a + rnd.nextInt(s.length() - a + 1);
                        sb.append(v, a, b);
                        o.append(s, a, b);
                    }
                }
            }
            t.eq("builder length", o.length(), sb.length());
            Object v = sb.build();
            valid("builder", v);
            t.eq("builder", o.toString(), j(v));
            t.eq("builder form", asciiText(o.toString()), v == Empty.INSTANCE || EStrs.isByteForm(v));
            t.eq("builder reset", 0, sb.length());
            sb.appendUnit('x');
            t.eq("builder reuse", "x", j(sb.build()));
            t.eq("built value unchanged by reuse", o.toString(), j(v));
        }
    }

    // ---- UTF-8 decoding vectors -------------------------------------------------------------

    static byte[] bytes(int... v) {
        byte[] b = new byte[v.length];
        for (int i = 0; i < v.length; i++) {
            b[i] = (byte) v[i];
        }
        return b;
    }

    static void lenient(String what, String want, int... v) {
        byte[] b = bytes(v);
        Object got = EStrs.fromUtf8(b, 0, b.length);
        valid("fromUtf8 " + what, got);
        t.eq("fromUtf8 " + what, want, j(got));
    }

    static void strict(String what, String want, int... v) {
        byte[] b = bytes(v);
        Object got = EStrs.fromUtf8Strict(b, 0, b.length);
        t.eq("fromUtf8Strict " + what, want, got == null ? null : j(got));
    }

    static void utf8Decoding() {
        // Lenient (allocStringFromUTF8, HeapHelpers.hpp:488-556).
        lenient("empty", "");
        lenient("ascii", "abc", 'a', 'b', 'c');
        lenient("stray continuation dropped", "abc", 0x80, 'a', 'b', 'c');
        lenient("only invalid", "", 0xFF, 0xBF);
        lenient("2-byte", "é", 0xC3, 0xA9);
        lenient("2-byte cut", "À", 0xC3);
        lenient("overlong accepted", "A", 0xC1, 0x81);
        lenient("continuation unchecked", "Á", 0xC3, 0x41);
        lenient("3-byte cut", "₀", 0xE2, 0x82);
        lenient("surrogate as unit", "\ud800", 0xED, 0xA0, 0x80);
        lenient("4-byte", "😀", 0xF0, 0x9F, 0x98, 0x80);
        lenient("4-byte lead alone", "񀀀", 0xF1);
        lenient("above 10FFFF dropped", "x", 0xF4, 0x90, 0x80, 0x80, 'x');
        lenient("F8 lead dropped", "y", 0xF8, 'y');
        byte[] mid = bytes('a', 0xC3, 0xA9, 'c');
        t.eq("fromUtf8 range", "é", j(EStrs.fromUtf8(mid, 1, 2)));
        // Strict (Utf8::scan, Utf8.hpp:51-95).
        strict("empty", "");
        strict("ascii", "ab", 'a', 'b');
        strict("2-byte", "é", 0xC3, 0xA9);
        strict("4-byte", "😀", 0xF0, 0x9F, 0x98, 0x80);
        strict("max", "􏿿", 0xF4, 0x8F, 0xBF, 0xBF);
        strict("overlong 2", null, 0xC1, 0x81);
        strict("overlong 3", null, 0xE0, 0x80, 0x80);
        strict("overlong 4", null, 0xF0, 0x8F, 0xBF, 0xBF);
        strict("surrogate", null, 0xED, 0xA0, 0x80);
        strict("above max", null, 0xF4, 0x90, 0x80, 0x80);
        strict("truncated", null, 'a', 0xE2, 0x82);
        strict("stray", null, 0x80);
        strict("bad continuation", null, 0xC3, 0x41);
        strict("F8", null, 0xF8, 0x80, 0x80, 0x80, 0x80);
        // Random valid UTF-8 agrees with the JDK; random bytes never crash and stay valid.
        for (int i = 0; i < 2000; i++) {
            String s = randomText(30);
            if (hasLoneSurrogate(s)) {
                continue;
            }
            byte[] b = s.getBytes(java.nio.charset.StandardCharsets.UTF_8);
            Object st = EStrs.fromUtf8Strict(b, 0, b.length);
            t.eq("strict random", s, st == null ? null : j(st));
            t.eq("lenient random", s, j(EStrs.fromUtf8(b, 0, b.length)));
        }
        for (int i = 0; i < 2000; i++) {
            byte[] b = new byte[rnd.nextInt(12)];
            for (int k = 0; k < b.length; k++) {
                b[k] = (byte) rnd.nextInt(256);
            }
            Object l = EStrs.fromUtf8(b, 0, b.length);
            valid("lenient random bytes", l);
            Object st = EStrs.fromUtf8Strict(b, 0, b.length);
            if (st != null) {
                valid("strict random bytes", st);
                t.ok("strict valid input re-encodes to itself", java.util.Arrays.equals(b, EStrs.toUtf8(st)));
                t.eq("lenient equals strict on valid input", j(st), j(l));
            }
        }
    }

    // ---- thresholds (H4) --------------------------------------------------------------------

    static String asciiOf(int n) {
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < n; i++) {
            sb.append((char) ('a' + i % 26));
        }
        return sb.toString();
    }

    static void thresholds() {
        EStr big = (EStr) EStrs.fromJava(asciiOf(5000));
        EStr s128 = (EStr) EStrs.sub(big, 10, 138);
        EStr s129 = (EStr) EStrs.sub(big, 10, 139);
        t.ok("slice of 128 copies", s128.a != big.a && s128.off == 0 && s128.len == 128);
        t.ok("slice of 129 shares", s129.a == big.a && s129.off == 10 && s129.len == 129);
        EStr ss = (EStr) EStrs.sub(EStrs.sub(big, 100, 4000), 50, 3000);
        t.ok("slice of a slice points at the root array", ss.a == big.a && ss.off == 150 && ss.len == 2950);
        EStr ssc = (EStr) EStrs.sub(EStrs.sub(big, 100, 4000), 50, 60);
        t.ok("short slice of a slice copies", ssc.a != big.a && ssc.len == 10);
        EStr wide = new EStr((asciiOf(300) + "λ").toCharArray(), 0, 301);
        Object narrowed = EStrs.sub(wide, 5, 105);
        t.ok("short slice of an ASCII run in a char array narrows", narrowed instanceof EStr e && e.a != null);
        Object wideShare = EStrs.sub(wide, 5, 205);
        t.ok("long slice of a char array shares", wideShare instanceof EStr e && e.w == wide.w && e.off == 5);
        EStr two = (EStr) EStrs.fromJava("ab");
        EStr r1 = (EStr) EStrs.unconsRest(two);
        t.ok("unconsRest of 2 units shares", r1.a == two.a && r1.off == 1 && r1.len == 1);
        EStr rf = (EStr) EStrs.restFrom(4000, big);
        t.ok("restFrom shares", rf.a == big.a && rf.off == 4001 && rf.len == 999);
        EStr wp = (EStr) EStrs.fromJava("😀xyz");
        EStr wr = (EStr) EStrs.unconsRest(wp);
        t.ok("unconsRest after a pair shares at 2", wr.w == wp.w && wr.off == 2 && wr.len == 3);
        EStr wr2 = (EStr) EStrs.restFrom(1, wp);
        t.ok("restFrom inside a pair: the lone low surrogate is one Char", wr2.w == wp.w && wr2.off == 2);
        t.eq("charFrom inside a pair", 0xDE00, EStrs.charFrom(1, wp));
        // append
        Object a512 = EStrs.fromJava(asciiOf(512));
        Object a513 = EStrs.fromJava(asciiOf(513));
        t.ok("append to 1024 copies", EStrs.append(a512, a512) instanceof EStr);
        t.ok("append to 1025 makes a rope", EStrs.append(a512, a513) instanceof ERope);
        Object w512 = new EStr(asciiOf(512).toCharArray(), 0, 512);
        Object healed = EStrs.append(a512, w512);
        t.ok("append copy of ASCII content heals to the byte form", healed instanceof EStr e && e.a != null);
        ERope rope = (ERope) EStrs.append(a512, a513);
        t.ok("rope of byte leaves is byte form", EStrs.isByteForm(rope) && rope.height() == 1);
        t.ok("flat is cached", EStrs.flat(rope) == EStrs.flat(rope) && rope.flat != null);
        ERope rope2 = (ERope) EStrs.append(EStrs.fromJava(asciiOf(2000)), EStrs.fromJava(asciiOf(3000)));
        Object inLeft = EStrs.sub(rope2, 10, 1500);
        t.ok("slice within one child does not flatten", rope2.flat == null && inLeft instanceof EStr e
                && e.off == 10);
        Object whole = EStrs.sub(rope2, 2000, 5000);
        t.ok("slice equal to a child is that child", whole == rope2.right);
        Object across = EStrs.sub(rope2, 1990, 2010);
        t.eq("short slice across children", asciiOf(2000).substring(1990) + asciiOf(3000).substring(0, 10), j(across));
        // concat / join
        Object[] parts = new Object[200];
        for (int i = 0; i < parts.length; i++) {
            parts[i] = EStrs.fromJava(asciiOf(655));
        }
        t.ok("concat of 131000 units copies", EStrs.concatArray(parts, 0, 200) instanceof EStr);
        Object[] parts2 = new Object[1000];
        for (int i = 0; i < parts2.length; i++) {
            parts2[i] = i % 3 == 0 ? EStrs.fromJava("λ" + asciiOf(199)) : EStrs.fromJava(asciiOf(200));
        }
        Object bal = EStrs.concatArray(parts2, 0, 1000);
        t.ok("concat above 128 Ki units is a balanced rope", bal instanceof ERope r && r.height() <= 12);
        StringBuilder ob = new StringBuilder();
        for (Object p : parts2) {
            ob.append(j(p));
        }
        t.eq("balanced rope content", ob.toString(), j(bal));
        t.eq("balanced rope hash", crcOracle(ob.toString()), EStrs.hashRaw(bal));
        // hash composition
        ERope comp = (ERope) EStrs.append(EStrs.fromJava(asciiOf(700)), EStrs.fromJava("λ" + asciiOf(700)));
        EStrs.hashRaw(comp.left);
        EStrs.hashRaw(comp.right);
        t.eq("composed rope hash", crcOracle(asciiOf(700) + "λ" + asciiOf(700)), EStrs.hashRaw(comp));
        t.ok("composed without flattening", comp.flat == null);
        t.eq("combineRaw", crcOracle("abcλdef"),
                EStrs.combineRaw(crcOracle("abc"), crcOracle("λdef"), 4));
        t.eq("hashRaw(Empty)", EStrs.RAW_EMPTY, EStrs.hashRaw(Empty.INSTANCE));
    }

    static void noEmptyObjects() {
        Object e = Empty.INSTANCE;
        Object x = EStrs.fromJava("x");
        t.ok("fromJava(\"\")", EStrs.fromJava("") == e);
        t.ok("lit(\"\")", EStrs.lit("") == e);
        t.ok("fromUnits 0", EStrs.fromUnits(new char[3], 1, 0) == e);
        t.ok("fromAscii 0", EStrs.fromAscii(new byte[3], 1, 0) == e);
        t.ok("ownAscii 0", EStrs.ownAscii(new byte[3], 1, 0) == e);
        t.ok("ownUnits 0", EStrs.ownUnits(new char[3], 1, 0) == e);
        t.ok("append e x", EStrs.append(e, x) == x && EStrs.append(x, e) == x && EStrs.append(e, e) == e);
        t.ok("slice empty range", EStrs.slice(1, 1, x) == e && EStrs.slice(0, 1, e) == e);
        t.ok("unconsRest of one unit", EStrs.unconsRest(x) == e && EStrs.unconsRest(e) == e);
        t.ok("restFrom past end", EStrs.restFrom(5, x) == e && EStrs.restFrom(0, e) == e);
        t.ok("charFrom Empty", EStrs.charFrom(0, e) == -1 && EStrs.unconsChar(e) == -1);
        t.ok("concat []", EStrs.concat(e) == e && EStrs.join(x, e) == e);
        t.ok("concat [\"\", \"\"]", EStrs.concat(Shapes.cons(e, Shapes.cons(e, e))) == e);
        t.ok("join sep [\"\", \"\"] is sep", EStrs.join(x, Shapes.cons(e, Shapes.cons(e, e))).equals(x));
        t.ok("builder empty", new EStrBuilder().build() == e);
        t.ok("equal Empty", EStrs.equal(e, e) && !EStrs.equal(e, x) && !EStrs.equal(x, e));
        t.ok("compare Empty", EStrs.compare(e, e) == 0 && EStrs.compare(e, x) < 0 && EStrs.compare(x, e) > 0);
        t.ok("fromCodePoint", j(EStrs.fromCodePoint(0x1F600)).equals("😀")
                && j(EStrs.fromCodePoint(0x110000)).equals("�") && j(EStrs.fromCodePoint(-1)).equals("�")
                && j(EStrs.fromCodePoint(0xD800)).equals("\ud800") && EStrs.fromCodePoint('a') == EStrs.fromCodePoint('a'));
        t.throwsA("fromAscii rejects 0x80", IllegalArgumentException.class,
                () -> EStrs.fromAscii(new byte[] {'a', (byte) 0x80}, 0, 2));
        t.throwsA("unitAt(Empty)", IndexOutOfBoundsException.class, () -> EStrs.unitAt(e, 0));
        t.throwsA("sub out of range", IndexOutOfBoundsException.class, () -> EStrs.sub(x, 0, 2));
    }
}
