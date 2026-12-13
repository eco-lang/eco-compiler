package rd;

import eco.runtime.Custom;
import eco.runtime.Empty;
import eco.runtime.Shapes;
import eco.runtime.Tuple2;

/**
 * RD item 5/S: the lexer's `unsafeIndex src i = String.uncons (String.dropLeft i src)` read for every
 * index of a 30 KB source (the compiler's mean file size), four ways:
 *  (a) today: the real kernels, eco.kernel.elm.String.slice (dropLeft) then String.uncons, then the
 *      Char read out of Just (c, rest) -- two O(n) substring copies per character;
 *  (b) slice views, no fusion: dropLeft makes a view (base, offset, length), uncons makes the rest view,
 *      the Tuple2 and the Just (the phase-5 string library with O(1) slices);
 *  (c) views plus uncons fusion: the dropLeft view is made, the Char read from it, no Maybe/tuple/rest;
 *  (d) dropLeft+uncons fused into one read: codePointAt(i) on the source, nothing allocated.
 * Two sources: ASCII (Latin-1 java.lang.String) and one with a non-Latin-1 character (UTF-16).
 */
public final class UnconsBench {
    /** A stand-in for a phase-5 slice view: base, offset, length. */
    static final class View {
        final String base;
        final int off;
        final int len;

        View(String base, int off, int len) {
            this.base = base;
            this.off = off;
            this.len = len;
        }
    }

    static int viaKernels(String src, int i) {
        Object rest = eco.kernel.elm.String.slice(i, src.length(), src);
        Object m = eco.kernel.elm.String.uncons(rest);
        if (m == Empty.INSTANCE) {
            throw new IllegalStateException("Error on unsafeIndex!");
        }
        return ((Tuple2) ((Custom) m).get(0)).getChar(0);
    }

    static Object dropLeftView(String src, int i) {
        return i >= src.length() ? Empty.INSTANCE : new View(src, i, src.length() - i);
    }

    static Object unconsView(Object s) {
        if (s == Empty.INSTANCE) {
            return Empty.INSTANCE;
        }
        View v = (View) s;
        int cp = v.base.codePointAt(v.off);
        int n = Character.charCount(cp);
        Object rest = v.len == n ? Empty.INSTANCE : new View(v.base, v.off + n, v.len - n);
        return Shapes.custom(0, new Object[] {Shapes.tuple2CO(cp, rest)});
    }

    static int viaViews(String src, int i) {
        Object m = unconsView(dropLeftView(src, i));
        if (m == Empty.INSTANCE) {
            throw new IllegalStateException("Error on unsafeIndex!");
        }
        return ((Tuple2) ((Custom) m).get(0)).getChar(0);
    }

    static Object sinkO;

    static int viaViewsFused(String src, int i) {
        Object s = dropLeftView(src, i);
        sinkO = s; // the view escapes, as it would if dropLeft stays a separate call
        if (s == Empty.INSTANCE) {
            throw new IllegalStateException("Error on unsafeIndex!");
        }
        View v = (View) s;
        return v.base.codePointAt(v.off);
    }

    static int fused(String src, int i) {
        if (i < 0 || i >= src.length()) {
            throw new IllegalStateException("Error on unsafeIndex!");
        }
        return src.codePointAt(i);
    }

    interface Reader { int read(String src, int i); }

    static long sink;

    public static void main(String[] args) {
        StringBuilder sb = new StringBuilder();
        while (sb.length() < 30_000) sb.append("module Foo exposing (bar)\n\nbar x = x + 1 -- comment\n");
        String ascii = sb.toString();
        String utf16 = ascii.substring(0, 15_000) + "→" + ascii.substring(15_001);
        Reader[] rs = {UnconsBench::viaKernels, UnconsBench::viaViews, UnconsBench::viaViewsFused, UnconsBench::fused};
        String[] names = {"(a) today: slice+uncons kernels", "(b) views, no fusion", "(c) views + uncons fusion", "(d) dropLeft+uncons fused"};
        for (String src : new String[] {ascii, utf16}) {
            for (Reader r : rs) {
                if (r.read(src, 15_000) != src.codePointAt(15_000)) throw new AssertionError();
            }
        }
        System.out.println("UnconsBench: ns per character read (whole 30 KB source walked), median of 7 (min)");
        for (String src : new String[] {ascii, utf16}) {
            for (int k = 0; k < rs.length; k++) {
                Reader r = rs[k];
                int passes = k == 0 ? 3 : 300;
                double[] t = new double[7];
                for (int rep = 0; rep < t.length + 2; rep++) {
                    long t0 = System.nanoTime();
                    long acc = 0;
                    for (int p = 0; p < passes; p++) {
                        for (int i = 0; i < src.length(); i++) acc += r.read(src, i);
                    }
                    sink += acc;
                    if (rep >= 2) t[rep - 2] = (System.nanoTime() - t0) / ((double) passes * src.length());
                }
                java.util.Arrays.sort(t);
                System.out.printf("  %-6s %-34s %9.2f  (%8.2f)%n", src == ascii ? "ascii" : "utf16", names[k], t[3], t[0]);
            }
        }
        System.out.println("sink " + (sink & 1) + (sinkO == null ? "" : ""));
    }
}
