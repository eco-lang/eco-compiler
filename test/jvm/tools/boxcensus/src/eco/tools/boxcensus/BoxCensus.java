package eco.tools.boxcensus;

import java.io.IOException;
import java.io.UncheckedIOException;
import java.lang.instrument.Instrumentation;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.atomic.AtomicLong;
import java.util.concurrent.atomic.AtomicLongArray;

/**
 * The JVM box census (plans/jvm-phase4-01-box-census.md; README.md): a Java agent that counts, exactly
 * and by call site, every primitive box (Int, Float, Char) an eco program makes in generated code, the
 * runtime and the kernels, without any change to them.
 *
 * <p>{@code java -javaagent:eco-box-census.jar=<options> -cp ... eco.program.Main}; options
 * (comma-separated): {@code census=<file>} (the per-site TSV written at exit; default
 * {@code eco-box-census.tsv}), {@code forbid} (a box whose cause is not on the allow-list throws an
 * {@code Error} naming its site), {@code allow=<file>[#section]} (the allow-list for {@code forbid}),
 * {@code limit=<n>} (the box after the n-th throws), {@code stacks=<n>} (every n-th box of a site records
 * the frames above it into {@code <census>.stacks.tsv}; 0, the default, is off), {@code events} (also
 * count the boxed-path calls: {@code Closure.apply*}, {@code Shapes.*}, {@code get(I)}, {@code ListOps}).
 *
 * <p>The counters here are called by the code {@link Rewriter} inserts just before each box: they take
 * the primitive, count it and hand it back unchanged, so the program's own box still happens.
 */
public final class BoxCensus {
    private BoxCensus() {}

    // --- options (set by premain before any instrumented code runs; read through Opt's constants) ---

    static String argCensus = "eco-box-census.tsv";
    static boolean argForbid;
    static long argLimit = -1;
    static int argStacks;
    static boolean argEvents;
    static AllowList allow = AllowList.none();

    /** The options as constants (the JIT folds the tests away). */
    static final class Opt {
        private Opt() {}

        static final long LIMIT = argLimit;
        static final int STACKS = argStacks;
    }

    // --- sites --------------------------------------------------------------------------------------

    /** One counted call site. */
    record Site(int kind, String cause, String cls, String method, int line, String target, String allowedBy) {}

    static final Object LOCK = new Object();
    static final List<Site> SITES = new ArrayList<>();
    static final int CHUNK_BITS = 10;
    static final int CHUNK = 1 << CHUNK_BITS;
    /** Per chunk of sites: count at 2i, allocating at 2i+1. */
    static volatile AtomicLongArray[] chunks = new AtomicLongArray[16];
    static final AtomicLong TOTAL = new AtomicLong();
    static final AtomicLong FORBIDDEN = new AtomicLong();
    static final Map<String, long[]> STACKS = new HashMap<>();
    static final int EVENT = 3;

    static int register(Site s) {
        synchronized (LOCK) {
            int id = SITES.size();
            SITES.add(s);
            int c = id >>> CHUNK_BITS;
            AtomicLongArray[] cs = chunks;
            if (c >= cs.length) {
                cs = java.util.Arrays.copyOf(cs, cs.length * 2);
            }
            if (cs[c] == null) {
                cs[c] = new AtomicLongArray(2 * CHUNK);
            }
            chunks = cs;
            return id;
        }
    }

    private static void note(int site, boolean allocates) {
        AtomicLongArray a = chunks[site >>> CHUNK_BITS];
        int i = (site & (CHUNK - 1)) << 1;
        long n = a.incrementAndGet(i);
        if (allocates) {
            a.incrementAndGet(i + 1);
        }
        if (Opt.STACKS > 0 && (n - 1) % Opt.STACKS == 0) {
            sample(site);
        }
        if (Opt.LIMIT >= 0 && TOTAL.incrementAndGet() > Opt.LIMIT) {
            throw overLimit(site);
        }
    }

    // --- the counters the rewritten code calls (value in, same value out) ----------------------------

    public static long j(long v, int site) {
        note(site, v < -128 || v > 127);
        return v;
    }

    public static double d(double v, int site) {
        note(site, true);
        return v;
    }

    public static int c(int v, int site) {
        note(site, v < 0 || v >= 256);
        return v;
    }

    /** {@code new Long(J)}: always allocates. */
    public static long ja(long v, int site) {
        note(site, true);
        return v;
    }

    /** A box not on the allow-list (forbid mode): counted, then an Error. */
    public static long jf(long v, int site) {
        note(site, v < -128 || v > 127);
        throw forbidden(site);
    }

    public static double df(double v, int site) {
        note(site, true);
        throw forbidden(site);
    }

    public static int cf(int v, int site) {
        note(site, v < 0 || v >= 256);
        throw forbidden(site);
    }

    /** A boxed-path event (option {@code events}). */
    public static void e(int site) {
        AtomicLongArray a = chunks[site >>> CHUNK_BITS];
        a.incrementAndGet((site & (CHUNK - 1)) << 1);
    }

    /** Called just before every {@code Runtime.halt} in eco code: eco programs end that way, which skips shutdown hooks. */
    public static void atExit() {
        dump();
    }

    static String describe(int site) {
        Site s;
        synchronized (LOCK) {
            s = SITES.get(site);
        }
        return Rules.KIND_NAMES[s.kind] + " box at " + s.cls.replace('/', '.') + "." + s.method
                + (s.line > 0 ? ":" + s.line : "") + " (" + s.target + "; cause " + s.cause + ")";
    }

    static Error forbidden(int site) {
        long n = FORBIDDEN.incrementAndGet();
        String msg = "eco box census: forbidden box: " + describe(site) + " -- not on the allow-list";
        if (n == 1) {
            System.err.println(msg);
            System.err.flush();
            dump();
        }
        return new Error(msg);
    }

    static Error overLimit(int site) {
        String msg = "eco box census: more than " + Opt.LIMIT + " boxes (limit=" + Opt.LIMIT + "); the next: " + describe(site);
        if (TOTAL.get() == Opt.LIMIT + 1) {
            System.err.println(msg);
            System.err.flush();
            dump();
        }
        return new Error(msg);
    }

    static void sample(int site) {
        StringBuilder sb = new StringBuilder();
        StackWalker.getInstance().walk(s -> {
            s.filter(f -> !f.getClassName().startsWith("eco.tools.boxcensus.")).limit(5)
                    .forEach(f -> sb.append(f.getClassName()).append('.').append(f.getMethodName()).append(':')
                            .append(f.getLineNumber()).append(" < "));
            return null;
        });
        String key = site + "\t" + sb;
        int w = Opt.STACKS;
        synchronized (LOCK) {
            STACKS.computeIfAbsent(key, k -> new long[1])[0] += w;
        }
    }

    // --- output -------------------------------------------------------------------------------------

    static final String HEADER = "site\tkind\tcause\tclass\tmethod\tline\ttarget\tcount\tallocating\tbytes\tallowed";

    /** Writes the census (and the stacks, when sampled); safe to call more than once. */
    static void dump() {
        synchronized (LOCK) {
            try {
                List<String[]> rows = new ArrayList<>();
                List<long[]> nums = new ArrayList<>();
                AtomicLongArray[] cs = chunks;
                for (int i = 0; i < SITES.size(); i++) {
                    AtomicLongArray a = cs[i >>> CHUNK_BITS];
                    long n = a.get((i & (CHUNK - 1)) << 1);
                    if (n == 0) {
                        continue;
                    }
                    long al = a.get(((i & (CHUNK - 1)) << 1) + 1);
                    Site s = SITES.get(i);
                    rows.add(new String[] {String.valueOf(i), s.kind == EVENT ? "event" : Rules.KIND_NAMES[s.kind], s.cause,
                        s.cls.replace('/', '.'), s.method, String.valueOf(s.line), s.target});
                    nums.add(new long[] {n, al, i});
                }
                Integer[] order = new Integer[rows.size()];
                for (int i = 0; i < order.length; i++) {
                    order[i] = i;
                }
                java.util.Arrays.sort(order, (x, y) -> Long.compare(nums.get(y)[0], nums.get(x)[0]));
                StringBuilder out = new StringBuilder(HEADER).append('\n');
                for (int k : order) {
                    String[] r = rows.get(k);
                    long[] n = nums.get(k);
                    Site s = SITES.get((int) n[2]);
                    out.append(String.join("\t", r)).append('\t').append(n[0]).append('\t').append(n[1]).append('\t')
                            .append(n[1] * 16).append('\t').append(s.allowedBy == null ? "" : s.allowedBy).append('\n');
                }
                write(argCensus, out.toString());
                if (Opt.STACKS > 0) {
                    StringBuilder st = new StringBuilder("site\tframes\tweighted_count\n");
                    for (Map.Entry<String, long[]> e : STACKS.entrySet()) {
                        st.append(e.getKey()).append('\t').append(e.getValue()[0]).append('\n');
                    }
                    write(argCensus + ".stacks.tsv", st.toString());
                }
            } catch (IOException | UncheckedIOException e) {
                System.err.println("eco box census: cannot write " + argCensus + ": " + e);
            }
        }
    }

    private static void write(String file, String text) throws IOException {
        Path p = Path.of(file).toAbsolutePath();
        Path tmp = p.resolveSibling(p.getFileName() + ".tmp" + ProcessHandle.current().pid());
        Files.writeString(tmp, text, StandardCharsets.UTF_8);
        Files.move(tmp, p, StandardCopyOption.REPLACE_EXISTING, StandardCopyOption.ATOMIC_MOVE);
    }

    // --- the agent ----------------------------------------------------------------------------------

    public static void premain(String args, Instrumentation inst) {
        String allowSpec = null;
        if (args != null) {
            for (String a : args.split(",")) {
                if (a.isEmpty()) {
                    continue;
                }
                int eq = a.indexOf('=');
                String k = eq < 0 ? a : a.substring(0, eq);
                String v = eq < 0 ? "" : a.substring(eq + 1);
                switch (k) {
                    case "census" -> argCensus = v;
                    case "forbid" -> {
                        argForbid = true;
                        if (!v.isEmpty()) {
                            allowSpec = v;
                        }
                    }
                    case "allow" -> allowSpec = v;
                    case "limit" -> argLimit = Long.parseLong(v);
                    case "stacks" -> argStacks = Integer.parseInt(v);
                    case "events" -> argEvents = true;
                    default -> throw new IllegalArgumentException("eco box census: unknown option " + a
                            + " (census=FILE, forbid[=ALLOW], allow=FILE[#section], limit=N, stacks=N, events)");
                }
            }
        }
        if (allowSpec != null) {
            try {
                allow = AllowList.load(allowSpec);
            } catch (IOException e) {
                throw new UncheckedIOException("eco box census: cannot read the allow-list " + allowSpec, e);
            }
        }
        Runtime.getRuntime().addShutdownHook(new Thread(BoxCensus::dump, "eco-box-census"));
        inst.addTransformer(new Rewriter(argForbid, allow, argEvents));
    }
}
