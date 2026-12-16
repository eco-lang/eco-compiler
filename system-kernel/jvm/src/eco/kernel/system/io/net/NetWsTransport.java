package eco.kernel.system.io.net;

import eco.kernel.system.io.ws.WsEndpoint;
import eco.kernel.system.io.ws.WsTransport;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.function.IntConsumer;

/**
 * A {@link Conn} handed to WebSocket code as a {@link WsTransport} (design_docs/jvm-backend/kernels-and-platform.md §4.2
 * §1, §3, §4): the protocol that replaces a connection's faces after {@link #takeOverForUpgrade} (native
 * WebSocket.cpp:322-375, the {@code UpgradeReadProtocol} hand-off) or that a dial installs ({@link #connect}).
 * Inbound bytes go to the attached {@link WsTransport.Receiver} on the reactor thread, one call at a time and in
 * order, only while attached and not paused (demand-driven, as the native protocols); {@code onClosed} is reported
 * once, when the connection's channel closes. Every {@link WsTransport} method may be called from any thread.
 */
public final class NetWsTransport implements WsTransport, ConnProtocol {
    private final Conn conn;
    private final WsEndpoint local, remote;
    private final SocketEvent.TlsInfo tls;
    private Receiver receiver;
    private boolean paused;
    private boolean closed;
    private boolean closedReported;

    private NetWsTransport(Conn conn, SocketEvent.Endpoint local, SocketEvent.Endpoint remote,
            SocketEvent.TlsInfo tls) {
        this.conn = conn;
        this.local = new WsEndpoint(local.kind(), local.text(), local.port());
        this.remote = new WsEndpoint(remote.kind(), remote.text(), remote.port());
        this.tls = tls;
    }

    private static NetReactor reactor() {
        return NetReactor.instance();
    }

    /** Installs the transport as {@code conn}'s protocol. Reactor thread. */
    private void install(byte[] leftover) {
        conn.addCloseHook(c -> {
            closed = true;
            reportClosed();
        });
        conn.setProtocol(this, leftover);
    }

    private void reportClosed() {
        if (closed && receiver != null && !closedReported) {
            closedReported = true;
            receiver.onClosed();
        }
    }

    // --- §3: take-over of an accepted Socket.Connection ---------------------------------------------------

    /** The outcome of {@link #takeOverForUpgrade}. */
    public sealed interface TakeOver {}

    /** Unknown id, not open, closing, aborted or write side ended. */
    public record Gone() implements TakeOver {}

    /** Already taken over. */
    public record Taken() implements TakeOver {}

    /** A face has a read, write or close in progress. */
    public record Busy() implements TakeOver {}

    /** Taken over: the transport, and the bytes the read face had read past what Elm code consumed. */
    public record Ok(WsTransport transport, byte[] bufferedReadAhead) implements TakeOver {}

    /**
     * Takes connection {@code connId} away from its stream faces, whose later requests then fail as cancelled with
     * {@code detachReason} ("upgraded to WebSocket"). Eco thread; waits briefly for the reactor, which decides as
     * natively (WebSocket.cpp:345-370).
     */
    public static TakeOver takeOverForUpgrade(long connId, String detachReason) {
        SocketTables.ConnEntry e = SocketTables.findConn(connId);
        if (e == null || e.conn == null) {
            return new Gone();
        }
        Conn c = e.conn;
        TakeOver[] out = new TakeOver[1];
        CountDownLatch latch = new CountDownLatch(1);
        Runnable decide = () -> {
            try {
                if (c.phase() != Conn.Phase.OPEN || c.closing() || c.aborted() || c.writeEnded()) {
                    out[0] = new Gone();
                    return;
                }
                FaceProtocol f = c.face();
                if (f == null) {
                    out[0] = new Taken();
                    return;
                }
                if (!f.idle()) {
                    out[0] = new Busy();
                    return;
                }
                c.setFaceDetachedReason(detachReason);
                byte[] left = f.takeBuffered();
                NetWsTransport t = new NetWsTransport(c, e.local, e.remote, e.tls);
                t.install(null);
                out[0] = new Ok(t, left);
            } finally {
                latch.countDown();
            }
        };
        if (!reactor().submit(decide)) {
            return new Gone();
        }
        try {
            if (!latch.await(10, TimeUnit.SECONDS)) {
                return new Gone();
            }
        } catch (InterruptedException ex) {
            Thread.currentThread().interrupt();
            return new Gone();
        }
        return out[0];
    }

    // --- §4: dial ----------------------------------------------------------------------------------------

    /** Receives a dial's outcome, on the reactor thread. */
    public interface ConnectCallback {
        void ok(WsTransport t);

        void fail(String code, String message);
    }

    /** Cancels a dial in progress; true if no outcome will be reported. Any thread. */
    public interface Dial {
        boolean cancel();
    }

    /**
     * Connects to {@code address}:{@code port} (TLS with {@code tlsOrNull}, built by {@link TlsConfig#client}), the
     * connect and handshake bounded by {@code timeoutMs} (0: none), and reports to {@code cb} exactly once (unless
     * cancelled): the transport, or the FErr with Socket's messages ({@code "connect ECONNREFUSED 127.0.0.1:1234"},
     * TLS codes as {@code Socket.Tls.connect}). Any thread.
     */
    public static Dial connect(String address, long port, long timeoutMs, TlsConfig.Client tlsOrNull,
            ConnectCallback cb) {
        Conn.ConnectSpec spec = new Conn.ConnectSpec(false, address, port, Math.max(0, timeoutMs), false, 0);
        Conn c = Conn.makeClient(spec, tlsOrNull == null ? null : TlsTransport.clientFactory(tlsOrNull), 0);
        c.setConnectCallback((conn, ok, code, message) -> {
            if (!ok) {
                cb.fail(code, message);
                return;
            }
            SocketEvent ev = new SocketEvent(SocketEvent.Kind.CONNECTED);
            conn.describe(ev, "");
            NetWsTransport t = new NetWsTransport(conn, ev.local, ev.remote, conn.tlsInfo());
            t.install(null);
            cb.ok(t);
        });
        if (!reactor().submit(c::startConnect)) {
            cb.fail(NetReactor.UNAVAILABLE_CODE,
                    "connect " + NetReactor.UNAVAILABLE_CODE + " " + NetReactor.UNAVAILABLE_MESSAGE);
            return () -> false;
        }
        return c::cancelConnect;
    }

    // --- WsTransport -----------------------------------------------------------------------------------------

    @Override
    public void attach(Receiver r) {
        reactor().submit(() -> {
            receiver = r;
            reportClosed();
            conn.updateInterest();
        });
    }

    @Override
    public void write(byte[] bytes, IntConsumer done) {
        reactor().submit(() -> conn.write(bytes, done));
    }

    @Override
    public long outbound() {
        return conn.outbound();
    }

    @Override
    public void setReadPaused(boolean p) {
        reactor().submit(() -> {
            paused = p;
            conn.updateInterest();
        });
    }

    @Override
    public void closeGraceful(long drainMs) {
        reactor().submit(() -> conn.closeGraceful(drainMs));
    }

    @Override
    public void abort() {
        reactor().submit(() -> conn.abort(false));
    }

    @Override
    public WsEndpoint local() {
        return local;
    }

    @Override
    public WsEndpoint remote() {
        return remote;
    }

    @Override
    public String alpn() {
        return tls == null ? "" : tls.alpn();
    }

    @Override
    public boolean isTls() {
        return tls != null;
    }

    @Override
    public void setNoDelay(boolean on) {
        reactor().submit(() -> conn.setNoDelay(on));
    }

    // --- ConnProtocol (reactor thread) -------------------------------------------------------------------------

    @Override
    public void onData(Conn c, byte[] buf, int off, int len) {
        if (receiver != null) {
            receiver.onData(java.util.Arrays.copyOfRange(buf, off, off + len));
        }
    }

    @Override
    public void onEof(Conn c) {
        if (receiver != null) {
            receiver.onEof();
        }
    }

    @Override
    public void onError(Conn c, int err, String code) {
        if (receiver != null) {
            receiver.onError(err, code);
        }
    }

    @Override
    public void onCloseAll(Conn c) {}

    @Override
    public boolean wantsRead() {
        return receiver != null && !paused;
    }
}
