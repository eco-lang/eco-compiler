import java.lang.management.ManagementFactory;
import java.util.Arrays;

/** Harness (no JMH): time-boxed warm-up, then timed rounds; reports ns per closure call (median and
 *  min over rounds) and bytes allocated per call (ThreadMXBean, median). One configuration per JVM.
 *  usage: java Bench PATTERN VARIANT POLL [warmupMs roundMs rounds] */
public final class Bench {
    static volatile long sink;
    public static void main(String[] a) throws Exception {
        String pat = a[0], var = a[1]; int poll = Integer.parseInt(a[2]);
        long warm = a.length > 3 ? Long.parseLong(a[3]) : 3000, roundMs = a.length > 4 ? Long.parseLong(a[4]) : 400;
        int rounds = a.length > 5 ? Integer.parseInt(a[5]) : 10;
        if (!"0".equals(System.getProperty("pollute"))) Pollute.run();
        Case c = (Case) Class.forName(pat).getMethod("make", String.class, int.class).invoke(null, var, poll);
        if (c == null) { System.out.println("RESULT " + pat + " " + var + " " + poll + " n/a"); return; }
        var tmx = (com.sun.management.ThreadMXBean) ManagementFactory.getThreadMXBean();
        long tid = Thread.currentThread().threadId();
        long chk = 0; for (int i = 0; i < 8; i++) chk = chk * 31 + c.run(i);
        int it = 0; long acc = 0;
        long end = System.nanoTime() + warm * 1_000_000L;
        while (System.nanoTime() < end) { for (int j = 0; j < 16; j++) acc += c.run(it++); }
        double[] ns = new double[rounds], bytes = new double[rounds];
        for (int r = 0; r < rounds; r++) {
            long b0 = tmx.getThreadAllocatedBytes(tid); long t0 = System.nanoTime(); long ops = 0;
            long stop = t0 + roundMs * 1_000_000L; long t1;
            do { for (int j = 0; j < 16; j++) acc += c.run(it++); ops += 16; } while ((t1 = System.nanoTime()) < stop);
            long b1 = tmx.getThreadAllocatedBytes(tid);
            double calls = (double) ops * c.callsPerRun();
            ns[r] = (t1 - t0) / calls; bytes[r] = (b1 - b0) / calls;
        }
        sink = acc;
        double[] sn = ns.clone(); Arrays.sort(sn); double[] sb = bytes.clone(); Arrays.sort(sb);
        System.out.printf("RESULT %s %s %d ns_med=%.3f ns_min=%.3f bytes=%.1f check=%d%n", pat, var, poll, sn[rounds / 2], sn[0], sb[rounds / 2], chk);
    }
}
