package eco.kernel.eco;

import eco.kernel.platform.Task;
import eco.kernel.platform.Tasks;
import eco.runtime.Rt;
import java.lang.management.ManagementFactory;
import java.lang.management.MemoryMXBean;
import java.nio.file.Files;
import java.nio.file.Path;

/**
 * eco/kernel's {@code Eco.GC} (eco-kernel-cpp/src/eco-kernel/GC.cpp): {@code minorGC} and {@code majorGC}
 * return a {@code Task Never String} whose body collects and then succeeds with the collection's report, a
 * JSON object of 25 fields in the native order and format ({@code toJson}, GC.cpp:23-50), which
 * {@code Eco.GC} decodes into a {@code GCReport}.
 *
 * <p>The JVM has no eco heap (E8), so the report is the documented JVM equivalent:
 * <ul>
 *   <li>{@code kind} "minor" / "major", {@code collected} 1, as natively;
 *   <li>{@code majorGC} requests a full collection ({@code System.gc()}); {@code minorGC} requests nothing
 *       (the JVM has no way to ask for a young collection);
 *   <li>{@code totalNs} and {@code gcNs}: the time the request took (0 for a minor);
 *   <li>{@code rssBefore}, {@code rssAfterDiscard}, {@code rssAfter}: VmRSS of /proc/self/status in bytes
 *       (0 where it cannot be read);
 *   <li>{@code oldInUseBefore}/{@code oldInUseAfter}: the Java heap in use (MemoryMXBean) before and after;
 *       {@code oldHighWater}: the largest heap use any report saw; {@code liveAfterMark}: heap in use after a
 *       major, 0 after a minor; {@code releasedBytes}: how much the use fell, never negative;
 *   <li>{@code minorCount}, {@code majorCount}: how many minor / major reports this run made;
 *       {@code majorsRun}: 1 for a major, 0 for a minor;
 *   <li>every other field (sweep, shrink, discard, trim times and sizes, pending bytes, nursery,
 *       {@code trimResult}) 0.
 * </ul>
 * The body runs each time the Task is run, on the eco thread.
 */
public final class GC {
    private GC() {}

    private static long minorCount;
    private static long majorCount;
    private static long highWater;

    /** {@code Eco_Kernel_GC_minorGC : Task Never String}. */
    public static Object minorGC() {
        return Tasks.sync(() -> Task.succeed(Rt.fromJavaString(report(false))));
    }

    /** {@code Eco_Kernel_GC_majorGC : Task Never String}. */
    public static Object majorGC() {
        return Tasks.sync(() -> Task.succeed(Rt.fromJavaString(report(true))));

    }

    /** Runs one collection request and returns its JSON report. */
    static String report(boolean major) {
        MemoryMXBean mem = ManagementFactory.getMemoryMXBean();
        long rssBefore = rss();
        long usedBefore = mem.getHeapMemoryUsage().getUsed();
        long t0 = java.lang.System.nanoTime();
        if (major) {
            java.lang.System.gc();
        }
        long ns = major ? java.lang.System.nanoTime() - t0 : 0;
        long usedAfter = mem.getHeapMemoryUsage().getUsed();
        long rssAfter = rss();
        highWater = Math.max(highWater, Math.max(usedBefore, usedAfter));
        if (major) {
            majorCount++;
        } else {
            minorCount++;
        }
        return "{\"kind\":\"" + (major ? "major" : "minor") + "\",\"collected\":1"
                + ",\"totalNs\":" + ns + ",\"gcNs\":" + ns + ",\"sweepNs\":0"
                + ",\"shrinkNs\":0,\"discardNs\":0,\"trimNs\":0"
                + ",\"rssBefore\":" + rssBefore + ",\"rssAfterDiscard\":" + rssAfter + ",\"rssAfter\":" + rssAfter
                + ",\"oldInUseBefore\":" + usedBefore + ",\"oldInUseAfter\":" + usedAfter
                + ",\"oldPendingBefore\":0,\"oldPendingAfter\":0"
                + ",\"oldHighWater\":" + highWater + ",\"liveAfterMark\":" + (major ? usedAfter : 0)
                + ",\"releasedBytes\":" + Math.max(0, usedBefore - usedAfter) + ",\"shrinkReleasedBytes\":0"
                + ",\"discardedBytes\":0,\"nurseryCommitted\":0"
                + ",\"minorCount\":" + minorCount + ",\"majorCount\":" + majorCount
                + ",\"majorsRun\":" + (major ? 1 : 0)
                + ",\"trimResult\":0}";
    }

    /** The resident set size in bytes from /proc/self/status (VmRSS), or 0. */
    static long rss() {
        try {
            for (String line : Files.readAllLines(Path.of("/proc/self/status"))) {
                if (line.startsWith("VmRSS:")) {
                    String[] parts = line.substring(6).trim().split("\\s+");
                    return Long.parseLong(parts[0]) * 1024;
                }
            }
        } catch (java.io.IOException | RuntimeException e) {
            return 0;
        }
        return 0;
    }
}
