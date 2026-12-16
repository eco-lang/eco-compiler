package eco.kernel.system.io.http;

import eco.kernel.system.io.http.HttpModel.Header;
import eco.kernel.system.io.http.HttpModel.HttpEvent;
import eco.kernel.system.io.http.HttpModel.RequestData;
import eco.kernel.system.io.http.HttpModel.ResponseData;
import eco.kernel.system.io.http.HttpModel.ServerConfig;
import eco.kernel.system.io.http.HttpModel.ServerReactorState;
import eco.kernel.system.io.net.Conn;
import eco.kernel.system.io.net.ConnProtocol;
import eco.kernel.system.io.net.SocketEvent;
import java.io.ByteArrayOutputStream;
import java.util.ArrayList;
import java.util.List;
import java.util.function.IntConsumer;

/**
 * The HTTP/1.x protocol of one server connection: a port of native {@code Http1Protocol}
 * (system-kernel/src/eco-system/HttpServer/Http1.hpp/.cpp), whose file comment is the specification: one request
 * in flight, parsed strictly ({@link Http1Parser}), answered in order; the 431/413/400/505/417/408 rules; 100
 * Continue; the idle, headers and request timers; keep-alive; the upgrade hand-off. Reactor thread only.
 */
public final class Http1Protocol implements ConnProtocol, Http1Parser.Callbacks {
    /** Unparsed bytes at which reading pauses while a request is in flight. */
    static final int PIPELINE_BUFFER = 64 * 1024;
    /** The drain time a closing connection is given. */
    static final long CLOSE_DRAIN_MS = 10_000;

    private static final byte[] CONTINUE_100 = H1Wire.bytes("HTTP/1.1 100 Continue\r\n\r\n");

    /** What the protocol and its close hook share (native {@code ConnShared}). */
    static final class ConnShared {
        long key;
        SocketEvent.Endpoint remote;
    }

    private enum State { IDLE, READING, AWAITING_ELM, UPGRADE_PENDING, CLOSING, DONE }

    private final ServerReactorState srv;
    private final ConnShared cs;
    private final ServerConfig cfg;
    private final Http1Parser parser = new Http1Parser(this);
    private Conn cur;

    private State state = State.IDLE;
    private byte[] in = new byte[0];
    private int inLen;
    private boolean peerEof;
    private boolean outHigh;

    private String url = "";
    private List<Header> headers = new ArrayList<>();
    private ByteArrayOutputStream body = new ByteArrayOutputStream();
    private long headerBytes;
    private long errorStatus;
    private boolean messageDone;

    private boolean isHead;
    private boolean shouldKeepAlive;
    private boolean mustClose;

    Http1Protocol(ServerReactorState srv, ConnShared cs) {
        this.srv = srv;
        this.cs = cs;
        this.cfg = srv.cfg;
    }

    // --- parser callbacks --------------------------------------------------------------------------

    @Override
    public void onMessageBegin() {
        resetRequest();
    }

    @Override
    public boolean countHeaderBytes(int n) {
        headerBytes += n;
        if (headerBytes > cfg.maxHeaderSize) {
            errorStatus = 431;
            return false;
        }
        return true;
    }

    @Override
    public void onUrl(String u) {
        url = u;
    }

    @Override
    public void onHeader(String name, String value) {
        headers.add(new Header(name, value));
    }

    @Override
    public int onHeadersComplete() {
        if (parser.httpMajor != 1 || parser.httpMinor > 1) {
            errorStatus = 505;
            return -1;
        }
        int hosts = 0;
        boolean hostOk = true;
        String expect = null;
        int expects = 0;
        for (Header h : headers) {
            if (H1Wire.iequals(h.name(), "host")) {
                hosts++;
                if (!H1Wire.validHost(H1Wire.trim(h.value()))) {
                    hostOk = false;
                }
            } else if (H1Wire.iequals(h.name(), "expect")) {
                expects++;
                expect = h.value();
            }
        }
        if (hosts > 1 || !hostOk || (hosts == 0 && parser.httpMinor == 1)) {
            errorStatus = 400;
            return -1;
        }
        boolean hasBody = parser.chunked || parser.contentLength > 0;
        if (parser.hasContentLength && Long.compareUnsigned(parser.contentLength, cfg.maxBodySize) > 0) {
            errorStatus = 413;
            return -1;
        }
        if (expects > 0 && parser.httpMinor >= 1) {
            if (expects > 1 || !H1Wire.iequals(H1Wire.trim(expect), "100-continue")) {
                errorStatus = 417;
                return -1;
            }
            if (hasBody && cur != null) {
                cur.write(CONTINUE_100.clone(), null);
            }
        }
        if (cur != null) {
            cur.setDeadline(Conn.TIMER_HEADERS, 0);
        }
        return 0;
    }

    @Override
    public boolean onBody(byte[] b, int off, int len) {
        if (body.size() + (long) len > cfg.maxBodySize) {
            errorStatus = 413;
            return false;
        }
        body.write(b, off, len);
        return true;
    }

    @Override
    public void onMessageComplete() {
        messageDone = true;
        isHead = parser.method.equals("HEAD");
        shouldKeepAlive = parser.shouldKeepAlive();
        mustClose = parser.upgrade;
    }

    private void resetRequest() {
        url = "";
        headers = new ArrayList<>();
        body = new ByteArrayOutputStream();
        headerBytes = 0;
        errorStatus = 0;
        messageDone = false;
    }

    // --- ConnProtocol ------------------------------------------------------------------------------

    @Override
    public void onOpen(Conn c) {
        state = State.IDLE;
        if (srv.closing) {
            closeNow(c);
            return;
        }
        c.setDeadline(Conn.TIMER_IDLE, HttpNet.after(cfg.headersMs));
    }

    @Override
    public boolean wantsRead() {
        if (peerEof || outHigh) {
            return false;
        }
        return switch (state) {
            case IDLE, READING -> true;
            case AWAITING_ELM, UPGRADE_PENDING -> inLen < PIPELINE_BUFFER;
            default -> false;
        };
    }

    @Override
    public void onData(Conn c, byte[] buf, int off, int len) {
        if (state == State.CLOSING || state == State.DONE) {
            return;
        }
        if (inLen + len > in.length) {
            byte[] bigger = new byte[Math.max(in.length * 2, inLen + len)];
            System.arraycopy(in, 0, bigger, 0, inLen);
            in = bigger;
        }
        System.arraycopy(buf, off, in, inLen, len);
        inLen += len;
        if (state == State.IDLE || state == State.READING) {
            parse(c);
        }
    }

    private void startRequest(Conn c) {
        state = State.READING;
        resetRequest();
        if (!srv.closing) {
            c.setDeadline(Conn.TIMER_IDLE, 0);
        }
        c.setDeadline(Conn.TIMER_HEADERS, HttpNet.after(cfg.headersMs));
        c.setDeadline(Conn.TIMER_REQUEST, HttpNet.after(cfg.requestMs));
    }

    private void parse(Conn c) {
        while (inLen > 0) {
            if (state == State.IDLE) {
                startRequest(c);
            }
            if (state != State.READING) {
                return;
            }
            messageDone = false;
            cur = c;
            Http1Parser.Result r = parser.execute(in, 0, inLen);
            cur = null;
            if (state != State.READING) {
                return;
            }
            if (r == Http1Parser.Result.OK) {
                inLen = 0;
                return;
            }
            if (r == Http1Parser.Result.PAUSED && messageDone) {
                int used = parser.consumed;
                System.arraycopy(in, used, in, 0, inLen - used);
                inLen -= used;
                messageComplete(c);
                return;
            }
            failRequest(c, errorStatus != 0 ? errorStatus : 400);
            return;
        }
    }

    private String absoluteUrl(String host) {
        String target = url;
        for (String scheme : new String[] {"http://", "https://"}) {
            int n = scheme.length();
            if (target.length() >= n && H1Wire.iequals(target.substring(0, n), scheme)) {
                return scheme + target.substring(n);
            }
        }
        String authority = host.isEmpty() ? cfg.fallbackAuthority : host;
        String path = !target.isEmpty() && target.charAt(0) == '/' ? target : "/" + (target.equals("*") ? "" : target);
        return (cfg.tls ? "https://" : "http://") + authority + path;
    }

    private void messageComplete(Conn c) {
        c.setDeadline(Conn.TIMER_HEADERS, 0);
        c.setDeadline(Conn.TIMER_REQUEST, 0);
        long key = HttpModel.nextResponseKey();
        cs.key = key;
        HttpEvent ev = new HttpEvent();
        ev.kind = HttpEvent.Kind.REQUEST;
        ev.gen = cfg.gen;
        ev.serverId = cfg.serverId;
        ev.key = key;
        ev.conn = c;
        RequestData r = new RequestData();
        ev.req = r;
        r.method = parser.method;
        r.target = url;
        String host = "";
        String upgradeHeader = "";
        boolean hasUpgradeHeader = false;
        for (Header h : headers) {
            if (host.isEmpty() && H1Wire.iequals(h.name(), "host")) {
                host = H1Wire.trim(h.value());
            }
            if (!hasUpgradeHeader && H1Wire.iequals(h.name(), "upgrade")) {
                hasUpgradeHeader = true;
                upgradeHeader = h.value();
            }
        }
        r.url = absoluteUrl(host);
        r.flags = (parser.httpMinor == 0 ? 0 : 1) | (cfg.tls ? 4 : 0);
        r.isHead = isHead;
        r.remote = cs.remote;
        boolean isConnect = parser.method.equals("CONNECT");
        byte[] bodyBytes = body.toByteArray();
        if (mustClose && !isConnect && bodyBytes.length == 0 && hasUpgradeHeader) {
            int j = upgradeHeader.indexOf(',');
            r.upgrade = H1Wire.lowerAscii(H1Wire.trim(j < 0 ? upgradeHeader : upgradeHeader.substring(0, j)));
        }
        r.headers = headers;
        r.body = bodyBytes;
        headers = new ArrayList<>();
        body = new ByteArrayOutputStream();
        state = r.upgrade.isEmpty() ? State.AWAITING_ELM : State.UPGRADE_PENDING;
        HttpTables.post(ev);
    }

    private void closeNow(Conn c) {
        state = State.CLOSING;
        cs.key = 0;
        c.setDeadline(Conn.TIMER_HEADERS, 0);
        c.setDeadline(Conn.TIMER_REQUEST, 0);
        c.setDeadline(Conn.TIMER_IDLE, 0);
        c.closeGraceful(CLOSE_DRAIN_MS);
    }

    private void failRequest(Conn c, long status) {
        ResponseData r = new ResponseData();
        r.status = status;
        c.write(H1Wire.serialize(r, false, false), null);
        closeNow(c);
    }

    /** {@code Http1Protocol::respond} (Http1.cpp:490-515). */
    boolean respond(Conn c, long key, ResponseData r, boolean forceClose, IntConsumer done) {
        if (key == 0 || cs.key != key || (state != State.AWAITING_ELM && state != State.UPGRADE_PENDING)) {
            return false;
        }
        boolean keepAlive = !forceClose && !mustClose && shouldKeepAlive && !srv.closing
                && !H1Wire.headersAskClose(r.headers) && !(peerEof && inLen == 0);
        cs.key = 0;
        c.write(H1Wire.serialize(r, isHead, keepAlive), done);
        if (c.outbound() >= Conn.LOW_WATERMARK) {
            outHigh = true;
        }
        if (!keepAlive) {
            closeNow(c);
            return true;
        }
        state = State.IDLE;
        parser.resume();
        afterResponse(c);
        return true;
    }

    private void afterResponse(Conn c) {
        if (inLen > 0) {
            parse(c);
        }
        if (state == State.READING && peerEof) {
            eofWhileReading(c);
            return;
        }
        if (state == State.IDLE) {
            if (peerEof || srv.closing) {
                closeNow(c);
                return;
            }
            c.setDeadline(Conn.TIMER_IDLE, HttpNet.after(cfg.keepAliveMs));
        }
        c.updateInterest();
    }

    /** {@code Http1Protocol::serverClosing}. */
    void serverClosing(Conn c) {
        switch (state) {
            case IDLE -> closeNow(c);
            case READING, AWAITING_ELM, UPGRADE_PENDING -> c.setDeadline(Conn.TIMER_IDLE, srv.closeDeadline);
            default -> {
                // Closing or handed over: nothing to do.
            }
        }
    }

    @Override
    public void onEof(Conn c) {
        peerEof = true;
        switch (state) {
            case IDLE -> closeNow(c);
            case READING -> eofWhileReading(c);
            default -> {
                // A request waits for Elm: answered, then closed.
            }
        }
    }

    private void eofWhileReading(Conn c) {
        if (parser.finish()) {
            closeNow(c);
        } else {
            failRequest(c, 400);
        }
    }

    @Override
    public void onError(Conn c, int err, String code) {
        if (state != State.DONE) {
            c.abort(false);
        }
    }

    @Override
    public void onWritable(Conn c) {
        if (!outHigh) {
            return;
        }
        outHigh = false;
        c.updateInterest();
    }

    @Override
    public void onTimer(Conn c, int timerId) {
        if (state == State.CLOSING || state == State.DONE) {
            return;
        }
        if (timerId == Conn.TIMER_IDLE) {
            if (srv.closing && state != State.IDLE) {
                c.abort(false);
                return;
            }
            if (state == State.IDLE) {
                closeNow(c);
            }
            return;
        }
        if ((timerId == Conn.TIMER_HEADERS || timerId == Conn.TIMER_REQUEST) && state == State.READING) {
            failRequest(c, 408);
        }
    }

    @Override
    public void onCloseAll(Conn c) {
        state = State.DONE;
    }

    /** Whether {@code key} is an upgrade request in flight here, waiting for an answer. */
    boolean upgradePending(long key) {
        return key != 0 && state == State.UPGRADE_PENDING && cs.key == key;
    }

    /** Ends HTTP/1.1 on {@code c} for the upgrade {@code key}; returns the bytes read after the request. */
    byte[] takeUpgradeHead(Conn c, long key) {
        if (!upgradePending(key)) {
            return new byte[0];
        }
        state = State.DONE;
        cs.key = 0;
        c.setDeadline(Conn.TIMER_HEADERS, 0);
        c.setDeadline(Conn.TIMER_REQUEST, 0);
        c.setDeadline(Conn.TIMER_IDLE, 0);
        byte[] head = java.util.Arrays.copyOf(in, inLen);
        inLen = 0;
        return head;
    }

    // --- server-level functions (Http1.cpp:560-640) ------------------------------------------------

    /** {@code makeHttp1Protocol}: registers {@code c} with the server and installs the ConnGone close hook. */
    static ConnProtocol make(Conn c, ServerReactorState srv) {
        ConnShared cs = new ConnShared();
        cs.remote = HttpNet.remote(c);
        c.setNoDelay(true);
        srv.conns.put(c, Boolean.TRUE);
        long gen = srv.cfg.gen;
        long serverId = srv.cfg.serverId;
        c.addCloseHook(conn -> {
            srv.conns.remove(conn);
            if (cs.key != 0) {
                HttpEvent ev = new HttpEvent();
                ev.kind = HttpEvent.Kind.CONN_GONE;
                ev.gen = gen;
                ev.serverId = serverId;
                ev.key = cs.key;
                cs.key = 0;
                HttpTables.post(ev);
            }
        });
        return new Http1Protocol(srv, cs);
    }

    /** {@code makeServerProtocol}: HTTP/2 when the handshake chose h2 on an HTTP/2 server, else HTTP/1 or none. */
    static ConnProtocol makeServerProtocol(Conn c, ServerReactorState srv) {
        if ("h2".equals(HttpNet.alpn(c)) && srv.cfg.http2) {
            return Http2Protocol.make(c, srv);
        }
        if (!srv.cfg.http1) {
            return null;
        }
        return make(c, srv);
    }

    /** {@code http1ServerClosing}. Reactor thread. */
    static void serverClosing(ServerReactorState srv, long deadline) {
        srv.closing = true;
        srv.closeDeadline = deadline;
        List<Conn> live = new ArrayList<>(srv.conns.keySet());
        for (Conn c : live) {
            if (c.protocol() instanceof Http1Protocol p) {
                p.serverClosing(c);
            } else if (c.protocol() instanceof Http2Protocol p2) {
                p2.serverClosing(c);
            }
        }
    }

    /** {@code http1Respond}: dispatches to the connection's protocol; false leaves {@code done} uncalled. */
    static boolean respondOn(Conn conn, long key, ResponseData r, boolean forceClose, IntConsumer done) {
        if (conn == null || conn.aborted()) {
            return false;
        }
        if (conn.protocol() instanceof Http1Protocol p) {
            return p.respond(conn, key, r, forceClose, done);
        }
        if (conn.protocol() instanceof Http2Protocol p2) {
            return p2.respond(conn, key, r, forceClose, done);
        }
        return false;
    }
}
