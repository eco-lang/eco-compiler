package eco.kernel.system.io.ws;

import eco.runtime.platform.EventLoop;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.ConcurrentLinkedQueue;
import java.util.concurrent.atomic.AtomicInteger;

/**
 * WebSocket results on their way to the eco thread (system-kernel/src/eco-system/WebSocket/WsEvents.{hpp,cpp}):
 * one queue of plain {@link Event}s, posted from any thread, drained on the eco thread by an async source of the
 * event loop that hands each event to the dispatch function of its kind, and runs the requested work first.
 * The JVM has no heap generations, so events are never orphaned by a heap reset.
 */
public final class WsEvents {
    private WsEvents() {}

    public enum Kind { DIALED, UPGRADE_READ, OPENED, OP_DONE, PING_DONE, CLOSED, BODY_NEEDED, BODY_DISPOSE, HANDSHAKE_GONE }

    /** {@code WsEvent}: plain data, built on any thread. */
    public static final class Event {
        public Kind kind = Kind.OP_DONE;
        public long token;
        public long wsId;
        public boolean failed;
        public String code = "";
        public String message = "";
        public WsConn conn;
        public long status;
        public boolean isH2;
        public String method = "", target = "", version = "";
        public List<String[]> headers = new ArrayList<>();
        public WsEndpoint local = WsEndpoint.NONE, remote = WsEndpoint.NONE;
        public boolean isTls;
        public long rtt;
        public int closeCode;
        public byte[] reason = WsFrame.NONE;
        public boolean clean;
        public long bodySeq;
        public boolean bodyText;
        public long pairId;
    }

    /** A dispatch function: returns true to have the drain run the scheduler after it. */
    @FunctionalInterface
    public interface Dispatch {
        boolean dispatch(Event ev);
    }

    private static final ConcurrentLinkedQueue<Event> QUEUE = new ConcurrentLinkedQueue<>();
    private static final AtomicInteger COUNT = new AtomicInteger();
    private static final Dispatch[] DISPATCH = new Dispatch[Kind.values().length];
    private static final List<Runnable> work = new ArrayList<>();
    private static boolean registered;

    /** {@code ensureWsEvents}: registers the drain once. Eco thread. */
    static void ensure() {
        if (registered) {
            return;
        }
        registered = true;
        EventLoop.registerAsyncSource(WsEvents::drain, () -> COUNT.get() > 0 || !work.isEmpty());
    }

    static void setDispatch(Kind k, Dispatch d) {
        DISPATCH[k.ordinal()] = d;
    }

    /** {@code postWsEvent}. Any thread. */
    public static void post(Event ev) {
        QUEUE.add(ev);
        COUNT.incrementAndGet();
        EventLoop.wake();
    }

    /** {@code requestWsWork}: {@code fn} runs once on the drain's next pass. Eco thread. */
    static void requestWork(Runnable fn) {
        if (!work.contains(fn)) {
            work.add(fn);
        }
    }

    /** {@code wsEventsDrain}. Eco thread. */
    static void drain() {
        if (!work.isEmpty()) {
            List<Runnable> w = new ArrayList<>(work);
            work.clear();
            for (Runnable r : w) {
                r.run();
            }
        }
        Event ev;
        while ((ev = QUEUE.poll()) != null) {
            COUNT.decrementAndGet();
            Dispatch d = DISPATCH[ev.kind.ordinal()];
            if (d == null) {
                if (ev.conn != null) {
                    WsConn c = ev.conn;
                    WsReactor.submit(c::abort);
                }
                continue;
            }
            if (d.dispatch(ev)) {
                EventLoop.drain();
            }
        }
    }

    /** Self-tests: forgets queued events, work and the registration (after {@code EventLoop.reset}). */
    public static void resetForTest() {
        QUEUE.clear();
        COUNT.set(0);
        work.clear();
        registered = false;
    }
}
