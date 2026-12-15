package eco.runtime;

import java.util.Arrays;

/** Compares the prototype kernels on the benchmark inputs: contains (one search) and indexes (all + list). */
public final class R1Cmp {
    private R1Cmp() {}

    static final String[] V = {"current", "firstlast-int", "mask+mismatch", "swar-varhandle", "swar-bytebuffer", "vector-api", "jdk-indexOf", "jdk-indexOf+copy", "vector-api-kernel", "vector-api-kernel-mask", "one-pass-indexes", "jdk-indexOf(char)-rare"};

    static int search(int v, EStr h, EStr nd, int from, String hs, String ns) {
        switch (v) {
            case 0: return EStrs.indexOf(h, nd, from);
            case 1: return h.a != null ? R1Alt.fl(h, nd, from) : R1Alt.flChars(h, nd, from);
            case 2: return h.a != null ? R1Alt.mask(h, nd, from) : -2;
            case 3: return h.a != null ? R1Alt.swarVH(h, nd, from) : -2;
            case 4: return h.a != null ? R1Alt.swarBB(h, nd, from) : -2;
            case 5: return h.a != null ? R1Vec.bytes(h, nd, from) : R1Vec.chars(h, nd, from);
            case 11: return R1Rare.indexOf(h, hs, nd, from);
            case 10: return EStrs.indexOf(h, nd, from);
            case 9: return h.a != null ? R1Vec3.bytes(h, nd, from) : R1Vec3.chars(h, nd, from);
            case 8: return h.a != null ? R1Vec2.bytes(h, nd, from) : R1Vec2.chars(h, nd, from);
            case 6: case 7: return hs.indexOf(ns, from);
            default: throw new IllegalArgumentException();
        }
    }

    static Object indexes(int v, EStr h, EStr nd, String hs0) {
        if (v == 10) return R1All.indexes(h, nd);
        String hs = v == 7 ? R1Alt.latin1(h) : hs0;
        String ns = v == 6 || v == 7 ? R1Alt.needleStr(nd) : null;
        int m = nd.len;
        int[] found = new int[8];
        int count = 0, at = 0;
        while ((at = search(v, h, nd, at, hs, ns)) >= 0) {
            if (count == found.length) found = Arrays.copyOf(found, count * 2);
            found[count++] = at;
            at += m;
        }
        Object list = Empty.INSTANCE;
        for (int k = count - 1; k >= 0; k--) list = Shapes.cons((long) found[k], list);
        return list;
    }

    static boolean contains(int v, EStr h, EStr nd, String hs0) {
        String hs = v == 7 ? R1Alt.latin1(h) : hs0;
        String ns = v == 6 || v == 7 ? R1Alt.needleStr(nd) : null;
        return search(v, h, nd, 0, hs, ns) >= 0;
    }

    public static void main(String[] args) {
        long warm = Long.parseLong(System.getProperty("warm", "800")) * 1_000_000L;
        String only = System.getProperty("only", "");
        EStr[] hays = {R1Data.flat(), R1Data.utf8()};
        String[] names = {"flat", "utf8"};
        int hFrom = Integer.getInteger("form", 0), hTo = Integer.getInteger("formTo", 1);
        for (int hI = hFrom; hI <= hTo; hI++) {
            EStr h = hays[hI];
            String hs = R1Alt.latin1(h);
            // copy cost of the view
            double copy = R1Bench.time(() -> R1Alt.latin1(h).length(), warm);
            System.out.printf("%s: new String view of %d units: %.0f ns (coder %s)%n", names[hI], h.len, copy,
                    hs.chars().allMatch(c -> c < 256) ? "LATIN1" : "UTF16");
            for (int v = 0; v < V.length; v++) {
                if (!only.isEmpty() && !only.contains("," + v + ",")) continue;
                final int vv = v;
                if (hI == 0 && (v >= 2 && v <= 4)) continue;
                double tc = 0, ti = 0;
                StringBuilder sb = new StringBuilder();
                String cs = System.getProperty("cn", "0123"), is = System.getProperty("in", "0123");
                for (int ci = 0; ci < 4; ci++) {
                    if (cs.indexOf('0' + ci) < 0) { sb.append("        -"); continue; }
                    String s = R1Data.CONTAINS[ci];
                    EStr nd = (EStr) R1Data.lit(s);
                    if (contains(v, h, nd, hs) != (EStrs.indexOf(h, nd, 0) >= 0)) throw new AssertionError(V[v] + " " + s);
                    double t = R1Bench.time(() -> contains(vv, h, nd, hs) ? 1 : 0, warm);
                    tc += t;
                    sb.append(String.format(" %8.0f", t));
                }
                sb.append(" |");
                for (int ii = 0; ii < 4; ii++) {
                    if (is.indexOf('0' + ii) < 0) { sb.append("        -"); continue; }
                    String s = R1Data.INDEXES[ii];
                    EStr nd = (EStr) R1Data.lit(s);
                    if (!Structural.equal(indexes(v, h, nd, hs), indexes(0, h, nd, hs))) throw new AssertionError(V[v] + " " + s);
                    double t = R1Bench.time(() -> indexes(vv, h, nd, hs).hashCode() & 1, warm);
                    ti += t;
                    sb.append(String.format(" %8.0f", t));
                }
                System.out.printf("%s %-17s contains %8.0f ns/round  indexes %8.0f ns/round  [%s]%n", names[hI], V[v], tc, ti, sb);
            }
        }
    }
}
