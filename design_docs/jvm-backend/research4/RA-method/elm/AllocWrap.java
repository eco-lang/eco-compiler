import java.lang.management.ManagementFactory;

/**
 * Runs a compiled eco program's main class and prints, at its exit (an eco.runtime.EcoMain exit hook), the wall time since the program
 * started (excluding JVM start-up) and the bytes allocated by all threads
 * (com.sun.management.ThreadMXBean.getTotalThreadAllocatedBytes). run-elm-bench.sh runs each program at
 * ITER and 2 x ITER and divides the differences by the calls the extra ITER makes.
 */
public final class AllocWrap {
    private AllocWrap() {}

    public static void main(String[] args) throws Exception {
        com.sun.management.ThreadMXBean mx = (com.sun.management.ThreadMXBean) ManagementFactory.getThreadMXBean();
        long b0 = mx.getTotalThreadAllocatedBytes();
        long t0 = System.nanoTime();
        // eco.runtime.EcoMain ends the process with Runtime.halt (no shutdown hooks); its exit hooks run.
        eco.runtime.EcoMain.addExitHook(() -> {
            long t1 = System.nanoTime();
            long b1 = mx.getTotalThreadAllocatedBytes();
            System.err.println("ALLOCWRAP ns=" + (t1 - t0) + " bytes=" + (b1 - b0));
        });
        Class.forName("eco.program.Main").getMethod("main", String[].class).invoke(null, (Object) args);
    }
}
