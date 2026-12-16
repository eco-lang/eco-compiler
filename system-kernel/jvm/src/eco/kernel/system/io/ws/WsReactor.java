package eco.kernel.system.io.ws;

import java.util.concurrent.ScheduledFuture;
import java.util.concurrent.ScheduledThreadPoolExecutor;
import java.util.concurrent.TimeUnit;

/**
 * The WebSocket "reactor" thread: the JVM stand-in for the native {@code IoReactor} thread on which every
 * WebSocket protocol object (codec, handshake protocols, connection drivers) runs. Commands run one at a time in
 * submission order, so the protocol state needs no lock, as natively; transports deliver their IO by submitting
 * here. It never touches Elm values (E4): results leave as {@link WsEvents.Event}s and channel results.
 */
public final class WsReactor {
    private WsReactor() {}

    private static final long T0 = java.lang.System.nanoTime();

    private static final ScheduledThreadPoolExecutor EXEC;

    private static volatile Thread thread;

    static {
        EXEC = new ScheduledThreadPoolExecutor(1, r -> {
            Thread t = new Thread(r, "eco-ws-reactor");
            t.setDaemon(true);
            thread = t;
            return t;
        });
        EXEC.setRemoveOnCancelPolicy(true);
    }

    /** Runs {@code r} on the reactor thread after the commands already submitted. Any thread. */
    public static void submit(Runnable r) {
        EXEC.execute(() -> run(r));
    }

    private static void run(Runnable r) {
        try {
            r.run();
        } catch (RuntimeException | Error e) {
            // A defect in the protocol code: report it as natively (reportFatal) and end the program.
            java.lang.System.err.println("eco: internal error on the WebSocket thread: " + e);
            e.printStackTrace();
            java.lang.System.err.flush();
            Runtime.getRuntime().halt(3);
        }
    }

    /** The reactor's monotonic clock in milliseconds ({@code IoReactor::nowMs}). */
    public static long nowMs() {
        return (java.lang.System.nanoTime() - T0) / 1_000_000L + 1;
    }

    /** Runs {@code r} on the reactor at monotonic time {@code monoMs} (at once if passed); cancellable. */
    public static ScheduledFuture<?> at(long monoMs, Runnable r) {
        long delay = Math.max(0, monoMs - nowMs());
        return EXEC.schedule(() -> run(r), delay, TimeUnit.MILLISECONDS);
    }

    /** Whether the calling thread is the reactor thread. */
    public static boolean onReactor() {
        return Thread.currentThread() == thread;
    }
}
