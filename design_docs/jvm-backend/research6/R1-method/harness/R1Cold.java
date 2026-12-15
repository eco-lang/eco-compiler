package eco.runtime;

/** Cold-start behaviour: time of each of the first calls in a fresh JVM (contains of an absent 17-unit needle in 1 MiB). */
public final class R1Cold {
    private R1Cold() {}

    public static void main(String[] args) {
        long t0 = System.nanoTime();
        boolean vec = args[0].equals("vec");
        EStr h = R1Data.utf8();
        EStr nd = (EStr) R1Data.lit(R1Data.CONTAINS[3]);
        long t1 = System.nanoTime();
        StringBuilder sb = new StringBuilder();
        long total = 0;
        int[] marks = {1, 2, 3, 10, 100, 1000, 3000};
        int mi = 0;
        long s = System.nanoTime();
        for (int k = 1; k <= 3000; k++) {
            int r = vec ? R1Vec.bytes(h, nd, 0) : EStrs.indexOf(h, nd, 0);
            if (r != -1) throw new AssertionError();
            if (k == marks[mi]) {
                long now = System.nanoTime();
                sb.append(String.format(" calls<=%d: %.2f ms;", k, (now - s) / 1e6));
                mi++;
            }
        }
        System.out.printf("%s setup %.1f ms;%s%n", args[0], (t1 - t0) / 1e6, sb);
    }
}
