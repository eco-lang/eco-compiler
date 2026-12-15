package eco.runtime;

import java.util.function.IntSupplier;

/** Per-needle timings of the current kernels on the benchmark inputs. */
public final class R1Bench {
    private R1Bench() {}

    static volatile int sink;

    /** ns per call: median of 9 batches each lasting ~50 ms, after 1.5 s warm-up overall. */
    static double time(IntSupplier f, long warmNanos) {
        long t0 = System.nanoTime();
        int reps = 1;
        while (System.nanoTime() - t0 < warmNanos) {
            for (int i = 0; i < reps; i++) sink += f.getAsInt();
            reps = Math.min(reps * 2, 1 << 20);
        }
        // calibrate a batch to ~40 ms
        long s = System.nanoTime();
        int n = 0;
        while (System.nanoTime() - s < 40_000_000L) { sink += f.getAsInt(); n++; }
        double[] r = new double[9];
        for (int b = 0; b < r.length; b++) {
            long a = System.nanoTime();
            for (int i = 0; i < n; i++) sink += f.getAsInt();
            r[b] = (System.nanoTime() - a) / (double) n;
        }
        java.util.Arrays.sort(r);
        return r[r.length / 2];
    }

    public static void main(String[] args) {
        long warm = Long.parseLong(System.getProperty("warm", "1500")) * 1_000_000L;
        Object[] hays = {R1Data.flat(), R1Data.utf8(), R1Data.rope()};
        String[] names = {"flat", "utf8", "rope"};
        for (int h = 0; h < 3; h++) {
            Object hay = hays[h];
            double tot = 0;
            for (String nd : R1Data.CONTAINS) {
                Object n = R1Data.lit(nd);
                double t = time(() -> eco.kernel.elm.String.contains(n, hay) == Boolean.TRUE ? 1 : 0, warm);
                tot += t;
                System.out.printf("contains %-5s %-18s %10.0f ns%n", names[h], nd, t);
            }
            System.out.printf("contains %-5s ROUND              %10.0f ns%n", names[h], tot);
            tot = 0;
            for (String nd : R1Data.INDEXES) {
                Object n = R1Data.lit(nd);
                double t = time(() -> eco.kernel.elm.String.indexes(n, hay).hashCode() & 1, warm);
                tot += t;
                System.out.printf("indexes  %-5s %-18s %10.0f ns%n", names[h], nd, t);
            }
            System.out.printf("indexes  %-5s ROUND              %10.0f ns%n", names[h], tot);
        }
    }
}
