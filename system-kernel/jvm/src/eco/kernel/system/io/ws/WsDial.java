package eco.kernel.system.io.ws;

import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.atomic.AtomicInteger;

/**
 * The connection protocols of the opening handshake (system-kernel/src/eco-system/WebSocket/WsHandshake.cpp):
 * {@link DialJob} (a client handshake, over its {@link DialProtocol}, or HTTP/2 through {@link Http2Client}) and
 * {@link UpgradeReadProtocol} (reading a request head from a server-side connection). Each reports one
 * {@link WsEvents.Event}. Reactor thread, except {@link DialJob#cancel}.
 */
public final class WsDial {
    private WsDial() {}

    /** {@code DialSpec}. */
    public static final class DialSpec {
        public List<String> addresses = new ArrayList<>();
        public long port;
        public long deadlineMs;
        public Object tls;
        public boolean isTls;
        public String request = "";
        public long token;
        public boolean http2;
        public Object h1Tls;
        public String target = "", authority = "";
        public List<String[]> h2Headers = new ArrayList<>();
    }

    /** {@code DialJob}. */
    public static final class DialJob {
        final DialSpec spec;
        private int next;
        private Runnable connecting;
        private WsConn current;
        private String lastCode = "", lastMessage = "";
        /** 0 unresolved, 1 posted, 2 cancelled. */
        public final AtomicInteger resolved = new AtomicInteger();

        public DialJob(DialSpec spec) {
            this.spec = spec;
        }

        public DialSpec spec() {
            return spec;
        }

        public void start() {
            tryNext();
        }

        /** Cancels the dial if it has not resolved; any thread. */
        public boolean cancel() {
            if (!resolved.compareAndSet(0, 2)) {
                return false;
            }
            WsReactor.submit(() -> {
                if (connecting != null) {
                    connecting.run();
                    connecting = null;
                }
                WsConn c = current;
                current = null;
                if (c != null) {
                    c.abort();
                }
            });
            return true;
        }

        public long deadline() {
            return spec.deadlineMs;
        }

        public String request() {
            return spec.request;
        }

        /** {@code target}: {@code <address>:<port>} of the address tried last. */
        public String target() {
            int i = next > 0 ? next - 1 : 0;
            String addr = i < spec.addresses.size() ? spec.addresses.get(i) : "";
            return WsTls.target(addr, spec.port);
        }

        private void tryNext() {
            if (resolved.get() != 0) {
                current = null;
                return;
            }
            if (next >= spec.addresses.size()) {
                failed(lastCode.isEmpty() ? "ENOTFOUND" : lastCode,
                        lastMessage.isEmpty() ? "connect ENOTFOUND" : lastMessage);
                return;
            }
            long remaining = 0;
            if (spec.deadlineMs > 0) {
                remaining = spec.deadlineMs - WsReactor.nowMs();
                if (remaining <= 0) {
                    ++next;
                    failed("ETIMEDOUT", "connect ETIMEDOUT " + target());
                    return;
                }
            }
            String address = spec.addresses.get(next++);
            long timeout = remaining;
            connecting = WsNet.connector().connect(address, spec.port, timeout, spec.tls, new WsNet.ConnectCallback() {
                @Override
                public void ok(WsTransport t) {
                    WsReactor.submit(() -> onConnect(t, null, null));
                }

                @Override
                public void fail(String code, String message) {
                    WsReactor.submit(() -> onConnect(null, code, message));
                }
            });
        }

        private void onConnect(WsTransport t, String code, String message) {
            connecting = null;
            if (resolved.get() != 0) {
                if (t != null) {
                    t.abort();
                }
                return;
            }
            if (t == null) {
                lastCode = code;
                lastMessage = message;
                tryNext();
                return;
            }
            if (spec.http2 && "h2".equals(t.alpn())) {
                Http2Client h2 = new Http2Client(this);
                current = WsConn.open(t, h2, null);
                return;
            }
            current = WsConn.open(t, new DialProtocol(this), null);
        }

        /** {@code h2HeadDone}. */
        void h2HeadDone(WsConn c, int status, List<String[]> headers) {
            current = null;
            if (!resolved.compareAndSet(0, 1)) {
                c.abort();
                return;
            }
            WsEvents.Event ev = new WsEvents.Event();
            ev.kind = WsEvents.Kind.DIALED;
            ev.token = spec.token;
            ev.conn = c;
            ev.status = status;
            ev.isH2 = true;
            ev.headers = headers;
            ev.isTls = spec.isTls;
            WsEvents.post(ev);
        }

        /** {@code redialHttp1}: the same address again over HTTP/1.1. */
        void redialHttp1() {
            current = null;
            spec.http2 = false;
            spec.tls = spec.h1Tls;
            if (next > 0) {
                --next;
            }
            tryNext();
        }

        void headDone(WsConn c, WsHandshake.HttpHead head) {
            current = null;
            if (!resolved.compareAndSet(0, 1)) {
                c.abort();
                return;
            }
            WsEvents.Event ev = new WsEvents.Event();
            ev.kind = WsEvents.Kind.DIALED;
            ev.token = spec.token;
            ev.conn = c;
            ev.status = head.status;
            ev.isH2 = false;
            ev.headers = head.headers;
            ev.isTls = spec.isTls;
            WsEvents.post(ev);
        }

        void failed(String code, String message) {
            current = null;
            if (!resolved.compareAndSet(0, 1)) {
                return;
            }
            WsEvents.Event ev = new WsEvents.Event();
            ev.kind = WsEvents.Kind.DIALED;
            ev.token = spec.token;
            ev.failed = true;
            ev.code = code;
            ev.message = message;
            WsEvents.post(ev);
        }
    }

    /** {@code DialProtocol}: writes the request, reads the response head under the dial's deadline. */
    static final class DialProtocol implements WsConn.Protocol {
        private final DialJob job;
        private final StringBuilder buf = new StringBuilder();
        private boolean done;

        DialProtocol(DialJob job) {
            this.job = job;
        }

        @Override
        public void onOpen(WsConn c) {
            if (job.deadline() > 0) {
                c.setDeadline(WsConn.TIMER_HEADERS, job.deadline());
            }
            c.write(WsHandshake.bytes(job.request()), null);
        }

        @Override
        public void onData(WsConn c, byte[] bytes) {
            if (done) {
                return;
            }
            buf.append(WsHandshake.l1(bytes, 0, bytes.length));
            String s = buf.toString();
            int n = WsHandshake.headLength(s);
            if (n == 0) {
                if (s.length() > WsHandshake.MAX_HEAD) {
                    fail(c, "ERR_WS_HANDSHAKE", "the response head is larger than 64 KiB");
                }
                return;
            }
            if (n > WsHandshake.MAX_HEAD) {
                fail(c, "ERR_WS_HANDSHAKE", "the response head is larger than 64 KiB");
                return;
            }
            WsHandshake.HttpHead head = new WsHandshake.HttpHead();
            String err = WsHandshake.parseResponseHead(s.substring(0, n), head);
            if (err != null) {
                fail(c, "ERR_WS_HANDSHAKE", "invalid HTTP response: " + err);
                return;
            }
            done = true;
            c.setDeadline(WsConn.TIMER_HEADERS, 0);
            byte[] leftover = WsHandshake.bytes(s.substring(n));
            buf.setLength(0);
            job.headDone(c, head);
            if (c.phase() == WsConn.Phase.OPEN && !c.aborted()) {
                c.setProtocol(new WsHandshake.HoldProtocol(), leftover);
            }
        }

        @Override
        public void onEof(WsConn c) {
            fail(c, "ERR_WS_HANDSHAKE", "the server closed the connection during the opening handshake");
        }

        @Override
        public void onError(WsConn c, int err, String code) {
            fail(c, WsHandshake.codeOfReason(code), code + " " + job.target());
        }

        @Override
        public void onTimer(WsConn c, int timerId) {
            if (timerId != WsConn.TIMER_HEADERS) {
                return;
            }
            fail(c, "ETIMEDOUT", "WebSocket handshake ETIMEDOUT " + job.target());
        }

        @Override
        public void onCloseAll(WsConn c) {
            if (done) {
                return;
            }
            done = true;
            job.failed("ECANCELED", "connect ECANCELED " + job.target());
        }

        @Override
        public boolean wantsRead() {
            return !done;
        }

        private void fail(WsConn c, String code, String message) {
            if (done) {
                return;
            }
            done = true;
            job.failed(code, message);
            c.abort();
        }
    }

    /** {@code UpgradeReadProtocol}: reads an opening request head from a server-side connection. */
    public static final class UpgradeReadProtocol implements WsConn.Protocol {
        private final long token;
        private final long timeoutMs;
        private final StringBuilder buf = new StringBuilder();
        private boolean done;

        public UpgradeReadProtocol(long token, long timeoutMs) {
            this.token = token;
            this.timeoutMs = timeoutMs;
        }

        @Override
        public void onOpen(WsConn c) {
            if (c.eofSeen()) {
                fail(c, "ERR_WS_HANDSHAKE", "the client closed the connection before sending an opening request", false);
                return;
            }
            if (timeoutMs > 0) {
                c.setDeadline(WsConn.TIMER_HEADERS, WsReactor.nowMs() + timeoutMs);
            }
        }

        @Override
        public void onData(WsConn c, byte[] bytes) {
            if (done) {
                return;
            }
            buf.append(WsHandshake.l1(bytes, 0, bytes.length));
            String s = buf.toString();
            int n = WsHandshake.headLength(s);
            if (n == 0) {
                if (s.length() > WsHandshake.MAX_HEAD) {
                    fail(c, "ERR_WS_HANDSHAKE", "the request head is larger than 64 KiB", true);
                }
                return;
            }
            if (n > WsHandshake.MAX_HEAD) {
                fail(c, "ERR_WS_HANDSHAKE", "the request head is larger than 64 KiB", true);
                return;
            }
            WsHandshake.HttpHead head = new WsHandshake.HttpHead();
            String err = WsHandshake.parseRequestHead(s.substring(0, n), head);
            if (err != null) {
                fail(c, "ERR_WS_HANDSHAKE", "invalid HTTP request: " + err, true);
                return;
            }
            done = true;
            c.setDeadline(WsConn.TIMER_HEADERS, 0);
            byte[] leftover = WsHandshake.bytes(s.substring(n));
            buf.setLength(0);
            WsEvents.Event ev = new WsEvents.Event();
            ev.kind = WsEvents.Kind.UPGRADE_READ;
            ev.token = token;
            ev.conn = c;
            ev.method = head.method;
            ev.target = head.target;
            ev.version = head.version;
            ev.headers = head.headers;
            ev.local = c.local();
            ev.remote = c.remote();
            ev.isTls = c.transport().isTls();
            WsEvents.post(ev);
            c.setProtocol(new WsHandshake.HoldProtocol(), leftover);
        }

        @Override
        public void onEof(WsConn c) {
            fail(c, "ERR_WS_HANDSHAKE", "the client closed the connection before sending an opening request", false);
        }

        @Override
        public void onError(WsConn c, int err, String code) {
            fail(c, WsHandshake.codeOfReason(code), code, false);
        }

        @Override
        public void onTimer(WsConn c, int timerId) {
            if (timerId != WsConn.TIMER_HEADERS) {
                return;
            }
            fail(c, "ETIMEDOUT", "upgradeRequest ETIMEDOUT", false);
        }

        @Override
        public void onCloseAll(WsConn c) {
            if (done) {
                return;
            }
            done = true;
            WsEvents.Event ev = new WsEvents.Event();
            ev.kind = WsEvents.Kind.UPGRADE_READ;
            ev.token = token;
            ev.failed = true;
            ev.code = "ECANCELED";
            ev.message = "socket closed";
            WsEvents.post(ev);
        }

        @Override
        public boolean wantsRead() {
            return !done;
        }

        private void fail(WsConn c, String code, String message, boolean answer400) {
            if (done) {
                return;
            }
            done = true;
            c.setDeadline(WsConn.TIMER_HEADERS, 0);
            WsEvents.Event ev = new WsEvents.Event();
            ev.kind = WsEvents.Kind.UPGRADE_READ;
            ev.token = token;
            ev.failed = true;
            ev.code = code;
            ev.message = message;
            WsEvents.post(ev);
            if (answer400) {
                c.write(WsHandshake.bytes(WsHandshake.serializeResponse(400, List.of(), true, "")), null);
                c.closeGraceful(WsConn.FACE_DRAIN_MS);
            } else {
                c.abort();
            }
        }
    }
}
