package eco.kernel.system.io.http;

import eco.kernel.system.io.http.HttpModel.Header;
import eco.kernel.system.io.http.HttpModel.ResponseData;
import eco.kernel.system.io.net.Conn;
import eco.kernel.system.io.net.ConnProtocol;
import eco.kernel.system.io.net.NetReactor;
import eco.kernel.system.io.net.SocketEvent;
import eco.kernel.system.io.ws.H2PendingUpgrade;
import eco.kernel.system.io.ws.H2StreamPort;
import eco.kernel.system.io.ws.H2Tunnel;
import eco.kernel.system.io.ws.WsEndpoint;
import eco.kernel.system.io.ws.WsTransport;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.TimeUnit;
import java.util.function.IntConsumer;
import java.util.function.Supplier;

/**
 * The connection side of {@code Http.Server.upgradeRequest} (native HttpUpgrade.cpp), for the WebSocket kernel's
 * contract (design_docs/jvm-backend/kernels-and-platform.md §4.3): on HTTP/1.1 the whole connection leaves HTTP and
 * becomes a {@link WsTransport}; on HTTP/2 the extended CONNECT stream is offered as an {@link H2PendingUpgrade}
 * whose accepted stream is an {@link H2Tunnel}. Calls from the WebSocket side hop onto the reactor.
 */
public final class HttpUpgrade {
    private HttpUpgrade() {}

    private static final long HOP_TIMEOUT_MS = 5000;

    /** Runs {@code f} on the reactor and waits for its result (null when the reactor does not answer in time). */
    static <T> T onReactor(Supplier<T> f) {
        NetReactor r = NetReactor.instance();
        if (r.onReactorThread()) {
            return f.get();
        }
        CompletableFuture<T> cf = new CompletableFuture<>();
        r.submit(() -> {
            try {
                cf.complete(f.get());
            } catch (RuntimeException | Error e) {
                cf.completeExceptionally(e);
            }
        });
        try {
            return cf.get(HOP_TIMEOUT_MS, TimeUnit.MILLISECONDS);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
            return null;
        } catch (Exception e) {
            return null;
        }
    }

    static WsEndpoint ws(SocketEvent.Endpoint e) {
        return new WsEndpoint(e.kind(), e.text(), e.port());
    }

    static List<Header> headers(List<String[]> hs) {
        List<Header> out = new ArrayList<>();
        if (hs != null) {
            for (String[] h : hs) {
                out.add(new Header(HttpText.toByteString(h[0]), HttpText.toByteString(h[1])));
            }
        }
        return out;
    }

    /** The result of an HTTP/1.1 take: the transport (null when the connection went meanwhile) and the head. */
    public record H1Taken(WsTransport transport, byte[] leftover) {}

    /**
     * Ends HTTP/1.1 on {@code conn} for the upgrade {@code key} ({@code Http1Protocol::takeUpgradeHead}) and installs
     * a {@link WsTransport} protocol in its place, returning it with the bytes read past the request. Any thread
     * (hops onto the reactor). A connection that closed or stopped waiting meanwhile gives a null transport.
     */
    public static H1Taken takeH1(Conn conn, long key) {
        H1Taken t = onReactor(() -> {
            if (conn == null || !HttpNet.isOpen(conn) || !(conn.protocol() instanceof Http1Protocol p)
                    || !p.upgradePending(key)) {
                return new H1Taken(null, new byte[0]);
            }
            byte[] head = p.takeUpgradeHead(conn, key);
            ConnTransport ct = new ConnTransport(conn);
            conn.addCloseHook(c -> ct.closed());
            conn.setProtocol(ct, null);
            return new H1Taken(ct, head);
        });
        return t == null ? new H1Taken(null, new byte[0]) : t;
    }

    /** A {@link Conn} handed to WebSocket code (contract §1); every method may be called from any thread. */
    static final class ConnTransport implements WsTransport, ConnProtocol {
        private final Conn conn;
        private final WsEndpoint local;
        private final WsEndpoint remote;
        private final String alpn;
        private final boolean tls;
        private Receiver receiver;
        private boolean paused;
        private boolean closed;
        private boolean closedReported;

        ConnTransport(Conn conn) {
            this.conn = conn;
            SocketEvent.Endpoint[] e = HttpNet.endpoints(conn);
            this.local = ws(e[0]);
            this.remote = ws(e[1]);
            this.alpn = HttpNet.alpn(conn);
            this.tls = conn.tlsInfo() != null;
        }

        void closed() {
            closed = true;
            report();
        }

        private void report() {
            if (closed && receiver != null && !closedReported) {
                closedReported = true;
                receiver.onClosed();
            }
        }

        @Override
        public void attach(Receiver r) {
            NetReactor.instance().submit(() -> {
                receiver = r;
                report();
                if (!closed) {
                    conn.updateInterest();
                }
            });
        }

        @Override
        public void write(byte[] bytes, IntConsumer done) {
            NetReactor.instance().submit(() -> conn.write(bytes, done));
        }

        @Override
        public long outbound() {
            return conn.outbound();
        }

        @Override
        public void setReadPaused(boolean p) {
            NetReactor.instance().submit(() -> {
                paused = p;
                if (!closed) {
                    conn.updateInterest();
                }
            });
        }

        @Override
        public void closeGraceful(long drainMs) {
            NetReactor.instance().submit(() -> conn.closeGraceful(drainMs));
        }

        @Override
        public void abort() {
            NetReactor.instance().submit(() -> conn.abort(false));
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
            return alpn;
        }

        @Override
        public boolean isTls() {
            return tls;
        }

        @Override
        public void setNoDelay(boolean on) {
            NetReactor.instance().submit(() -> conn.setNoDelay(on));
        }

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

    // --- HTTP/2 ---------------------------------------------------------------------------------------

    private static Http2Protocol h2Of(Conn c) {
        if (c == null || !HttpNet.isOpen(c)) {
            return null;
        }
        return c.protocol() instanceof Http2Protocol p ? p : null;
    }

    /** The extended CONNECT {@code key} on {@code conn}, as native {@code H2Upgrade}. */
    public static H2PendingUpgrade h2Pending(Conn conn, long key) {
        return new H2Upgrade(conn, key);
    }

    private static final class H2Upgrade implements H2PendingUpgrade {
        private final Conn conn;
        private final long key;

        H2Upgrade(Conn conn, long key) {
            this.conn = conn;
            this.key = key;
        }

        @Override
        public boolean describe(WsEndpoint[] out) {
            Boolean ok = onReactor(() -> {
                Http2Protocol p = h2Of(conn);
                if (p == null || !p.tunnelPending(key)) {
                    return false;
                }
                SocketEvent.Endpoint[] e = HttpNet.endpoints(conn);
                out[0] = ws(e[0]);
                out[1] = ws(e[1]);
                return true;
            });
            return ok != null && ok;
        }

        @Override
        public boolean accept(int status, List<String[]> headers, H2StreamPort port) {
            Boolean ok = onReactor(() -> {
                Http2Protocol p = h2Of(conn);
                if (p == null || !p.tunnelPending(key)) {
                    return false;
                }
                ResponseData head = new ResponseData();
                head.status = status;
                head.headers = headers(headers);
                ServerTunnel t = new ServerTunnel(conn, port);
                byte[][] buffered = new byte[1][];
                int sid = p.bindTunnel(conn, key, head, t, buffered);
                if (sid == 0) {
                    return false;
                }
                t.bound(sid, buffered[0]);
                return true;
            });
            return ok != null && ok;
        }

        @Override
        public void reject(int status, List<String[]> headers, byte[] body, Runnable done) {
            NetReactor.instance().submit(() -> {
                Http2Protocol p = h2Of(conn);
                ResponseData r = new ResponseData();
                r.status = status;
                r.headers = headers(headers);
                r.body = body == null ? new byte[0] : body;
                IntConsumer d = err -> {
                    if (done != null) {
                        done.run();
                    }
                };
                if (p == null || !p.respond(conn, key, r, false, d)) {
                    d.accept(0);
                }
            });
        }

        @Override
        public void abandon() {
            NetReactor.instance().submit(() -> {
                Http2Protocol p = h2Of(conn);
                if (p != null) {
                    p.tunnelCancel(conn, key);
                }
            });
        }
    }

    /** The join between an accepted HTTP/2 WebSocket stream and its port (native {@code ServerTunnel}). */
    private static final class ServerTunnel implements Http2Protocol.StreamHandler, H2Tunnel {
        private final Conn conn;
        private final H2StreamPort port;
        private int sid;
        private boolean isBound;
        private final List<Runnable> early = new ArrayList<>();
        private boolean resetReported;

        ServerTunnel(Conn conn, H2StreamPort port) {
            this.conn = conn;
            this.port = port;
        }

        void bound(int id, byte[] buffered) {
            sid = id;
            isBound = true;
            port.bind(this, buffered == null ? new byte[0] : buffered);
            for (Runnable r : early) {
                r.run();
            }
            early.clear();
        }

        private void report(Runnable r) {
            if (isBound) {
                r.run();
            } else {
                early.add(r);
            }
        }

        @Override
        public void onData(byte[] bytes) {
            report(() -> port.streamData(bytes));
        }

        @Override
        public void onEnd() {
            report(port::streamEnd);
        }

        @Override
        public void onReset(int code) {
            report(() -> {
                if (!resetReported) {
                    resetReported = true;
                    port.streamReset(code);
                }
            });
        }

        @Override
        public void onWritable() {
            report(port::streamWritable);
        }

        @Override
        public boolean tunnelWrite(byte[] bytes) {
            Boolean ok = onReactor(() -> {
                Http2Protocol p = h2Of(conn);
                return p != null && p.tunnelWrite(conn, sid, bytes);
            });
            return ok != null && ok;
        }

        @Override
        public long tunnelQueued() {
            // The count comes back in an array, not as a Long (no box per call).
            long[] n = new long[1];
            Boolean answered = onReactor(() -> {
                Http2Protocol p = h2Of(conn);
                n[0] = p == null ? 0L : p.tunnelQueued(sid);
                return Boolean.TRUE;
            });
            return answered == null ? 0 : n[0];
        }

        @Override
        public void tunnelConsume(long n) {
            NetReactor.instance().submit(() -> {
                Http2Protocol p = h2Of(conn);
                if (p != null) {
                    p.tunnelConsume(conn, sid, n);
                }
            });
        }

        @Override
        public void tunnelEnd() {
            NetReactor.instance().submit(() -> {
                Http2Protocol p = h2Of(conn);
                if (p != null) {
                    p.tunnelEnd(conn, sid);
                }
            });
        }

        @Override
        public void tunnelReset(int code) {
            NetReactor.instance().submit(() -> {
                Http2Protocol p = h2Of(conn);
                if (p != null) {
                    p.tunnelReset(conn, sid, code);
                }
            });
        }
    }
}
