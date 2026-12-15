package r4;

import eco.kernel.eco.ValueHash;
import eco.runtime.Cons;
import eco.runtime.Empty;
import eco.runtime.ListOps;
import eco.runtime.Printer;
import eco.runtime.Rt;
import eco.runtime.Structural;
import eco.runtime.shape.ChunkD;
import eco.runtime.shape.ChunkJ;
import eco.runtime.shape.ConsD;
import eco.runtime.shape.ConsJ;
import eco.runtime.shape.ConsO;
import java.util.ArrayList;
import java.util.List;
import java.util.Random;

/**
 * R4: randomized cons/chunk equivalence. Each case is a random Int (or Float) sequence built twice: as plain
 * cells, and as a random spine mixing cells, chunk views (random offsets into larger backings, random run
 * splits), boxed ConsO cells and partly walked views. Every observer must agree on the two, and every list op
 * must give the reference sequence. Usage: Equiv SEED CASES. Exits 1 on the first mismatch.
 */
public final class Equiv {
    static final Object NIL = Empty.INSTANCE;
    static Random rnd;

    static Object cells(List<Long> xs, boolean f) {
        Object l = NIL;
        for (int i = xs.size() - 1; i >= 0; i--) {
            l = f ? new ConsD(xs.get(i), l) : new ConsJ(xs.get(i), l);
        }
        return l;
    }

    /** A random mixed spine for xs[from, to) followed by tail. */
    static Object mixed(List<Long> xs, int from, int to, Object tail, boolean f) {
        Object l = tail;
        int i = to;
        while (i > from) {
            int r = 1 + rnd.nextInt(Math.min(40, i - from));
            int lo = i - r;
            switch (rnd.nextInt(4)) {
                case 0 -> { // a chunk view inside a larger backing
                    int pre = rnd.nextInt(5), post = rnd.nextInt(5);
                    if (f) {
                        double[] a = new double[pre + r + post];
                        for (int k = 0; k < r; k++) a[pre + k] = xs.get(lo + k);
                        l = new ChunkD(a, pre, pre + r, l);
                    } else {
                        long[] a = new long[pre + r + post];
                        for (int k = 0; k < r; k++) a[pre + k] = xs.get(lo + k);
                        l = new ChunkJ(a, pre, pre + r, l);
                    }
                }
                case 1 -> { // boxed cells (polymorphic code's ConsO)
                    for (int k = i - 1; k >= lo; k--) l = new ConsO(f ? (Object) Double.valueOf(xs.get(k)) : (Object) xs.get(k), l);
                }
                case 2 -> { // a chunk, then reach into it with tail() a few times (memoised views in memo mode)
                    long[] a = new long[r];
                    double[] d = new double[r];
                    for (int k = 0; k < r; k++) { a[k] = xs.get(lo + k); d[k] = xs.get(lo + k); }
                    Object v = f ? new ChunkD(d, 0, r, l) : new ChunkJ(a, 0, r, l);
                    int steps = rnd.nextInt(r);
                    Object w = v;
                    for (int k = 0; k < steps; k++) w = ((Cons) w).tail();
                    l = v; // the walk only warms memo caches
                    if (rnd.nextBoolean() && steps > 0) { // or keep the suffix view: prepend the skipped part as cells
                        Object t = w;
                        for (int k = lo + steps - 1; k >= lo; k--) t = f ? new ConsD(xs.get(k), t) : new ConsJ(xs.get(k), t);
                        l = t;
                    }
                }
                default -> {
                    for (int k = i - 1; k >= lo; k--) l = f ? new ConsD(xs.get(k), l) : new ConsJ(xs.get(k), l);
                }
            }
            i = lo;
        }
        return l;
    }

    static List<Long> seq(Object l) {
        List<Long> r = new ArrayList<>();
        for (Object p = l; p instanceof Cons c; p = c.tail()) {
            Object h = c.head();
            r.add(h instanceof Double d ? (long) d.doubleValue() : (Long) h);
        }
        return r;
    }

    static void check(boolean ok, String what, long seed, int n) {
        if (!ok) {
            System.out.println("MISMATCH " + what + " seed=" + seed + " case=" + n);
            System.exit(1);
        }
    }

    public static void main(String[] args) {
        long seed = Long.parseLong(args[0]);
        int cases = Integer.parseInt(args[1]);
        rnd = new Random(seed);
        int checks = 0;
        for (int n = 0; n < cases; n++) {
            boolean f = rnd.nextInt(3) == 0;
            int len = rnd.nextInt(8) == 0 ? rnd.nextInt(3000) : rnd.nextInt(60);
            List<Long> xs = new ArrayList<>();
            for (int i = 0; i < len; i++) xs.add((long) rnd.nextInt(50) - 10);
            Object a = cells(xs, f);
            Object b = mixed(xs, 0, len, NIL, f);
            check(seq(b).equals(xs), "sequence", seed, n);
            check(Structural.equal(a, b) && Structural.equal(b, a), "equal", seed, n);
            check(Structural.cmp(a, b) == 0 && Structural.cmp(b, a) == 0, "cmp", seed, n);
            check(Printer.toStringUntyped(a).equals(Printer.toStringUntyped(b)), "print", seed, n);
            check(ValueHash.hash(a) == ValueHash.hash(b), "hash", seed, n);
            check(ListOps.length(b) == len, "length", seed, n);
            long k = rnd.nextInt(len + 3) - 1;
            int kk = (int) Math.max(0, Math.min(k, len));
            check(seq(ListOps.take(k, b)).equals(xs.subList(0, kk)), "take", seed, n);
            check(seq(ListOps.drop(k, b)).equals(xs.subList(kk, len)), "drop", seed, n);
            List<Long> rev = new ArrayList<>(xs);
            java.util.Collections.reverse(rev);
            check(seq(ListOps.reverse(b)).equals(rev), "reverse", seed, n);
            Object c = mixed(xs, 0, len, NIL, f);
            List<Long> app = new ArrayList<>(xs);
            app.addAll(xs);
            check(seq(Rt.listAppend(b, c)).equals(app), "append", seed, n);
            // a strictly smaller list compares LT
            if (len > 0) {
                List<Long> ys = new ArrayList<>(xs);
                ys.set(ys.size() - 1, ys.get(ys.size() - 1) + 1);
                Object d = mixed(ys, 0, len, NIL, f);
                check(!Structural.equal(b, d) && Structural.cmp(b, d) < 0 && Structural.cmp(d, b) > 0, "cmp-lt", seed, n);
            }
            // sharing: take at or past the length returns the list itself
            check(ListOps.take(len + 1, b) == b || len == 0, "take-identity", seed, n);
            checks += 13;
        }
        System.out.println("ok " + cases + " cases, " + checks + " checks, seed " + seed);
    }
}
