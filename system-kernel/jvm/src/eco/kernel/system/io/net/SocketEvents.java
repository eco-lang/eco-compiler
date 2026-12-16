package eco.kernel.system.io.net;

import eco.runtime.platform.EventLoop;
import java.util.ArrayList;
import java.util.EnumMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.ConcurrentLinkedQueue;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.function.Predicate;

/**
 * The queue that carries {@link SocketEvent}s from the reactor to the eco thread (SocketEvents.cpp): posted from any
 * thread, drained on the eco thread by an async source, each event handed to the dispatcher registered for its kind,
 * with the run queue drained after each dispatch that resumed a task. Requested work ({@link #requestWork}) runs
 * first in each drain. An event with no dispatcher has its connection aborted.
 */
public final class SocketEvents {
    private SocketEvents() {}

    private static final ConcurrentLinkedQueue<SocketEvent> QUEUE = new ConcurrentLinkedQueue<>();
    private static final AtomicBoolean WORK_PENDING = new AtomicBoolean();
    private static final Map<SocketEvent.Kind, Predicate<SocketEvent>> DISPATCH =
            new EnumMap<>(SocketEvent.Kind.class);
    private static final List<Runnable> WORK = new ArrayList<>();
    private static boolean registered;

    /**
     * Installs the drain and the stop hook and starts the reactor ({@code ensureSocketEvents}); only the first call
     * does anything. Eco thread.
     */
    public static void ensure() {
        if (registered) {
            return;
        }
        registered = true;
        EventLoop.registerAsyncSource(SocketEvents::drain, SocketEvents::ready);
        EventLoop.addStopHook(() -> NetReactor.instance().closeAll(200));
        NetReactor.instance();
    }

    /** Sets the dispatcher of {@code kind}; it returns whether it resumed a task. Eco thread. */
    public static void setDispatch(SocketEvent.Kind kind, Predicate<SocketEvent> fn) {
        DISPATCH.put(kind, fn);
    }

    /** Queues {@code ev} for the eco thread and wakes it. Any thread. */
    public static void post(SocketEvent ev) {
        QUEUE.add(ev);
        EventLoop.wake();
    }

    /** Asks the next drain to run {@code fn} once ({@code requestSocketWork}); duplicates are run once. Eco thread. */
    public static void requestWork(Runnable fn) {
        if (!WORK.contains(fn)) {
            WORK.add(fn);
        }
        WORK_PENDING.set(true);
        EventLoop.wake();
    }

    private static boolean ready() {
        return !QUEUE.isEmpty() || WORK_PENDING.get();
    }

    private static void drain() {
        if (WORK_PENDING.getAndSet(false)) {
            List<Runnable> todo = new ArrayList<>(WORK);
            WORK.clear();
            for (Runnable fn : todo) {
                fn.run();
            }
        }
        SocketEvent ev;
        while ((ev = QUEUE.poll()) != null) {
            Predicate<SocketEvent> fn = DISPATCH.get(ev.kind);
            if (fn == null) {
                releaseOrphan(ev);
                continue;
            }
            if (fn.test(ev)) {
                EventLoop.drain();
            }
        }
    }

    private static void releaseOrphan(SocketEvent ev) {
        Conn c = ev.conn;
        if (c != null) {
            NetReactor.instance().submit(() -> c.abort(false));
        }
    }
}
