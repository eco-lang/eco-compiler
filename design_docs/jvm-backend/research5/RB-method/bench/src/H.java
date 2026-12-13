import java.lang.management.ManagementFactory;
import java.util.Arrays;

/** Tiny benchmark harness: warm-up, several timed runs, median ns/op, allocated bytes/op. */
final class H {
    private H() {}

    interface Op {
        long run();
    }

    static volatile long blackhole;
    static final com.sun.management.ThreadMXBean MX =
            (com.sun.management.ThreadMXBean) ManagementFactory.getThreadMXBean();

    /** Runs {@code op} (which performs {@code opsPerRun} operations) and prints one TSV row. */
    static void measure(String name, long opsPerRun, int warm, int runs, Op op) {
        for (int i = 0; i < warm; i++) {
            blackhole += op.run();
        }
        double[] ns = new double[runs];
        long allocBefore = MX.getCurrentThreadAllocatedBytes();
        for (int i = 0; i < runs; i++) {
            long t0 = System.nanoTime();
            blackhole += op.run();
            ns[i] = (System.nanoTime() - t0) / (double) opsPerRun;
        }
        long alloc = MX.getCurrentThreadAllocatedBytes() - allocBefore;
        Arrays.sort(ns);
        double med = ns[runs / 2];
        System.out.printf("%s\t%.3f\t%.3f\t%.3f\t%.1f%n", name, med, ns[0], ns[runs - 1],
                alloc / (double) (opsPerRun * (long) runs));
    }

    /** A deterministic Elm-source-like ASCII text of {@code n} bytes. */
    static byte[] text(int n) {
        String[] words = {"module", "import", "exposing", "type", "alias", "case", "of", "let", "in", "if",
            "then", "else", "x", "List.map", "String.uncons", "(", ")", "->", "=", "|", "Maybe", "Just",
            "Nothing", "\"str\"", "123", "{", "}", ",", ":", "acc"};
        byte[] b = new byte[n];
        long seed = 42;
        int i = 0;
        while (i < n) {
            seed = seed * 6364136223846793005L + 1442695040888963407L;
            String w = words[(int) ((seed >>> 33) % words.length)];
            for (int k = 0; k < w.length() && i < n; k++) {
                b[i++] = (byte) w.charAt(k);
            }
            if (i < n) {
                b[i++] = (byte) (((seed >>> 20) & 7) == 0 ? '\n' : ' ');
            }
        }
        return b;
    }

    /** {@code count} distinct-object keys of {@code len} ASCII chars; key k and key k+count are equal text. */
    static String[] keys(int count, int len) {
        String[] out = new String[count];
        for (int k = 0; k < count; k++) {
            StringBuilder sb = new StringBuilder();
            sb.append("Compiler.Ty.");
            while (sb.length() < len) {
                sb.append((char) ('a' + (k * 7 + sb.length()) % 26));
            }
            sb.setLength(len);
            out[k] = sb.toString();
        }
        return out;
    }
}
