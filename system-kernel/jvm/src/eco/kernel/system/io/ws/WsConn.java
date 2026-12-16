package eco.kernel.system.io.ws;

import eco.kernel.system.io.Errno;
import eco.runtime.LongMap;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.ScheduledFuture;
import java.util.function.Consumer;
import java.util.function.IntConsumer;

/**
 * A connection as the WebSocket protocols drive it: the JVM form of the native {@code Conn}
 * (system-kernel/src/eco-system/Socket/Conn.hpp) over a {@link WsTransport}. It owns the current
 * {@link Protocol}, calls it on the reactor thread only, delivers data only while the protocol wants to read
 * (holding what arrives meanwhile, which a paused codec needs), keeps the per-id deadlines and the close hooks.
 * Every method must be called on the reactor thread.
 */
public final class WsConn {
    /** {@code ConnProtocol}: what runs over the connection. Reactor thread. */
    public interface Protocol {
        default void onOpen(WsConn c) {}

        void onData(WsConn c, byte[] bytes);

        void onEof(WsConn c);

        void onError(WsConn c, int err, String code);

        default void onWritable(WsConn c) {}

        default void onTimer(WsConn c, int timerId) {}

        void onCloseAll(WsConn c);

        boolean wantsRead();
    }

    public static final int TIMER_CONNECT = 0, TIMER_DRAIN = 1, TIMER_IDLE = 2, TIMER_HEADERS = 3,
            TIMER_REQUEST = 4, TIMER_HEARTBEAT = 5, TIMER_PONG = 6, TIMER_CLOSE_HANDSHAKE = 7, MAX_TIMERS = 8;
    public static final long LOW_WATERMARK = 64 * 1024;
    public static final long FACE_DRAIN_MS = 2000;

    public enum Phase { OPEN, DRAINING, CLOSED }

    private final WsTransport t;
    private Protocol protocol;
    private Phase phase = Phase.OPEN;
    private boolean closing;
    private boolean aborted;
    private boolean eofSeen;
    private boolean eofPending;
    private boolean writeEnded;
    private final List<byte[]> held = new ArrayList<>();
    private long outBytes;
    private boolean reachedHigh;
    private long writeSeq;
    /** The writes not yet done, by sequence number, in write order; a write without callback holds {@link #NO_DONE}. */
    private final LongMap<IntConsumer> pendingWrites = new LongMap<>();
    private static final IntConsumer NO_DONE = err -> {};
    private final long[] deadlines = new long[MAX_TIMERS];
    private final ScheduledFuture<?>[] timers = new ScheduledFuture<?>[MAX_TIMERS];
    private final List<Consumer<WsConn>> closeHooks = new ArrayList<>();
    private boolean paused;

    private WsConn(WsTransport t) {
        this.t = t;
    }

    /**
     * Wraps {@code t} (open) with {@code protocol}, which gets {@code onOpen} then {@code leftover}, and starts
     * delivery. Reactor thread.
     */
    public static WsConn open(WsTransport t, Protocol protocol, byte[] leftover) {
        WsConn c = new WsConn(t);
        t.attach(new WsTransport.Receiver() {
            public void onData(byte[] b) {
                WsReactor.submit(() -> c.data(b));
            }

            public void onEof() {
                WsReactor.submit(c::eof);
            }

            public void onError(int errno, String reason) {
                WsReactor.submit(() -> c.error(errno, reason));
            }

            public void onClosed() {
                WsReactor.submit(c::closed);
            }
        });
        c.setProtocol(protocol, leftover);
        return c;
    }

    public WsTransport transport() {
        return t;
    }

    public Protocol protocol() {
        return protocol;
    }

    public Phase phase() {
        return phase;
    }

    public boolean closing() {
        return closing;
    }

    public boolean aborted() {
        return aborted;
    }

    public boolean eofSeen() {
        return eofSeen;
    }

    public boolean writeEnded() {
        return writeEnded;
    }

    public boolean isOpen() {
        return phase == Phase.OPEN && !closing && !aborted;
    }

    /** {@code setProtocol}: installs {@code p}; on an open connection calls onOpen, then the leftover. */
    public void setProtocol(Protocol p, byte[] leftover) {
        protocol = p;
        if (phase != Phase.OPEN || closing || aborted) {
            return;
        }
        p.onOpen(this);
        if (leftover != null && leftover.length > 0 && protocol == p && phase == Phase.OPEN && !closing) {
            p.onData(this, leftover);
        }
        updateInterest();
    }

    private void data(byte[] b) {
        if (phase != Phase.OPEN || closing || aborted) {
            return;
        }
        if (!held.isEmpty() || !protocol.wantsRead()) {
            held.add(b);
            updatePause();
            return;
        }
        protocol.onData(this, b);
        updateInterest();
    }

    private void eof() {
        if (phase != Phase.OPEN || closing || aborted) {
            eofSeen = true;
            return;
        }
        eofSeen = true;
        if (!held.isEmpty()) {
            eofPending = true;
            return;
        }
        protocol.onEof(this);
    }

    private void error(int errno, String reason) {
        if (reason.startsWith("write ")) {
            writeEnded = true;
        }
        if (phase != Phase.OPEN || aborted) {
            return;
        }
        protocol.onError(this, errno, reason);
    }

    private void closed() {
        if (phase == Phase.CLOSED) {
            return;
        }
        boolean wasOpen = phase == Phase.OPEN && !aborted;
        phase = Phase.CLOSED;
        if (wasOpen && !closing) {
            protocol.onCloseAll(this);
        }
        finish();
    }

    private void finish() {
        phase = Phase.CLOSED;
        for (int i = 0; i < MAX_TIMERS; i++) {
            setDeadline(i, 0);
        }
        List<IntConsumer> ws = pendingWrites.values();
        pendingWrites.clear();
        outBytes = 0;
        for (IntConsumer d : ws) {
            d.accept(Errno.ECANCELED);
        }
        List<Consumer<WsConn>> hs = new ArrayList<>(closeHooks);
        closeHooks.clear();
        for (Consumer<WsConn> h : hs) {
            h.accept(this);
        }
    }

    /** {@code write}: {@code done} gets 0 once the transport took the bytes, or an errno. */
    public void write(byte[] bytes, IntConsumer done) {
        if (phase != Phase.OPEN || closing || aborted || writeEnded) {
            if (done != null) {
                done.accept(Errno.ECANCELED);
            }
            return;
        }
        long seq = ++writeSeq;
        int n = bytes.length;
        outBytes += n;
        if (outBytes >= LOW_WATERMARK) {
            reachedHigh = true;
        }
        pendingWrites.put(seq, done != null ? done : NO_DONE);
        t.write(bytes, err -> WsReactor.submit(() -> writeDone(seq, n, err)));
    }

    private void writeDone(long seq, int n, int err) {
        IntConsumer d = pendingWrites.remove(seq);
        if (d == null) {
            return;
        }
        outBytes -= n;
        d.accept(err);
        if (reachedHigh && outBytes < LOW_WATERMARK && phase == Phase.OPEN && !aborted) {
            reachedHigh = false;
            protocol.onWritable(this);
        }
    }

    public long outbound() {
        return outBytes;
    }

    /** {@code updateInterest}: delivers held input while the protocol wants it, then sets the read pause. */
    public void updateInterest() {
        while (!held.isEmpty() && phase == Phase.OPEN && !closing && !aborted && protocol.wantsRead()) {
            byte[] b = held.remove(0);
            protocol.onData(this, b);
        }
        if (held.isEmpty() && eofPending && phase == Phase.OPEN && !closing && !aborted) {
            eofPending = false;
            protocol.onEof(this);
        }
        updatePause();
    }

    private void updatePause() {
        boolean want = phase == Phase.OPEN && !closing && !aborted && held.isEmpty() && protocol.wantsRead();
        if (want == paused) {
            paused = !want;
            t.setReadPaused(paused);
        }
    }

    /** {@code setDeadline}: monotonic ms, 0 or less cancels. */
    public void setDeadline(int timerId, long monoMs) {
        if (timerId < 0 || timerId >= MAX_TIMERS) {
            return;
        }
        if (timers[timerId] != null) {
            timers[timerId].cancel(false);
            timers[timerId] = null;
        }
        deadlines[timerId] = monoMs > 0 ? monoMs : 0;
        if (monoMs > 0 && phase != Phase.CLOSED) {
            long due = monoMs;
            timers[timerId] = WsReactor.at(monoMs, () -> fire(timerId, due));
        }
    }

    public long deadline(int timerId) {
        return timerId < 0 || timerId >= MAX_TIMERS ? 0 : deadlines[timerId];
    }

    private void fire(int id, long due) {
        if (deadlines[id] != due) {
            return;
        }
        deadlines[id] = 0;
        timers[id] = null;
        if (phase != Phase.OPEN || aborted) {
            return;
        }
        protocol.onTimer(this, id);
    }

    /** {@code closeGraceful}. */
    public void closeGraceful(long drainMs) {
        if (phase != Phase.OPEN || closing || aborted) {
            return;
        }
        closing = true;
        phase = Phase.DRAINING;
        held.clear();
        t.closeGraceful(drainMs > 0 ? drainMs : FACE_DRAIN_MS);
    }

    /** {@code abort}: onCloseAll, queued writes fail ECANCELED, close hooks. */
    public void abort() {
        if (aborted || phase == Phase.CLOSED) {
            aborted = true;
            return;
        }
        aborted = true;
        boolean wasOpen = phase == Phase.OPEN;
        if (wasOpen || phase == Phase.DRAINING) {
            protocol.onCloseAll(this);
        }
        t.abort();
        finish();
    }

    public void addCloseHook(Consumer<WsConn> hook) {
        if (phase == Phase.CLOSED) {
            hook.accept(this);
            return;
        }
        closeHooks.add(hook);
    }

    public WsEndpoint local() {
        return t.local();
    }

    public WsEndpoint remote() {
        return t.remote();
    }

    public String alpn() {
        return t.alpn();
    }

    public void setNoDelay(boolean on) {
        t.setNoDelay(on);
    }
}
