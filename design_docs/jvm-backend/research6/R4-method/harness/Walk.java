package r4;

import eco.runtime.Cons;
import eco.runtime.Empty;
import eco.runtime.Rt;
import eco.runtime.shape.ConsD;
import eco.runtime.shape.ConsJ;
import java.util.Arrays;

/**
 * R4 micro-harness: the generated-code list loops, hand-written in the shapes eco-jvmc emits, over cells.
 * Variants that need chunk classes are in {@link ChunkWalk} (loaded only when used). Usage: Walk VARIANT WARM RUNS;
 * prints the median ms of one "run" (the workload's rounds) and a checksum.
 *
 * Cell variants (run against either runtime; with the prototype on the classpath, `tail` reads go through the
 * patched Cons):
 *   sum-field   1500 x List.sum of a 20,000-Int cons spine: instanceof Cons, checkcast ConsJ, getfield head,
 *               getfield Cons.tail (List_foldl_$_694 as built)
 *   sum-acc     the same with Cons.tail() (the rewrite)
 *   dot-field   160,000 x the 384-Float hand-written dot product over two cons spines (ListOrigin_dot as built:
 *               Rt.getTag == 1, checkcast ConsD, getfield head, checkcast Cons, getfield tail)
 *   dot-acc     the same with tail()
 *   dot-inst    the same with `instanceof Cons` for the tag test and tail() (a list-typed get_tag lowering)
 */
public class Walk {
    static final Object NIL = Empty.INSTANCE;
    static final int M = 20000;
    static final int W = 384;

    static Object cellsJ(long lo, long hi) {
        Object l = NIL;
        for (long i = hi; i >= lo; i--) {
            l = new ConsJ(i, l);
        }
        return l;
    }

    static Object cellsD(double[] a) {
        Object l = NIL;
        for (int i = a.length - 1; i >= 0; i--) {
            l = new ConsD(a[i], l);
        }
        return l;
    }

    static double[] plain() {
        double[] a = new double[W];
        for (int i = 0; i < W; i++) a[i] = i % 5;
        return a;
    }

    static double[] vector() {
        double[] a = new double[W];
        for (int i = 0; i < W; i++) a[i] = i % 7;
        return a;
    }

    static long sumField(Object l) {
        long s = 0;
        for (Object p = l; p instanceof Cons; p = ((Cons) p).tail) {
            s = ((ConsJ) p).head + s;
        }
        return s;
    }

    static long sumAcc(Object l) {
        long s = 0;
        for (Object p = l; p instanceof Cons; p = ((Cons) p).tail()) {
            s = ((ConsJ) p).head + s;
        }
        return s;
    }

    static double dotField(Object xs, Object ys, double acc) {
        while (true) {
            if (Rt.getTag(xs) != 1) return acc;
            double x = ((ConsD) xs).head;
            Object xr = ((Cons) xs).tail;
            if (Rt.getTag(ys) != 1) return acc;
            acc = acc + x * ((ConsD) ys).head;
            ys = ((Cons) ys).tail;
            xs = xr;
        }
    }

    static double dotAcc(Object xs, Object ys, double acc) {
        while (true) {
            if (Rt.getTag(xs) != 1) return acc;
            double x = ((ConsD) xs).head;
            Object xr = ((Cons) xs).tail();
            if (Rt.getTag(ys) != 1) return acc;
            acc = acc + x * ((ConsD) ys).head;
            ys = ((Cons) ys).tail();
            xs = xr;
        }
    }

    static double dotInst(Object xs, Object ys, double acc) {
        while (true) {
            if (!(xs instanceof Cons)) return acc;
            double x = ((ConsD) xs).head;
            Object xr = ((Cons) xs).tail();
            if (!(ys instanceof Cons)) return acc;
            acc = acc + x * ((ConsD) ys).head;
            ys = ((Cons) ys).tail();
            xs = xr;
        }
    }

    interface Job {
        double run();
    }

    static Job cellJob(String v) {
        switch (v) {
            case "sum-field", "sum-acc" -> {
                Object l = cellsJ(1, M);
                boolean acc = v.equals("sum-acc");
                return () -> {
                    long t = 0;
                    for (int r = 0; r < 1500; r++) t += acc ? sumAcc(l) : sumField(l);
                    return t;
                };
            }
            case "dot-field", "dot-acc", "dot-inst" -> {
                Object xs = cellsD(plain());
                Object ys = cellsD(vector());
                return () -> {
                    double t = 0;
                    for (int r = 0; r < 160000; r++) {
                        t = switch (v) {
                            case "dot-field" -> dotField(xs, ys, t);
                            case "dot-acc" -> dotAcc(xs, ys, t);
                            default -> dotInst(xs, ys, t);
                        };
                    }
                    return t;
                };
            }
            default -> {
                return null;
            }
        }
    }

    public static void main(String[] args) {
        String v = args[0];
        int warm = Integer.parseInt(args[1]);
        int runs = Integer.parseInt(args[2]);
        Job j = cellJob(v);
        if (j == null) j = ChunkWalk.job(v);
        if (j == null) throw new IllegalArgumentException(v);
        double check = 0;
        for (int i = 0; i < warm; i++) check = j.run();
        long[] ms = new long[runs];
        for (int i = 0; i < runs; i++) {
            long t0 = System.nanoTime();
            check = j.run();
            ms[i] = (System.nanoTime() - t0) / 1_000_000;
        }
        Arrays.sort(ms);
        System.out.println(v + " median=" + ms[runs / 2] + " min=" + ms[0] + " check=" + (long) check);
    }
}
