import eco.runtime.EStr;
import eco.runtime.EStrs;
import eco.runtime.Empty;
import eco.runtime.Shapes;
import java.lang.management.ManagementFactory;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;

/**
 * RB §B1 re-run on the real eco.runtime.EStr/ERope/EStrs (plans/jvm-phase5-01-string-library.md
 * step 4). Rows: unit at index; the lexer step uncons (dropLeft i s) unfused (slice + uncons kernel
 * shape: Just (Tuple2 c rest)) and fused (charFrom/restFrom, H9), with the rest kept local or
 * escaping; equality/compare of 20-char keys; the raw CRC32C hash computed (uncached) and cached;
 * FNV-1a 64; append 10+10. "mono" sees only ASCII flat Strings; "mixed" first pollutes every
 * profile with char-form, rope and slice inputs (RB §B). TSV: name, median, min, max ns/op, B/op.
 *
 * Build and run: see run.sh next to this file.
 */
public final class EStrBench {
    private EStrBench() {}

    static volatile long blackhole;
    static final com.sun.management.ThreadMXBean MX =
            (com.sun.management.ThreadMXBean) ManagementFactory.getThreadMXBean();

    interface Op {
        long run();
    }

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
        System.out.printf("%s\t%.3f\t%.3f\t%.3f\t%.1f%n", name, ns[runs / 2], ns[0], ns[runs - 1],
                alloc / (double) (opsPerRun * (long) runs));
    }

    /** RB's H.text: a deterministic Elm-source-like ASCII text of n bytes. */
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

    static String[] keys(int count, int len) {
        String[] out = new String[count];
        for (int k = 0; k < count; k++) {
            StringBuilder sb = new StringBuilder("Compiler.Ty.");
            while (sb.length() < len) {
                sb.append((char) ('a' + (k * 7 + sb.length()) % 26));
            }
            sb.setLength(len);
            out[k] = sb.toString();
        }
        return out;
    }

    // ---- the operations, as kernels and generated code would call them -----------------------

    /** elm/core dropLeft: {@code if n < 1 then s else slice n (length s) s}. */
    static Object dropLeft(long n, Object s) {
        return n < 1 ? s : EStrs.slice(n, EStrs.length(s), s);
    }

    /** The String.uncons kernel's shape: Nothing, or Just (Tuple2 c rest). */
    static Object uncons(Object s) {
        int c = EStrs.unconsChar(s);
        if (c < 0) {
            return Empty.INSTANCE;
        }
        return Shapes.custom(0, new Object[] {Shapes.tuple2CO(c, EStrs.unconsRest(s))});
    }

    static long idx(Object s, int n) {
        long sum = 0;
        for (int i = 0; i < n; i++) {
            sum += EStrs.unitAt(s, i);
        }
        return sum;
    }

    static long unc(Object s, int n) {
        long sum = 0;
        for (int i = 0; i < n; i++) {
            Object r = uncons(dropLeft(i, s));
            if (r != Empty.INSTANCE) {
                eco.runtime.Tuple2 t = (eco.runtime.Tuple2) ((eco.runtime.Custom) r).get(0);
                sum += t.getChar(0) + EStrs.length(t.get(1));
            }
        }
        return sum;
    }

    static long fused(Object s, int n) {
        long sum = 0;
        for (int i = 0; i < n; i++) {
            int c = EStrs.charFrom(i, s);
            if (c >= 0) {
                sum += c + EStrs.length(EStrs.restFrom(i, s));
            }
        }
        return sum;
    }

    static long fusedEsc(Object s, int n, Object[] sink) {
        long sum = 0;
        for (int i = 0; i < n; i++) {
            int c = EStrs.charFrom(i, s);
            if (c >= 0) {
                Object rest = EStrs.restFrom(i, s);
                sink[i & 1023] = rest;
                sum += c;
            }
        }
        return sum;
    }

    static long eq(Object[] a, Object[] b) {
        long n = 0;
        for (int i = 0; i < a.length; i++) {
            if (EStrs.equal(a[i], b[i])) {
                n++;
            }
        }
        return n;
    }

    static long cmp(Object[] a, Object[] b) {
        long n = 0;
        for (int i = 0; i < a.length; i++) {
            n += EStrs.compare(a[i], b[i]);
        }
        return n;
    }

    static long fnv(Object[] a) {
        long h = 0;
        for (Object o : a) {
            h += EStrs.fnv1a64(0xcbf29ce484222325L ^ 7, o);
        }
        return h;
    }

    static long crc(Object[] a) {
        long h = 0;
        for (Object o : a) {
            h += EStrs.crcUpdate(EStrs.RAW_EMPTY, o);
        }
        return h;
    }

    static long hashCached(Object[] a) {
        long h = 0;
        for (Object o : a) {
            h += EStrs.hash(o);
        }
        return h;
    }

    static long app(Object[] a, Object[] b, Object[] sink) {
        long n = 0;
        for (int i = 0; i < a.length; i++) {
            Object r = EStrs.append(a[i], b[i]);
            sink[i] = r;
            n += EStrs.length(r);
        }
        return n;
    }

    static Object[] conv(String[] s, boolean wide) {
        Object[] o = new Object[s.length];
        for (int i = 0; i < s.length; i++) {
            o[i] = wide ? EStrs.ownUnits(s[i].toCharArray(), 0, s[i].length()) : EStrs.fromJava(s[i]);
        }
        return o;
    }

    public static void main(String[] args) {
        String mode = args.length > 0 ? args[0] : "mono";
        String only = args.length > 1 ? args[1] : "all";
        int textLen = Integer.getInteger("textLen", 200_000);
        String text = new String(text(textLen), StandardCharsets.ISO_8859_1);
        Object s = EStrs.fromJava(text);
        int n = textLen;
        String[] k1 = keys(1024, 20);
        String[] k2 = keys(1024, 20);
        String[] k3 = new String[1024];
        for (int i = 0; i < 1024; i++) {
            k3[i] = k2[i].substring(0, 19) + (char) (k2[i].charAt(19) + 1);
        }
        Object[] a = conv(k1, false);
        Object[] b = conv(k2, false);
        Object[] c = conv(k3, false);
        String[] h1 = new String[1024];
        String[] h2 = new String[1024];
        for (int i = 0; i < 1024; i++) {
            h1[i] = k1[i].substring(0, 10);
            h2[i] = k2[i].substring(10);
        }
        Object[] p = conv(h1, false);
        Object[] q = conv(h2, false);
        Object[] sink = new Object[1024];
        String tag = "EStr/" + mode;
        if (mode.equals("mixed")) {
            String wtext = text.substring(0, 20_000) + "λ" + text.substring(20_001, 40_000);
            String[] w1 = new String[1024];
            String[] w2 = new String[1024];
            for (int i = 0; i < 1024; i++) {
                w1[i] = k1[i].substring(0, 19) + "λ";
                w2[i] = k2[i].substring(0, 19) + "λ";
            }
            Object[] wa = conv(w1, true);
            Object[] wb = conv(w2, true);
            for (int rep = 0; rep < 30; rep++) {
                Object ws = EStrs.fromJava(wtext);
                Object rs = EStrs.append(EStrs.fromJava(text.substring(0, 20_000)), EStrs.fromJava(wtext.substring(20_000)));
                Object rs2 = EStrs.append(EStrs.fromJava(text.substring(0, 20_000)), EStrs.fromJava(text.substring(20_000, 40_000)));
                Object sl = EStrs.restFrom(0, EStrs.fromJava("#" + wtext));
                Object[] ra = new Object[1024];
                Object[] rb = new Object[1024];
                for (int i = 0; i < 1024; i++) {
                    // short ropes through the package-private path are not reachable here; long ones are
                    ra[i] = EStrs.append(EStrs.fromJava(h1[i].repeat(60)), EStrs.fromJava(h2[i].repeat(60)));
                    rb[i] = EStrs.append(EStrs.fromJava(h1[i].repeat(60)), EStrs.ownUnits(w2[i].toCharArray(), 0, 20));
                }
                for (Object x : new Object[] {ws, rs, rs2, sl, s}) {
                    blackhole += idx(x, 40_000) + unc(x, 4_000) + fused(x, 4_000) + fusedEsc(x, 4_000, sink);
                }
                for (Object[][] pr : new Object[][][] {{wa, wb}, {ra, rb}, {a, b}, {ra, b}, {wa, b}}) {
                    blackhole += eq(pr[0], pr[1]) + cmp(pr[0], pr[1]) + fnv(pr[0]) + crc(pr[0]) + hashCached(pr[0])
                            + app(pr[0], pr[1], sink);
                }
            }
        }
        if (only.equals("all") || only.equals("idx")) {
            measure(tag + "\tidx", n, 20, 15, () -> idx(s, n));
        }
        if (only.equals("all") || only.equals("unc")) {
            measure(tag + "\tunc", n, 20, 15, () -> unc(s, n));
            measure(tag + "\tfused", n, 20, 15, () -> fused(s, n));
            measure(tag + "\tfusedEsc", n, 20, 15, () -> fusedEsc(s, n, sink));
        }
        if (only.equals("all") || only.equals("small")) {
            int reps = 200;
            long ops = 1024L * reps;
            measure(tag + "\teq20", ops, 20, 15, () -> {
                long r = 0;
                for (int i = 0; i < reps; i++) {
                    r += eq(a, b);
                }
                return r;
            });
            measure(tag + "\tcmp20", ops, 20, 15, () -> {
                long r = 0;
                for (int i = 0; i < reps; i++) {
                    r += cmp(b, c);
                }
                return r;
            });
            measure(tag + "\tfnv20", ops, 20, 15, () -> {
                long r = 0;
                for (int i = 0; i < reps; i++) {
                    r += fnv(a);
                }
                return r;
            });
            measure(tag + "\tcrc20", ops, 20, 15, () -> {
                long r = 0;
                for (int i = 0; i < reps; i++) {
                    r += crc(a);
                }
                return r;
            });
            measure(tag + "\thash20cached", ops, 20, 15, () -> {
                long r = 0;
                for (int i = 0; i < reps; i++) {
                    r += hashCached(a);
                }
                return r;
            });
            measure(tag + "\tapp10+10", ops, 20, 15, () -> {
                long r = 0;
                for (int i = 0; i < reps; i++) {
                    r += app(p, q, sink);
                }
                return r;
            });
        }
    }
}
