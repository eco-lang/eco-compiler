package eco.runtime;

import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.SplittableRandom;
import runtime.support.T;

/**
 * JVM phase 6 sub-plan 02 (plans/jvm-phase6-02-string-search.md): the String search kernel
 * ({@link EStrs#indexOf} and the kernels on it, {@code String.contains}, {@code indexes},
 * {@code split}) against a naive unit loop, on every path it has: the block filter on a haystack
 * below {@link EStrView#VIEW_MIN} or searched once; the search through a view
 * ({@link EStrView}) once a haystack is searched again from position 0; the view's fallback to the
 * block filter when the needle's rarest unit is frequent; the first+last pair filter once both
 * single-unit filters keep firing ({@code |zzz|} in text with {@code |} every 32 units); and no view
 * above {@link EStrView#VIEW_MAX}. Haystacks come in the byte form, the char form (ASCII,
 * Latin-1 and wider text, lone surrogates), with a non-zero offset, as shared slices and as ropes;
 * needles of 1 to 40 units, taken from the haystack or random, with the unit-rank edge cases.
 * Also: the view's lifetime states, the rank, and two threads searching one haystack at once.
 * Derived from research6/R1-method/harness/R1Fuzz.java.
 */
public final class StringSearchTest {
    private StringSearchTest() {}

    static final SplittableRandom RND = new SplittableRandom(Long.getLong("seed", 20261214L));
    static T t;

    public static void main(String[] args) throws InterruptedException {
        t = T.start("StringSearchTest");
        rank();
        lifetime();
        fuzz();
        dense();
        large();
        threads();
        t.done();
    }

    // ---- reference -------------------------------------------------------------------------------

    static int naive(char[] h, char[] nd, int from) {
        int m = nd.length;
        if (from < 0) {
            from = 0;
        }
        if (m == 0) {
            return Math.min(from, h.length);
        }
        outer:
        for (int i = from; i <= h.length - m; i++) {
            for (int k = 0; k < m; k++) {
                if (h[i + k] != nd[k]) {
                    continue outer;
                }
            }
            return i;
        }
        return -1;
    }

    static List<Long> naiveIndexes(char[] h, char[] nd) {
        List<Long> out = new ArrayList<>();
        int at = 0;
        while ((at = naive(h, nd, at)) >= 0) {
            out.add((long) at);
            at += nd.length;
        }
        return out;
    }

    static List<Long> ints(Object list) {
        List<Long> out = new ArrayList<>();
        for (Object l = list; l != Empty.INSTANCE; l = ((Cons) l).tail()) {
            out.add(((Cons) l).headLong());
        }
        return out;
    }

    static List<String> texts(Object list) {
        List<String> out = new ArrayList<>();
        for (Object l = list; l != Empty.INSTANCE; l = ((Cons) l).tail()) {
            out.add(EStrs.toJava(((Cons) l).head()));
        }
        return out;
    }

    static List<String> naiveSplit(String h, String sep) {
        List<String> out = new ArrayList<>();
        int start = 0;
        int at;
        while ((at = h.indexOf(sep, start)) >= 0) {
            out.add(h.substring(start, at));
            start = at + sep.length();
        }
        out.add(h.substring(start));
        return out;
    }

    // ---- forms -----------------------------------------------------------------------------------

    static boolean ascii(char[] u) {
        for (char c : u) {
            if (c >= 0x80) {
                return false;
            }
        }
        return true;
    }

    /** One random form of the units {@code u}: byte form, char form, offset, shared slice or rope. */
    static Object form(char[] u, int kind) {
        int n = u.length;
        switch (kind) {
            case 0:
                return EStrs.fromUnits(u, 0, n);
            case 1:
                return new EStr(u.clone(), 0, n);
            case 2: {
                int pad = 1 + RND.nextInt(40);
                char[] w = new char[n + 2 * pad];
                System.arraycopy(u, 0, w, pad, n);
                if (ascii(u) && RND.nextBoolean()) {
                    byte[] b = new String(w).getBytes(StandardCharsets.ISO_8859_1);
                    return new EStr(b, pad, n);
                }
                return new EStr(w, pad, n);
            }
            case 3: {
                int pad = 200 + RND.nextInt(300);
                char[] w = new char[n + 2 * pad];
                java.util.Arrays.fill(w, 'q');
                System.arraycopy(u, 0, w, pad, n);
                return EStrs.sub(EStrs.fromUnits(w, 0, w.length), pad, pad + n);
            }
            default: {
                Object r = null;
                for (int i = 0; i < n;) {
                    int k = Math.min(n - i, 1 + RND.nextInt(Math.max(1, n / 5)));
                    Object leaf = EStrs.fromUnits(u, i, k);
                    r = r == null ? leaf : EStrs.append(r, leaf);
                    i += k;
                }
                return r;
            }
        }
    }

    static final int FORMS = 5;

    // ---- checks ----------------------------------------------------------------------------------

    /** Every search kernel on {@code hs} (units {@code h}) for {@code nd}, against the reference. */
    static void all(String what, Object hs, char[] h, char[] nd, int[] froms) {
        Object ns = EStrs.fromUnits(nd, 0, nd.length);
        boolean want = naive(h, nd, 0) >= 0;
        t.eq(what + " contains", want, eco.kernel.elm.String.contains(ns, hs) == Boolean.TRUE);
        t.eq(what + " indexes", naiveIndexes(h, nd), ints(eco.kernel.elm.String.indexes(ns, hs)));
        for (int from : froms) {
            t.eq(what + " indexOf from " + from, naive(h, nd, from), EStrs.indexOf(hs, ns, from));
        }
    }

    static char[] units(String s) {
        return s.toCharArray();
    }

    // ---- the rank --------------------------------------------------------------------------------

    static void rank() {
        t.eq("rank space", 3, EStrView.unitRank(' '));
        t.eq("rank a", 3, EStrView.unitRank('a'));
        t.eq("rank z", 3, EStrView.unitRank('z'));
        t.eq("rank 0", 2, EStrView.unitRank('0'));
        t.eq("rank 9", 2, EStrView.unitRank('9'));
        t.eq("rank A", 1, EStrView.unitRank('A'));
        t.eq("rank |", 1, EStrView.unitRank('|'));
        t.eq("rank ~", 1, EStrView.unitRank('~'));
        t.eq("rank tab", 0, EStrView.unitRank('\t'));
        t.eq("rank DEL", 0, EStrView.unitRank(0x7F));
        t.eq("rank e-acute", 0, EStrView.unitRank(0xE9));
        t.eq("rank surrogate", 0, EStrView.unitRank(0xD800));
        String[][] cases = {
            {"abcdefghabcdefghZ", "16"}, {"|000255|", "0"}, {"000255|", "6"}, {"aaab", "0"},
            {"abc", "0"}, {"ab1", "2"}, {"1aB", "2"}, {"aéb\tc", "1"}, {"x", "0"}, {"  .", "2"},
        };
        for (String[] c : cases) {
            EStr nd = EStrs.flatOf(EStrs.fromJava(c[0]));
            t.eq("rarest " + c[0], Integer.parseInt(c[1]), EStrView.rarest(nd, nd.len));
        }
    }

    // ---- the view's lifetime ---------------------------------------------------------------------

    static void lifetime() {
        String text = "abcdefgh".repeat(EStrView.VIEW_MIN / 8) + "|x|";
        Object hs = EStrs.fromJava(text);
        EStr h = EStrs.flatOf(hs);
        Object nd = EStrs.fromJava("|x|");
        t.ok("no view before a search", h.view == null);
        t.eq("first search", text.indexOf("|x|"), EStrs.indexOf(hs, nd, 0));
        t.ok("seen after one search", h.view == EStrView.SEEN);
        t.eq("search from 7", text.indexOf("|x|", 7), EStrs.indexOf(hs, nd, 7));
        t.ok("no view from a search not from 0", h.view == EStrView.SEEN);
        t.eq("second search from 0", text.indexOf("|x|"), EStrs.indexOf(hs, nd, 0));
        t.ok("a view after a second search from 0", h.view != null && h.view != EStrView.SEEN);
        t.eq("view content", text, h.view);
        String v = h.view;
        t.eq("third search", text.indexOf("|x|"), EStrs.indexOf(hs, nd, 0));
        t.ok("the view is kept", h.view == v);

        // Below VIEW_MIN: never marked.
        Object small = EStrs.fromJava("ab|".repeat(100));
        EStrs.indexOf(small, nd, 0);
        EStrs.indexOf(small, nd, 0);
        t.ok("no view below VIEW_MIN", EStrs.flatOf(small).view == null);

        // A rope's view lives on its cached flat copy.
        Object rope = EStrs.append(EStrs.fromJava(text.substring(0, 3000)), EStrs.fromJava(text.substring(3000)));
        t.ok("a rope", rope instanceof ERope);
        Object nd2 = EStrs.fromJava("h|x");
        for (int i = 0; i < 3; i++) {
            t.eq("rope search " + i, text.indexOf("h|x"), EStrs.indexOf(rope, nd2, 0));
        }
        EStr rf = ((ERope) rope).flat;
        t.ok("rope view on the flat copy", rf != null && rf.view != null && rf.view != EStrView.SEEN);

        // A char-form haystack that does not narrow to Latin-1.
        String wide = "日本".repeat(3000) + "😀|x|";
        char[] wu = units(wide);
        Object ws = new EStr(wu.clone(), 0, wu.length);
        for (int i = 0; i < 3; i++) {
            all("wide " + i, ws, wu, units("\ude00|x"), new int[] {0, 5, wu.length - 4});
        }
        t.ok("wide view", EStrs.flatOf(ws).view != null && EStrs.flatOf(ws).view != EStrView.SEEN);
    }

    // ---- random haystacks ------------------------------------------------------------------------

    static final String[] ALPHABETS = {
        "ab", "abc|", "aZ.0", "aéb", "x😀y\ud800", "abcdefgh|0123456789<>/ o.", " \t\nabcxyz",
        "日本語|", "aaaaaaaaaaaaaaab", "|abcdefghijklmnopqrstuvwxyzabcdefg",
    };

    static void fuzz() {
        int rounds = Integer.getInteger("rounds", 240);
        for (int t0 = 0; t0 < rounds; t0++) {
            String al = ALPHABETS[t0 % ALPHABETS.length];
            int n;
            switch (t0 % 4) {
                case 0 -> n = 1 + RND.nextInt(600);
                case 1 -> n = EStrView.VIEW_MIN - 64 + RND.nextInt(128);
                default -> n = EStrView.VIEW_MIN + RND.nextInt(30000);
            }
            char[] h = new char[n];
            for (int i = 0; i < n; i++) {
                h[i] = al.charAt(RND.nextInt(al.length()));
            }
            Object hs = form(h, t0 % FORMS);
            for (int q = 0; q < 14; q++) {
                int m = 1 + RND.nextInt(q < 7 ? 5 : 40);
                char[] nd = new char[m];
                if (RND.nextInt(3) != 0 && m <= n) {
                    System.arraycopy(h, RND.nextInt(n - m + 1), nd, 0, m);
                } else {
                    for (int i = 0; i < m; i++) {
                        nd[i] = al.charAt(RND.nextInt(al.length()));
                    }
                }
                int[] froms = {0, RND.nextInt(n + 1), Math.max(0, n - m), n - m + 1, -3};
                // contains and indexes search from 0, so the third search here already uses a view.
                all("fuzz t=" + t0 + " n=" + n + " m=" + m + " alphabet=" + al, hs, h, nd, froms);
            }
            String sep = al.substring(0, Math.min(2, al.length()));
            List<String> got = texts(eco.kernel.elm.String.split(EStrs.fromJava(sep), hs));
            t.eq("split t=" + t0, naiveSplit(new String(h), sep), got);
        }
    }

    // ---- dense first and last units, fallback, pair filter ---------------------------------------

    static void dense() {
        int n = 1 << 18;
        StringBuilder a = new StringBuilder(n);
        StringBuilder p = new StringBuilder(n);
        StringBuilder d = new StringBuilder(n);
        for (int i = 0; i < n; i++) {
            a.append('a');
            p.append(i % 32 == 0 ? '|' : (char) ('a' + i % 8));
            d.append((char) ('0' + i % 10));
        }
        String[][] cases = {
            {a.toString(), "aaab"}, {a.toString(), "a"}, {a.toString(), "aaaa"},
            {p.toString(), "|zzz|"}, {p.toString(), "|abcdefgh"}, {p.toString(), "|abcdefgh|"},
            {p.toString(), "|ab"}, {p.toString(), "h|"},
            {d.toString(), "0123456789x"}, {d.toString() + "é", "0123456789x"},
            {d.toString() + "Ā", "9Ā"},
            // a match placed late, after the filters have switched
            {p.substring(0, n - 40) + "|zzz|" + p.substring(n - 35), "|zzz|"},
            {p.substring(0, n - 40) + "|zzz|" + p.substring(n - 35) + "é", "|zzz|"},
            {a.substring(0, n - 10) + "aaab" + a.substring(n - 6), "aaab"},
            {p.substring(0, n / 2) + "|abcdefgh|" + p.substring(n / 2 + 10), "|abcdefgh|"},
        };
        List<String[]> inputs = new ArrayList<>(List.of(cases));
        // a match ending at the last unit, at every alignment to the filters' blocks
        for (int k = 0; k < 300; k += 1 + RND.nextInt(23)) {
            String pad = "abcdefgh".repeat(40).substring(0, k);
            inputs.add(new String[] {p + pad + "|zzz|", "|zzz|"});
            inputs.add(new String[] {p + pad + "|zzz|\u00e9", "|zzz|\u00e9"});
        }
        for (String[] c : inputs) {
            char[] h = units(c[0]);
            char[] nd = units(c[1]);
            int[] froms = {0, 1, 31, 33, n / 3, h.length - nd.length, h.length};
            for (int f = 0; f < FORMS; f++) {
                Object hs = form(h, f);
                for (int rep = 0; rep < 3; rep++) {
                    all("dense " + c[1] + " form " + f + " rep " + rep, hs, h, nd, froms);
                }
            }
        }
    }

    // ---- VIEW_MAX --------------------------------------------------------------------------------

    static void large() {
        for (int n : new int[] {EStrView.VIEW_MAX, EStrView.VIEW_MAX + 1}) {
            byte[] b = new byte[n];
            for (int i = 0; i < n; i++) {
                b[i] = (byte) (i % 61 == 0 ? '|' : 'a' + i % 20);
            }
            String needle = "|xyz";
            int at = n - 100;
            System.arraycopy(needle.getBytes(StandardCharsets.ISO_8859_1), 0, b, at, needle.length());
            EStr hs = new EStr(b, 0, n);
            Object nd = EStrs.fromJava(needle);
            for (int rep = 0; rep < 3; rep++) {
                t.eq("VIEW_MAX n=" + n + " rep " + rep, at, EStrs.indexOf(hs, nd, 0));
                t.eq("VIEW_MAX n=" + n + " rep " + rep + " from at+1", -1, EStrs.indexOf(hs, nd, at + 1));
            }
            boolean viewed = hs.view != null && hs.view != EStrView.SEEN;
            t.eq("view at n=" + n, n <= EStrView.VIEW_MAX, viewed);
        }
    }

    // ---- two threads -----------------------------------------------------------------------------

    static void threads() throws InterruptedException {
        for (int round = 0; round < 20; round++) {
            char[] h = new char[EStrView.VIEW_MIN * 4];
            for (int i = 0; i < h.length; i++) {
                h[i] = (char) (i % 97 == 0 ? '|' : 'a' + RND.nextInt(3));
            }
            Object hs = form(h, round % FORMS);
            char[] nd = units("|abc");
            List<Long> want = naiveIndexes(h, nd);
            Object ns = EStrs.fromUnits(nd, 0, nd.length);
            boolean[] bad = new boolean[2];
            Thread[] th = new Thread[2];
            for (int k = 0; k < 2; k++) {
                int kk = k;
                th[k] = new Thread(() -> {
                    for (int i = 0; i < 6; i++) {
                        if (!want.equals(ints(eco.kernel.elm.String.indexes(ns, hs)))) {
                            bad[kk] = true;
                        }
                    }
                });
                th[k].start();
            }
            for (Thread x : th) {
                x.join();
            }
            t.ok("two threads round " + round, !bad[0] && !bad[1]);
        }
    }
}
