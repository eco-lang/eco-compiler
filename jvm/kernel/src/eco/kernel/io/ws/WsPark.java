package eco.kernel.io.ws;

import eco.kernel.platform.EventLoop;
import eco.kernel.platform.Resume;
import eco.kernel.platform.Task;
import java.util.HashMap;
import java.util.Map;
import java.util.function.LongPredicate;

/**
 * Parked resumes under tokens, each with its TASK hold: the JVM form of the native {@code Scheduler::parkResume},
 * {@code takePendingResume}, {@code releaseHold(token)} and {@code makeKillHandle} (Core/KillHandle.cpp) as the
 * WebSocket bodies use them. A hold is released by whoever settles the token: the event's dispatch, after the
 * resume, or a kill handle whose cancel function reports the work withdrawn. Eco thread only.
 */
public final class WsPark {
    private WsPark() {}

    private static final Map<Long, Resume> resumes = new HashMap<>();
    private static final Map<Long, EventLoop.Hold> holds = new HashMap<>();
    private static long next = 1;

    /** {@code parkResume}: parks {@code r} under a new token holding a TASK hold. */
    public static long park(Resume r, String why) {
        long t = next++;
        resumes.put(t, r);
        holds.put(t, EventLoop.acquireHold(EventLoop.HoldKind.TASK, why));
        return t;
    }

    /** A token with a hold and no resume (a close-handshake hold, a waiter). */
    public static long hold(EventLoop.HoldKind kind, String why) {
        long t = next++;
        holds.put(t, EventLoop.acquireHold(kind, why));
        return t;
    }

    /** Adopts {@code h} under a new token, released with {@link #release}. */
    public static long adopt(EventLoop.Hold h) {
        long t = next++;
        holds.put(t, h);
        return t;
    }

    /** {@code takePendingResume}: the resume, or null once taken or killed. */
    public static Resume take(long token) {
        return resumes.remove(token);
    }

    /** {@code releaseHold(token)}: idempotent. */
    public static void release(long token) {
        EventLoop.Hold h = holds.remove(token);
        if (h != null) {
            h.release();
        }
    }

    /** {@code makeKillHandle}: takes the resume, then releases the hold if {@code cancel} withdrew the work. */
    public static Runnable killHandle(long token, LongPredicate cancel) {
        return () -> {
            take(token);
            if (cancel != null && cancel.test(token)) {
                release(token);
            }
        };
    }

    /** Resumes {@code r} with {@code task} at once (the bodies' {@code resumeNow}). */
    public static Runnable now(Resume r, Task task) {
        r.resume(task);
        return null;
    }

    /** Resumes the task parked under {@code token} with {@code task}, if not killed; releases the hold after. */
    public static boolean settle(long token, java.util.function.Supplier<Task> task) {
        try {
            Resume r = take(token);
            if (r == null) {
                return false;
            }
            r.resume(task.get());
            return true;
        } finally {
            release(token);
        }
    }

    /** Self-tests. */
    public static void resetForTest() {
        resumes.clear();
        holds.clear();
    }
}
