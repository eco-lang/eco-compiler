package eco.kernel.system.io.http;

import eco.kernel.system.io.Errno;
import eco.kernel.system.io.http.HttpModel.Header;
import eco.kernel.system.io.http.HttpModel.HttpEvent;
import eco.kernel.system.io.http.HttpModel.RequestData;
import eco.kernel.system.io.http.HttpModel.ResponseData;
import eco.kernel.system.io.http.HttpModel.ServerConfig;
import eco.kernel.system.io.http.HttpModel.ServerReactorState;
import eco.kernel.system.io.net.Conn;
import eco.kernel.system.io.net.ConnProtocol;
import eco.kernel.system.io.net.NetReactor;
import eco.kernel.system.io.net.SocketEvent;
import eco.runtime.LongLongMap;
import eco.runtime.LongSet;
import java.io.ByteArrayOutputStream;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.function.IntConsumer;

/**
 * The HTTP/2 server side of one connection whose TLS handshake chose {@code h2}: a port of native
 * {@code Http2Protocol} (system-kernel/src/eco-system/HttpServer/Http2.hpp/.cpp, whose file comment is the
 * specification), with {@link H2Session} in place of the nghttp2 session. Requests are posted as {@link HttpEvent}s
 * when their END_STREAM arrives (a CONNECT at the end of its headers); answers come back through {@link #respond};
 * an extended CONNECT can become a tunnel ({@link #bindTunnel}) for a WebSocket. Reactor thread only.
 */
public final class Http2Protocol implements ConnProtocol, H2Session.Callbacks {
    static final int IN_BUFFER = 64 * 1024;
    static final long CLOSE_DRAIN_MS = 10_000;
    static final int INITIAL_WINDOW = 64 * 1024;

    /** The receiving end of a tunnel (native {@code H2StreamHandler}, Http2.hpp:110-135). */
    interface StreamHandler {
        void onData(byte[] bytes);

        void onEnd();

        /** The stream is over with {@code code}; may be called again when the connection ends. */
        void onReset(int code);

        default void onWritable() {}
    }

    /** What the protocol and the close hook share (native {@code H2Shared}). */
    static final class Shared {
        final LongSet keys = new LongSet();
        SocketEvent.Endpoint remote = SocketEvent.Endpoint.NONE;
    }

    private enum St { HEADERS, BODY, DELIVERED, RESPONDING, TUNNEL }

    private static final class Stream {
        final int id;
        St st = St.HEADERS;
        long key;
        String method = "", scheme = "", authority = "", path = "", protocol = "";
        List<Header> headers = new ArrayList<>();
        int cookieIndex = -1;
        long headerBytes;
        boolean tooLarge;
        ByteArrayOutputStream body = new ByteArrayOutputStream();
        boolean isHead;
        boolean connect;
        long deadline;
        boolean rstAfterSend;
        byte[] out = new byte[0];
        int outOff;
        boolean outEnd;
        boolean deferred;
        IntConsumer done;
        StreamHandler tunnel;
        boolean notifyWritable;
        ByteArrayOutputStream tunnelIn = new ByteArrayOutputStream();

        Stream(int id) {
            this.id = id;
        }
    }

    private final ServerReactorState srv;
    private final Shared sh;
    private final ServerConfig cfg;
    private H2Session session;
    private Conn conn;

    private final Map<Integer, Stream> streams = new LinkedHashMap<>();
    /** The stream id of each delivered request key (absent: -1). */
    private final LongLongMap keyStream = new LongLongMap();

    private byte[] in = new byte[0];
    private int inStart;
    private int inEnd;
    private int prefaceLeft = 24;
    private int frameLeft;

    private long buffered;
    private long connPending;

    private final List<IntConsumer> sentDones = new ArrayList<>();
    private boolean flushing;
    private boolean flushAgain;
    private boolean processing;
    private boolean sawData;
    private boolean outHigh;
    private boolean writableWaiters;
    private boolean peerEof;
    private boolean closing;
    private boolean done;

    Http2Protocol(ServerReactorState srv, Shared sh) {
        this.srv = srv;
        this.sh = sh;
        this.cfg = srv.cfg;
    }

    private static NetReactor reactor() {
        return NetReactor.instance();
    }

    private Stream find(int id) {
        return streams.get(id);
    }

    private boolean capped() {
        return cfg.maxConcurrentStreams > 0 && keyStream.size() >= cfg.maxConcurrentStreams;
    }

    // --- H2Session callbacks (Http2.cpp Cb) ------------------------------------------------------------

    @Override
    public void beginHeaders(int sid) {
        if (done) {
            return;
        }
        Stream s = new Stream(sid);
        s.deadline = HttpNet.after(cfg.requestMs);
        streams.put(sid, s);
    }

    @Override
    public void header(int sid, boolean trailer, String n, String v) {
        if (trailer) {
            return;
        }
        Stream s = find(sid);
        if (s == null || s.tooLarge) {
            return;
        }
        s.headerBytes += n.length() + v.length() + 32;
        if (s.headerBytes > cfg.maxHeaderSize) {
            s.tooLarge = true;
            s.headers = new ArrayList<>();
            return;
        }
        if (!n.isEmpty() && n.charAt(0) == ':') {
            switch (n) {
                case ":method" -> s.method = v;
                case ":scheme" -> s.scheme = v;
                case ":authority" -> s.authority = v;
                case ":path" -> s.path = v;
                case ":protocol" -> s.protocol = v;
                default -> {
                    // Not stored.
                }
            }
            return;
        }
        if (n.equals("cookie")) {
            if (s.cookieIndex < 0) {
                s.cookieIndex = s.headers.size();
                s.headers.add(new Header(n, v));
            } else {
                Header c = s.headers.get(s.cookieIndex);
                s.headers.set(s.cookieIndex, new Header(c.name(), c.value() + "; " + v));
            }
            return;
        }
        s.headers.add(new Header(n, v));
    }

    @Override
    public void frameRecv(int type, int sid, boolean requestHeaders, boolean end) {
        if (done) {
            return;
        }
        Stream s = find(sid);
        if (s == null) {
            return;
        }
        if (type == H2Session.HEADERS && requestHeaders) {
            endHeaders(s);
        }
        s = find(sid);
        if (s != null && end) {
            if (s.st == St.TUNNEL && s.tunnel != null) {
                s.tunnel.onEnd();
            } else {
                requestComplete(s);
            }
        }
    }

    @Override
    public void dataChunk(int sid, byte[] b, int off, int len) {
        Stream s = find(sid);
        if (s == null || done) {
            session.consume(sid, len);
            return;
        }
        switch (s.st) {
            case HEADERS, BODY -> {
                if (s.body.size() + (long) len > cfg.maxBodySize) {
                    session.consume(sid, len);
                    ownResponse(s, 413);
                    return;
                }
                s.body.write(b, off, len);
                buffered += len;
                session.consumeStream(sid, len);
                connPending += len;
                consumeConnection();
            }
            case DELIVERED -> {
                if (s.connect) {
                    s.tunnelIn.write(b, off, len);
                    buffered += len;
                    connPending += len;
                    consumeConnection();
                    return;
                }
                session.consume(sid, len);
            }
            case TUNNEL -> {
                session.consumeConnection(len);
                if (s.tunnel != null) {
                    s.tunnel.onData(Arrays.copyOfRange(b, off, off + len));
                }
            }
            default -> session.consume(sid, len);
        }
    }

    @Override
    public void streamClose(int sid, int code) {
        closeStream(sid, code);
    }

    @Override
    public void frameSend(int sid) {
        Stream s = find(sid);
        if (s == null) {
            return;
        }
        if (s.done != null) {
            sentDones.add(s.done);
            s.done = null;
        }
        if (s.rstAfterSend && !session.remoteClosed(s.id)) {
            s.rstAfterSend = false;
            session.submitRst(s.id, H2Session.NO_ERROR);
        }
    }

    @Override
    public void frameNotSend(int sid) {
        Stream s = find(sid);
        if (s != null && s.done != null) {
            IntConsumer d = s.done;
            s.done = null;
            d.accept(Errno.ECANCELED);
        }
    }

    @Override
    public H2Session.DataResult readData(int sid, int max) {
        Stream s = find(sid);
        if (s == null) {
            return new H2Session.DataResult(new byte[0], true, false);
        }
        int avail = s.out.length - s.outOff;
        int n = Math.min(max, avail);
        byte[] bytes = Arrays.copyOfRange(s.out, s.outOff, s.outOff + n);
        s.outOff += n;
        boolean eof = false;
        if (s.outOff == s.out.length) {
            s.out = new byte[0];
            s.outOff = 0;
            if (s.outEnd) {
                eof = true;
            } else if (n == 0) {
                s.deferred = true;
                return new H2Session.DataResult(bytes, false, true);
            }
        }
        return new H2Session.DataResult(bytes, eof, false);
    }

    // --- ConnProtocol -----------------------------------------------------------------------------------

    @Override
    public void onOpen(Conn c) {
        conn = c;
        session = new H2Session(this, () -> reactor().nowMs() / 1000);
        List<long[]> iv = new ArrayList<>();
        if (cfg.maxConcurrentStreams >= 0) {
            iv.add(new long[] {H2Session.SETTINGS_MAX_CONCURRENT_STREAMS,
                Math.min(cfg.maxConcurrentStreams, Integer.MAX_VALUE)});
        }
        iv.add(new long[] {H2Session.SETTINGS_MAX_HEADER_LIST_SIZE, Math.max(0, Math.min(cfg.maxHeaderSize, 0xFFFFFFFFL))});
        iv.add(new long[] {H2Session.SETTINGS_ENABLE_PUSH, 0});
        iv.add(new long[] {H2Session.SETTINGS_ENABLE_CONNECT_PROTOCOL, 1});
        iv.add(new long[] {H2Session.SETTINGS_INITIAL_WINDOW_SIZE, INITIAL_WINDOW});
        iv.add(new long[] {H2Session.SETTINGS_NO_RFC7540_PRIORITIES, 1});
        session.submitSettings(iv.toArray(new long[0][]));
        if (srv.closing) {
            closing = true;
            session.terminate(H2Session.NO_ERROR);
        } else {
            c.setDeadline(Conn.TIMER_IDLE, HttpNet.after(cfg.headersMs));
        }
        afterIo(c);
    }

    @Override
    public boolean wantsRead() {
        if (done || peerEof || outHigh || session == null) {
            return false;
        }
        if (inEnd - inStart >= IN_BUFFER) {
            return false;
        }
        return session.wantRead();
    }

    @Override
    public void onData(Conn c, byte[] buf, int off, int len) {
        if (done) {
            return;
        }
        if (len > 0) {
            sawData = true;
        }
        if (inEnd + len > in.length) {
            int live = inEnd - inStart;
            byte[] bigger = new byte[Math.max(in.length * 2, live + len + 1024)];
            System.arraycopy(in, inStart, bigger, 0, live);
            in = bigger;
            inStart = 0;
            inEnd = live;
        }
        System.arraycopy(buf, off, in, inEnd, len);
        inEnd += len;
        afterIo(c);
    }

    private void process(Conn c) {
        if (processing || done) {
            return;
        }
        processing = true;
        try {
            while (!done && inStart < inEnd) {
                int avail = inEnd - inStart;
                int take;
                if (prefaceLeft > 0) {
                    take = Math.min(avail, prefaceLeft);
                    prefaceLeft -= take;
                } else if (frameLeft > 0) {
                    take = Math.min(avail, frameLeft);
                    frameLeft -= take;
                } else {
                    if (capped()) {
                        break;
                    }
                    if (avail < 9) {
                        break;
                    }
                    int total = 9 + (((in[inStart] & 0xFF) << 16) | ((in[inStart + 1] & 0xFF) << 8)
                            | (in[inStart + 2] & 0xFF));
                    take = Math.min(avail, total);
                    frameLeft = total - take;
                }
                try {
                    session.recv(in, inStart, take);
                } catch (H2Session.Fatal e) {
                    processing = false;
                    fatal(c);
                    return;
                }
                inStart += take;
            }
            if (inStart == inEnd) {
                inStart = inEnd = 0;
            }
        } finally {
            processing = false;
        }
    }

    private void flush(Conn c) {
        if (done || session == null) {
            return;
        }
        if (flushing) {
            flushAgain = true;
            return;
        }
        flushing = true;
        try {
            do {
                flushAgain = false;
                while (!done && c.outbound() < Conn.LOW_WATERMARK) {
                    ByteArrayOutputStream buf = new ByteArrayOutputStream();
                    boolean more = true;
                    while (buf.size() < Conn.LOW_WATERMARK) {
                        byte[] f = session.send();
                        if (f == null) {
                            more = false;
                            break;
                        }
                        buf.writeBytes(f);
                    }
                    if (buf.size() == 0 && sentDones.isEmpty()) {
                        break;
                    }
                    IntConsumer d = null;
                    if (!sentDones.isEmpty()) {
                        List<IntConsumer> dones = new ArrayList<>(sentDones);
                        sentDones.clear();
                        d = err -> {
                            for (IntConsumer x : dones) {
                                x.accept(err);
                            }
                        };
                    }
                    c.write(buf.toByteArray(), d);
                    if (!more) {
                        break;
                    }
                }
            } while (flushAgain && !done);
        } finally {
            flushing = false;
        }
        if (c.outbound() >= Conn.LOW_WATERMARK) {
            outHigh = true;
        }
    }

    private void afterIo(Conn c) {
        if (done || session == null) {
            return;
        }
        if (processing) {
            return;
        }
        if (flushing) {
            flushAgain = true;
            return;
        }
        flush(c);
        if (done) {
            return;
        }
        process(c);
        if (done) {
            return;
        }
        flush(c);
        if (done) {
            return;
        }
        if (writableWaiters) {
            notifyWritable();
        }
        if (done) {
            return;
        }
        updateTimers(c);
        maybeClose(c);
        if (!done) {
            c.updateInterest();
        }
    }

    private void notifyWritable() {
        writableWaiters = false;
        List<Integer> ids = new ArrayList<>();
        for (Stream s : streams.values()) {
            if (!s.notifyWritable) {
                continue;
            }
            if (s.out.length - s.outOff < Conn.LOW_WATERMARK) {
                ids.add(s.id);
            } else {
                writableWaiters = true;
            }
        }
        for (int id : ids) {
            Stream s = find(id);
            if (s == null || !s.notifyWritable) {
                continue;
            }
            s.notifyWritable = false;
            if (s.tunnel != null) {
                s.tunnel.onWritable();
            }
            if (done) {
                return;
            }
        }
    }

    private static void retireTunnel(StreamHandler t, int code) {
        if (t != null) {
            t.onReset(code);
        }
    }

    private void maybeClose(Conn c) {
        if (done) {
            return;
        }
        boolean wantRead = session.wantRead();
        boolean wantWrite = session.wantWrite();
        boolean live = false;
        for (Stream s : streams.values()) {
            boolean arriving = !peerEof && (s.st == St.HEADERS || s.st == St.BODY);
            if (arriving || s.st == St.DELIVERED || s.st == St.RESPONDING || s.st == St.TUNNEL) {
                live = true;
                break;
            }
        }
        boolean finished = !wantRead && !wantWrite;
        boolean drained = (peerEof || closing) && !live && !wantWrite;
        if (!finished && !drained) {
            return;
        }
        done = true;
        for (Stream s : new ArrayList<>(streams.values())) {
            if (s.done != null) {
                IntConsumer d = s.done;
                s.done = null;
                d.accept(Errno.ECANCELED);
            }
            if (s.tunnel != null) {
                s.tunnel.onReset(H2Session.CANCEL);
            }
        }
        c.setDeadline(Conn.TIMER_IDLE, 0);
        c.setDeadline(Conn.TIMER_REQUEST, 0);
        c.closeGraceful(CLOSE_DRAIN_MS);
    }

    private void fatal(Conn c) {
        if (done) {
            return;
        }
        if (session != null) {
            for (int i = 0; i < 4; i++) {
                byte[] f = session.send();
                if (f == null || f.length == 0) {
                    break;
                }
                c.write(f, null);
            }
        }
        done = true;
        List<IntConsumer> dones = new ArrayList<>(sentDones);
        sentDones.clear();
        for (IntConsumer d : dones) {
            d.accept(Errno.ECANCELED);
        }
        for (Stream s : new ArrayList<>(streams.values())) {
            if (s.done != null) {
                IntConsumer d = s.done;
                s.done = null;
                d.accept(Errno.ECANCELED);
            }
            if (s.tunnel != null) {
                s.tunnel.onReset(H2Session.CANCEL);
            }
        }
        c.setDeadline(Conn.TIMER_IDLE, 0);
        c.setDeadline(Conn.TIMER_REQUEST, 0);
        c.closeGraceful(CLOSE_DRAIN_MS);
    }

    private void updateTimers(Conn c) {
        if (done) {
            return;
        }
        if (closing) {
            c.setDeadline(Conn.TIMER_IDLE, srv.closeDeadline);
        } else if (sawData) {
            if (streams.isEmpty() && keyStream.size() == 0) {
                c.setDeadline(Conn.TIMER_IDLE, HttpNet.after(cfg.keepAliveMs));
            } else {
                c.setDeadline(Conn.TIMER_IDLE, 0);
            }
        }
        long earliest = 0;
        for (Stream s : streams.values()) {
            if ((s.st == St.HEADERS || s.st == St.BODY) && s.deadline > 0 && (earliest == 0 || s.deadline < earliest)) {
                earliest = s.deadline;
            }
        }
        c.setDeadline(Conn.TIMER_REQUEST, earliest);
    }

    @Override
    public void onEof(Conn c) {
        peerEof = true;
        afterIo(c);
    }

    @Override
    public void onError(Conn c, int err, String code) {
        if (!c.aborted()) {
            c.abort(false);
        }
    }

    @Override
    public void onWritable(Conn c) {
        outHigh = false;
        afterIo(c);
    }

    @Override
    public void onTimer(Conn c, int timerId) {
        if (done) {
            return;
        }
        if (timerId == Conn.TIMER_IDLE) {
            if (closing) {
                c.abort(false);
                return;
            }
            session.terminate(H2Session.NO_ERROR);
            afterIo(c);
            return;
        }
        if (timerId == Conn.TIMER_REQUEST) {
            long now = HttpNet.now();
            List<Integer> expired = new ArrayList<>();
            for (Stream s : streams.values()) {
                if ((s.st == St.HEADERS || s.st == St.BODY) && s.deadline > 0 && s.deadline <= now) {
                    expired.add(s.id);
                }
            }
            for (int id : expired) {
                Stream s = find(id);
                if (s != null) {
                    ownResponse(s, 408);
                }
            }
            afterIo(c);
        }
    }

    @Override
    public void onCloseAll(Conn c) {
        done = true;
        List<IntConsumer> dones = new ArrayList<>(sentDones);
        sentDones.clear();
        for (IntConsumer d : dones) {
            d.accept(Errno.ECANCELED);
        }
        for (Stream s : new ArrayList<>(streams.values())) {
            if (s.done != null) {
                IntConsumer d = s.done;
                s.done = null;
                d.accept(Errno.ECANCELED);
            }
            if (s.tunnel != null) {
                StreamHandler t = s.tunnel;
                s.tunnel = null;
                retireTunnel(t, H2Session.CANCEL);
            }
        }
    }

    // --- requests -----------------------------------------------------------------------------------------

    private void endHeaders(Stream s) {
        if (s.st != St.HEADERS) {
            return;
        }
        if (s.tooLarge) {
            ownResponse(s, 431);
            return;
        }
        s.st = St.BODY;
        s.isHead = s.method.equals("HEAD");
        for (Header h : s.headers) {
            if (h.name().equals("content-length")) {
                String v = H1Wire.trim(h.value());
                boolean digits = !v.isEmpty() && v.length() <= 18 && v.chars().allMatch(ch -> ch >= '0' && ch <= '9');
                if (digits && Long.parseLong(v) > cfg.maxBodySize) {
                    ownResponse(s, 413);
                    return;
                }
                continue;
            }
            if (!h.name().equals("host")) {
                continue;
            }
            String host = H1Wire.trim(h.value());
            if (s.authority.isEmpty()) {
                s.authority = host;
            } else if (!host.equalsIgnoreCase(s.authority)) {
                ownResponse(s, 400);
                return;
            }
        }
        if (!s.authority.isEmpty() && !H1Wire.validHost(s.authority)) {
            ownResponse(s, 400);
            return;
        }
        if (s.method.equals("CONNECT")) {
            s.connect = true;
            if (!s.protocol.isEmpty() && !H1Wire.lowerAscii(s.protocol).equals("websocket")) {
                ownResponse(s, 501);
                return;
            }
            deliver(s);
        }
    }

    private void requestComplete(Stream s) {
        if (s.st == St.BODY) {
            deliver(s);
        }
    }

    private void deliver(Stream s) {
        long key = HttpModel.nextResponseKey();
        HttpEvent ev = new HttpEvent();
        ev.kind = HttpEvent.Kind.REQUEST;
        ev.gen = cfg.gen;
        ev.serverId = cfg.serverId;
        ev.key = key;
        ev.conn = conn;
        RequestData r = new RequestData();
        ev.req = r;
        r.method = s.method;
        r.target = s.path.isEmpty() ? s.authority : s.path;
        String scheme = (s.scheme.equals("http") || s.scheme.equals("https")) ? s.scheme : (cfg.tls ? "https" : "http");
        String authority = s.authority.isEmpty() ? cfg.fallbackAuthority : s.authority;
        String path;
        if (s.path.isEmpty() || s.path.equals("*")) {
            path = "/";
        } else if (s.path.charAt(0) == '/') {
            path = s.path;
        } else {
            path = "/" + s.path;
        }
        r.url = scheme + "://" + authority + path;
        r.headers = s.headers;
        s.headers = new ArrayList<>();
        byte[] body = s.body.toByteArray();
        buffered -= Math.min(buffered, body.length);
        r.body = body;
        s.body = new ByteArrayOutputStream();
        r.flags = 2 | (cfg.tls ? 4 : 0);
        if (s.connect && !s.protocol.isEmpty()) {
            r.upgrade = "websocket";
        }
        r.isHead = s.isHead;
        r.remote = sh.remote;
        s.key = key;
        s.st = St.DELIVERED;
        s.deadline = 0;
        keyStream.put(key, s.id);
        sh.keys.add(key);
        HttpTables.post(ev);
        consumeConnection();
    }

    private void releaseBody(Stream s) {
        buffered -= Math.min(buffered, s.body.size() + s.tunnelIn.size());
        s.body = new ByteArrayOutputStream();
        s.tunnelIn = new ByteArrayOutputStream();
        consumeConnection();
    }

    private void consumeConnection() {
        if (connPending == 0 || session == null) {
            return;
        }
        long budget = Math.max(cfg.maxBodySize * 2, INITIAL_WINDOW);
        if (buffered > budget) {
            return;
        }
        session.consumeConnection(connPending);
        connPending = 0;
    }

    private void ownResponse(Stream s, long status) {
        releaseBody(s);
        s.headers = new ArrayList<>();
        s.st = St.RESPONDING;
        s.deadline = 0;
        s.rstAfterSend = true;
        ResponseData r = new ResponseData();
        r.status = status;
        if (!submitResponse(s, r, false)) {
            session.submitRst(s.id, H2Session.INTERNAL_ERROR);
        }
    }

    private static boolean droppedResponseField(String lower) {
        return lower.equals("connection") || lower.equals("keep-alive") || lower.equals("proxy-connection")
                || lower.equals("transfer-encoding") || lower.equals("upgrade") || lower.equals("content-length");
    }

    private boolean submitResponse(Stream s, ResponseData r, boolean tunnelHead) {
        long status = (r.status < 200 || r.status > 999) ? 500 : r.status;
        boolean noBody = status == 204 || status == 304;
        List<Header> fields = new ArrayList<>();
        fields.add(new Header(":status", Long.toString(status)));
        boolean hasDate = false;
        for (Header h : r.headers) {
            if (h.name().isEmpty() || h.name().charAt(0) == ':') {
                continue;
            }
            String name = H1Wire.lowerAscii(h.name());
            if (droppedResponseField(name)) {
                continue;
            }
            if (name.equals("te") && !H1Wire.lowerAscii(H1Wire.trim(h.value())).equals("trailers")) {
                continue;
            }
            if (H2Session.nameClass(name) != 1 || !H2Session.checkValue(h.value())) {
                continue;
            }
            if (name.equals("date")) {
                hasDate = true;
            }
            fields.add(new Header(name, h.value()));
        }
        if (!hasDate) {
            fields.add(new Header("date", H1Wire.httpDate()));
        }
        if (!noBody && !tunnelHead) {
            fields.add(new Header("content-length", Integer.toString(r.body.length)));
        }
        boolean data = tunnelHead || (!noBody && !s.isHead && r.body.length > 0);
        if (data) {
            s.out = tunnelHead ? new byte[0] : r.body;
            s.outOff = 0;
            s.outEnd = !tunnelHead;
            s.deferred = false;
        }
        return session.submitResponse(s.id, fields, data);
    }

    private void retireKey(long key) {
        keyStream.remove(key);
        sh.keys.remove(key);
    }

    private void closeStream(int id, int code) {
        Stream s = streams.remove(id);
        if (s == null) {
            return;
        }
        buffered -= Math.min(buffered, s.body.size() + s.tunnelIn.size());
        if (s.done != null) {
            IntConsumer d = s.done;
            s.done = null;
            d.accept(Errno.ECANCELED);
        }
        if (s.tunnel != null) {
            StreamHandler t = s.tunnel;
            s.tunnel = null;
            retireTunnel(t, code);
        }
        consumeConnection();
    }

    /** {@code Http2Protocol::respond} (Http2.cpp:870-900). */
    boolean respond(Conn c, long key, ResponseData r, boolean forceClose, IntConsumer d) {
        if (key == 0 || done || session == null) {
            return false;
        }
        int sid = (int) keyStream.get(key, -1);
        if (sid < 0) {
            return false;
        }
        retireKey(key);
        Stream s = find(sid);
        if (s == null || s.st != St.DELIVERED) {
            afterIo(c);
            return false;
        }
        s.key = 0;
        s.st = St.RESPONDING;
        if (s.connect) {
            buffered -= Math.min(buffered, s.tunnelIn.size());
            s.tunnelIn = new ByteArrayOutputStream();
            s.rstAfterSend = true;
        }
        if (!submitResponse(s, r, false)) {
            session.submitRst(sid, H2Session.INTERNAL_ERROR);
            afterIo(c);
            return false;
        }
        s.done = d;
        afterIo(c);
        return true;
    }

    /** {@code Http2Protocol::serverClosing}: GOAWAY(NO_ERROR), open streams finish, the close deadline is armed. */
    void serverClosing(Conn c) {
        if (done || session == null || closing) {
            return;
        }
        closing = true;
        session.submitGoaway(session.lastProcStreamId(), H2Session.NO_ERROR);
        afterIo(c);
    }

    // --- tunnels ------------------------------------------------------------------------------------------

    /** Whether {@code key} is an outstanding extended CONNECT that {@link #bindTunnel} can take. */
    boolean tunnelPending(long key) {
        int sid = (int) keyStream.get(key, -1);
        if (sid < 0) {
            return false;
        }
        Stream s = streams.get(sid);
        return s != null && s.st == St.DELIVERED && s.connect && !s.protocol.isEmpty();
    }

    /** Answers the pending CONNECT {@code key} with {@code head} and binds it; returns the stream id or 0. */
    int bindTunnel(Conn c, long key, ResponseData head, StreamHandler h, byte[][] bufferedOut) {
        if (done || !tunnelPending(key)) {
            return 0;
        }
        int sid = (int) keyStream.get(key, -1);
        retireKey(key);
        Stream s = find(sid);
        s.key = 0;
        s.st = St.TUNNEL;
        s.tunnel = h;
        buffered -= Math.min(buffered, s.tunnelIn.size());
        bufferedOut[0] = s.tunnelIn.toByteArray();
        s.tunnelIn = new ByteArrayOutputStream();
        if (!submitResponse(s, head, true)) {
            session.submitRst(sid, H2Session.INTERNAL_ERROR);
        }
        afterIo(c);
        return sid;
    }

    void tunnelConsume(Conn c, int sid, long n) {
        if (done || n <= 0) {
            return;
        }
        session.consumeStream(sid, n);
        afterIo(c);
    }

    boolean tunnelWrite(Conn c, int sid, byte[] bytes) {
        Stream s = find(sid);
        if (done || s == null || s.st != St.TUNNEL || s.outEnd) {
            return false;
        }
        byte[] rest = Arrays.copyOfRange(s.out, s.outOff, s.out.length);
        byte[] all = new byte[rest.length + bytes.length];
        System.arraycopy(rest, 0, all, 0, rest.length);
        System.arraycopy(bytes, 0, all, rest.length, bytes.length);
        s.out = all;
        s.outOff = 0;
        if (s.out.length >= Conn.LOW_WATERMARK) {
            s.notifyWritable = true;
            writableWaiters = true;
        }
        if (s.deferred) {
            s.deferred = false;
            session.resumeData(sid);
        }
        afterIo(c);
        return true;
    }

    void tunnelEnd(Conn c, int sid) {
        Stream s = find(sid);
        if (done || s == null || s.st != St.TUNNEL || s.outEnd) {
            return;
        }
        s.outEnd = true;
        if (s.deferred) {
            s.deferred = false;
            session.resumeData(sid);
        }
        afterIo(c);
    }

    void tunnelReset(Conn c, int sid, int code) {
        if (done || find(sid) == null) {
            return;
        }
        session.submitRst(sid, code);
        afterIo(c);
    }

    long tunnelQueued(int sid) {
        Stream s = streams.get(sid);
        return s == null ? 0 : s.out.length - s.outOff;
    }

    void tunnelCancel(Conn c, long key) {
        if (done || session == null) {
            return;
        }
        int sid = (int) keyStream.get(key, -1);
        if (sid < 0) {
            return;
        }
        retireKey(key);
        Stream s = find(sid);
        if (s != null && s.st == St.DELIVERED) {
            s.key = 0;
            s.st = St.RESPONDING;
            releaseBody(s);
            session.submitRst(sid, H2Session.CANCEL);
        }
        afterIo(c);
    }

    // --- the factory (Http2.cpp:1020-1050) ------------------------------------------------------------------

    static ConnProtocol make(Conn c, ServerReactorState srv) {
        Shared sh = new Shared();
        sh.remote = HttpNet.remote(c);
        c.setNoDelay(true);
        srv.conns.put(c, Boolean.TRUE);
        long gen = srv.cfg.gen;
        long serverId = srv.cfg.serverId;
        c.addCloseHook(conn -> {
            srv.conns.remove(conn);
            long[] keys = sh.keys.toArray();
            sh.keys.clear();
            Arrays.sort(keys);
            for (long key : keys) {
                HttpEvent ev = new HttpEvent();
                ev.kind = HttpEvent.Kind.CONN_GONE;
                ev.gen = gen;
                ev.serverId = serverId;
                ev.key = key;
                HttpTables.post(ev);
            }
        });
        return new Http2Protocol(srv, sh);
    }
}
