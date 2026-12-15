package r4;

import eco.runtime.Chunks;
import eco.runtime.Cons;
import eco.runtime.Empty;
import eco.runtime.ListOps;
import eco.runtime.Rt;
import eco.runtime.shape.ChunkD;
import eco.runtime.shape.ChunkJ;
import eco.runtime.shape.ConsD;
import eco.runtime.shape.ConsJ;

/**
 * R4: chunk variants of {@link Walk} (need the prototype runtime first on the classpath).
 *
 *   sum-chunk-acc    1500 x List.sum of a 20,000-Int chunk through the stage-1 loop (tail(): a view per element)
 *   sum-chunk-tmpl   the same through a stage-2 template loop (a ChunkJ run summed as an array)
 *   sum-cells-tmpl   the stage-2 template loop over a cons spine (its cost on cells)
 *   dot-chunk-acc    list-walk-take's dot product, xs a 384-Float chunk, ys cells: Rt.getTag + tail() (a view per step)
 *   dot-chunk-cursor the same with an EcoListCursor-style (node, idx) cursor for both lists
 *   dot-cells-cursor the cursor loop over two cons spines (its cost on cells)
 *   td-stage2        list-take-drop: sum (take h chunked) / sum (drop h cells), Chunks.take/drop, template sum
 *   td-stage2-cc     the same with `cells` also a chunk (what a JVM scratch-stack build of foldl-cons would give)
 *   rev-stage2       list-reverse: reverse (input r), then x + sum rest (template sum)
 *   app-stage2       list-append: sum (chunked ++ cells) / sum (cells ++ chunked) (template sum)
 *   foldr-stage2     list-foldr: foldr step 7 (input r), runs bulk-copied into the heads buffer
 *   foldr-cells      the same loop as built today (every element added one at a time) for comparison
 */
final class ChunkWalk {
    private ChunkWalk() {}

    static final Object NIL = Empty.INSTANCE;
    static final int M = 20000;
    static final int H = M / 2;

    static long sumTmpl(Object l) {
        long s = 0;
        Object p = l;
        while (p instanceof Cons c) {
            if (c instanceof ChunkJ ch) {
                long[] a = ch.a;
                for (int i = ch.off, e = ch.end; i < e; i++) {
                    s = a[i] + s;
                }
                p = ch.next;
            } else {
                s = ((ConsJ) c).head + s;
                p = c.tail;
            }
        }
        return s;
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

    /** The dot loop over (node, idx) cursors: idx > 0 only inside a ChunkD's run; no view is made. */
    static double dotCursor(Object xs, Object ys, double acc) {
        Object xn = xs, yn = ys;
        int xi = 0, yi = 0;
        while (true) {
            if (!(xn instanceof Cons xc)) return acc;
            double x;
            ChunkD xd = xc instanceof ChunkD d ? d : null;
            if (xd != null) {
                x = xd.a[xd.off + xi];
                if (xd.off + xi + 1 < xd.end) {
                    xi++;
                } else {
                    xn = xd.next;
                    xi = 0;
                }
            } else {
                x = ((ConsD) xc).head;
                xn = xc.tail;
            }
            if (!(yn instanceof Cons yc)) return acc;
            double y;
            ChunkD yd = yc instanceof ChunkD d ? d : null;
            if (yd != null) {
                y = yd.a[yd.off + yi];
                if (yd.off + yi + 1 < yd.end) {
                    yi++;
                } else {
                    yn = yd.next;
                    yi = 0;
                }
            } else {
                y = ((ConsD) yc).head;
                yn = yc.tail;
            }
            acc = acc + x * y;
        }
    }

    static long step(long x, long acc) {
        return Math.floorMod(acc * 31 + x, 1000003L);
    }

    /** foldr as eco-jvmc's inline template does today: heads added one by one to a growing long[], folded back. */
    static long foldrCells(Object l, long acc) {
        long[] b = new long[10];
        int n = 0;
        for (Object p = l; p instanceof Cons c; p = c.tail()) {
            if (n == b.length) b = java.util.Arrays.copyOf(b, n + (n >> 1) + 1);
            b[n++] = ((ConsJ) c).head;
        }
        long a = acc;
        for (int i = n - 1; i >= 0; i--) a = step(b[i], a);
        return a;
    }

    /** Stage 2: a single chunk run ending the list is folded straight from its backing; runs are bulk-copied. */
    static long foldrStage2(Object l, long acc) {
        if (l instanceof ChunkJ ch && ch.next == NIL) {
            long a = acc;
            for (int i = ch.end - 1; i >= ch.off; i--) a = step(ch.a[i], a);
            return a;
        }
        long[] b = new long[16];
        int n = 0;
        Object p = l;
        while (p instanceof Cons c) {
            if (c instanceof ChunkJ ch) {
                int r = ch.end - ch.off;
                if (n + r > b.length) b = java.util.Arrays.copyOf(b, Math.max(2 * b.length, n + r));
                System.arraycopy(ch.a, ch.off, b, n, r);
                n += r;
                p = ch.next;
            } else {
                if (n == b.length) b = java.util.Arrays.copyOf(b, 2 * n);
                b[n++] = ((ConsJ) c).head;
                p = c.tail;
            }
        }
        long a = acc;
        for (int i = n - 1; i >= 0; i--) a = step(b[i], a);
        return a;
    }

    static Object cellsJ(long lo, long hi) {
        Object l = NIL;
        for (long i = hi; i >= lo; i--) l = new ConsJ(i, l);
        return l;
    }

    static Object downChunk() {
        long[] a = new long[M];
        for (int i = 0; i < M; i++) a[i] = M - i;
        return new ChunkJ(a, 0, M, NIL);
    }

    static Walk.Job job(String v) {
        Object chunked = Chunks.range(1, M);
        Object cells = cellsJ(1, M);
        // `cells` in the benchmark is m .. 1
        Object down = NIL;
        for (long i = 1; i <= M; i++) down = new ConsJ(i, down);
        final Object cellsDown = down;
        switch (v) {
            case "sum-chunk-acc":
                return () -> { long t = 0; for (int r = 0; r < 1500; r++) t += Walk.sumAcc(chunked); return t; };
            case "sum-chunk-tmpl":
                return () -> { long t = 0; for (int r = 0; r < 1500; r++) t += sumTmpl(chunked); return t; };
            case "sum-cells-tmpl":
                return () -> { long t = 0; for (int r = 0; r < 1500; r++) t += sumTmpl(cells); return t; };
            case "dot-chunk-acc", "dot-chunk-cursor", "dot-cells-cursor": {
                double[] pa = Walk.plain();
                Object xs = v.equals("dot-cells-cursor") ? Walk.cellsD(pa) : new ChunkD(pa, 0, pa.length, NIL);
                Object ys = Walk.cellsD(Walk.vector());
                boolean cur = !v.equals("dot-chunk-acc");
                return () -> {
                    double t = 0;
                    for (int r = 0; r < 160000; r++) t = cur ? dotCursor(xs, ys, t) : dotAcc(xs, ys, t);
                    return t;
                };
            }
            case "td-stage2", "td-stage2-cc": {
                Object in2 = v.equals("td-stage2-cc") ? downChunk() : cellsDown;
                return () -> {
                    long t = 0;
                    for (int r = 1; r <= 1500; r++) {
                        t += r % 2 == 0 ? sumTmpl(ListOps.take(H, chunked)) : sumTmpl(ListOps.drop(H, in2));
                    }
                    return t;
                };
            }
            case "rev-stage2":
                return () -> {
                    long t = 0;
                    for (int r = 1; r <= 900; r++) {
                        Object rv = ListOps.reverse(r % 2 == 0 ? chunked : cellsDown);
                        Cons c = (Cons) rv;
                        t += ((ConsJ) c).head + sumTmpl(c.tail());
                    }
                    return t;
                };
            case "app-stage2":
                return () -> {
                    long t = 0;
                    for (int r = 1; r <= 500; r++) {
                        t += sumTmpl(r % 2 == 0 ? Rt.listAppend(chunked, cellsDown) : Rt.listAppend(cellsDown, chunked));
                    }
                    return t;
                };
            case "foldr-stage2", "foldr-cells": {
                boolean s2 = v.equals("foldr-stage2");
                return () -> {
                    long t = 0;
                    for (int r = 1; r <= 800; r++) {
                        Object in = r % 2 == 0 ? chunked : cellsDown;
                        t += s2 ? foldrStage2(in, 7) : foldrCells(in, 7);
                    }
                    return t;
                };
            }
            default:
                return null;
        }
    }
}
