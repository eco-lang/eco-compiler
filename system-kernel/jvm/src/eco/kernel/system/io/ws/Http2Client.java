package eco.kernel.system.io.ws;

import java.io.ByteArrayOutputStream;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;

/**
 * The WebSocket client over HTTP/2 (RFC 8441): the protocol of a dial whose TLS handshake chose ALPN "h2"
 * (system-kernel/src/eco-system/WebSocket/Http2Client.{hpp,cpp}, whose file comment is the contract). Natively
 * an nghttp2 client session; here a small hand-written client session that does what that one is used for: our
 * SETTINGS (no push, a 64 KiB initial stream window, no automatic window updates), the check of the server's
 * ENABLE_CONNECT_PROTOCOL, one extended CONNECT stream, its DATA in both directions under flow control, PING and
 * SETTINGS acknowledgements, RST_STREAM and GOAWAY. It is also the {@link H2Tunnel} of the bound stream. Reactor
 * thread.
 *
 * <p>JVM approximation (E8): the texts of protocol errors detected in the server's frames ("invalid HTTP/2 from
 * the server: ...") name this implementation's checks, not nghttp2's {@code nghttp2_strerror} texts.
 */
final class Http2Client implements WsConn.Protocol, H2Tunnel {
    static final int INITIAL_WINDOW = 64 * 1024;
    static final long CLOSE_DRAIN_MS = 2000;

    private static final byte[] PREFACE = WsHandshake.bytes("PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n");
    private static final int DATA = 0, HEADERS = 1, RST_STREAM = 3, SETTINGS = 4, PUSH_PROMISE = 5, PING = 6,
            GOAWAY = 7, WINDOW_UPDATE = 8, CONTINUATION = 9;
    private static final int FLAG_END_STREAM = 0x1, FLAG_ACK = 0x1, FLAG_END_HEADERS = 0x4, FLAG_PADDED = 0x8,
            FLAG_PRIORITY = 0x20;
    private static final int SID = 1;

    private enum Phase { SETTINGS, REQUESTED, HELD, BOUND, DONE }

    private final WsDial.DialJob job;
    private WsConn conn;
    private Phase phase = Phase.SETTINGS;
    private int sid = -1;

    private List<String[]> headers = new ArrayList<>();
    private byte[] held = WsFrame.NONE;
    private boolean heldEnd;
    private boolean streamClosed;
    private WsH2Port port;

    private byte[] out = WsFrame.NONE;
    private int outOff;
    private boolean outEnd;
    private boolean endSent;
    private boolean remoteEnded;

    private byte[] in = WsFrame.NONE;
    private boolean processing;
    private boolean outHigh;
    private boolean notifyWritable;
    private boolean ending;
    private boolean goawaySent;
    private boolean goawayRecv;
    private boolean done;

    private final WsHpack.Decoder hpack = new WsHpack.Decoder();
    private ByteArrayOutputStream headerBlock;
    private int headerFlags;
    private int headerStream;
    private int continuations;

    private long peerInitialWindow = 65535;
    private long peerMaxFrame = 16384;
    private int peerEnableConnect = -1;
    private long sendWinConn = 65535;
    private long sendWinStream;
    private long recvConnUnacked;
    private long recvStreamUnacked;

    Http2Client(WsDial.DialJob job) {
        this.job = job;
    }

    private static final class ProtocolError extends Exception {
        private static final long serialVersionUID = 1L;

        ProtocolError(String m) {
            super(m, null, false, false);
        }
    }

    // --- Frames -----------------------------------------------------------------------------------------

    private void frame(int type, int flags, int stream, byte[] payload) {
        byte[] f = new byte[9 + payload.length];
        f[0] = (byte) (payload.length >>> 16);
        f[1] = (byte) (payload.length >>> 8);
        f[2] = (byte) payload.length;
        f[3] = (byte) type;
        f[4] = (byte) flags;
        f[5] = (byte) ((stream >>> 24) & 0x7F);
        f[6] = (byte) (stream >>> 16);
        f[7] = (byte) (stream >>> 8);
        f[8] = (byte) stream;
        System.arraycopy(payload, 0, f, 9, payload.length);
        conn.write(f, null);
    }

    private static byte[] u32(long v) {
        return new byte[] {(byte) (v >>> 24), (byte) (v >>> 16), (byte) (v >>> 8), (byte) v};
    }

    private static long rd32(byte[] p, int at) {
        return ((p[at] & 0xFFL) << 24) | ((p[at + 1] & 0xFFL) << 16) | ((p[at + 2] & 0xFFL) << 8) | (p[at + 3] & 0xFFL);
    }

    private static byte[] cat(byte[] a, byte[] b) {
        if (a.length == 0) {
            return b;
        }
        byte[] r = Arrays.copyOf(a, a.length + b.length);
        System.arraycopy(b, 0, r, a.length, b.length);
        return r;
    }

    // --- ConnProtocol -----------------------------------------------------------------------------------

    @Override
    public void onOpen(WsConn c) {
        conn = c;
        conn.write(PREFACE.clone(), null);
        ByteArrayOutputStream s = new ByteArrayOutputStream();
        s.write(0);
        s.write(2);
        s.writeBytes(u32(0));
        s.write(0);
        s.write(4);
        s.writeBytes(u32(INITIAL_WINDOW));
        frame(SETTINGS, 0, 0, s.toByteArray());
        if (job.deadline() > 0) {
            c.setDeadline(WsConn.TIMER_HEADERS, job.deadline());
        }
        c.setNoDelay(true);
        afterIo();
    }

    @Override
    public boolean wantsRead() {
        return !done && !outHigh;
    }

    @Override
    public void onData(WsConn c, byte[] bytes) {
        if (done) {
            return;
        }
        in = cat(in, bytes);
        afterIo();
    }

    private void process() {
        if (processing || done || in.length == 0) {
            return;
        }
        processing = true;
        try {
            int at = 0;
            while (!done && in.length - at >= 9) {
                int len = ((in[at] & 0xFF) << 16) | ((in[at + 1] & 0xFF) << 8) | (in[at + 2] & 0xFF);
                if (len > 16384) {
                    throw new ProtocolError("a frame larger than SETTINGS_MAX_FRAME_SIZE");
                }
                if (in.length - at < 9 + len) {
                    break;
                }
                int type = in[at + 3] & 0xFF;
                int flags = in[at + 4] & 0xFF;
                int stream = (int) (rd32(in, at + 5) & 0x7FFFFFFFL);
                byte[] payload = Arrays.copyOfRange(in, at + 9, at + 9 + len);
                at += 9 + len;
                onFrame(type, flags, stream, payload);
            }
            in = at == in.length ? WsFrame.NONE : Arrays.copyOfRange(in, at, in.length);
            processing = false;
        } catch (ProtocolError | WsHpack.Failure e) {
            in = WsFrame.NONE;
            processing = false;
            if (phase == Phase.SETTINGS || phase == Phase.REQUESTED) {
                failDial("ERR_WS_HANDSHAKE", "invalid HTTP/2 from the server: " + e.getMessage());
                return;
            }
            sendGoaway(1);
            streamGone(H2StreamPort.CANCEL);
            ending = true;
        }
    }

    private void onFrame(int type, int flags, int stream, byte[] p) throws ProtocolError, WsHpack.Failure {
        if (headerBlock != null && type != CONTINUATION) {
            throw new ProtocolError("a frame inside a header block");
        }
        switch (type) {
            case SETTINGS:
                onSettings(flags, stream, p);
                return;
            case PING:
                if ((flags & FLAG_ACK) == 0 && p.length == 8) {
                    frame(PING, FLAG_ACK, 0, p);
                }
                return;
            case GOAWAY:
                goawayRecv = true;
                return;
            case WINDOW_UPDATE: {
                long n = p.length == 4 ? rd32(p, 0) & 0x7FFFFFFFL : 0;
                if (stream == 0) {
                    sendWinConn += n;
                } else if (stream == sid) {
                    sendWinStream += n;
                }
                return;
            }
            case RST_STREAM:
                if (stream == sid && sid > 0) {
                    streamGone((int) (p.length == 4 ? rd32(p, 0) : 0));
                }
                return;
            case PUSH_PROMISE:
                throw new ProtocolError("PUSH_PROMISE when push is disabled");
            case HEADERS: {
                int off = 0, end = p.length;
                if ((flags & FLAG_PADDED) != 0) {
                    if (p.length < 1) {
                        throw new ProtocolError("bad padding");
                    }
                    end -= p[0] & 0xFF;
                    off = 1;
                }
                if ((flags & FLAG_PRIORITY) != 0) {
                    off += 5;
                }
                if (off > end) {
                    throw new ProtocolError("bad padding");
                }
                headerBlock = new ByteArrayOutputStream();
                headerBlock.write(p, off, end - off);
                headerFlags = flags;
                headerStream = stream;
                continuations = 0;
                if ((flags & FLAG_END_HEADERS) != 0) {
                    headersDone();
                }
                return;
            }
            case CONTINUATION:
                if (headerBlock == null || stream != headerStream) {
                    throw new ProtocolError("an unexpected CONTINUATION");
                }
                if (++continuations > 8) {
                    throw new ProtocolError("too many CONTINUATION frames");
                }
                headerBlock.write(p, 0, p.length);
                if ((flags & FLAG_END_HEADERS) != 0) {
                    headersDone();
                }
                return;
            case DATA: {
                int off = 0, end = p.length;
                if ((flags & FLAG_PADDED) != 0) {
                    if (p.length < 1 || (p[0] & 0xFF) >= p.length) {
                        throw new ProtocolError("bad padding");
                    }
                    end -= p[0] & 0xFF;
                    off = 1;
                }
                consumeConnection(p.length);
                if (stream != sid || sid < 0 || done || phase == Phase.REQUESTED) {
                    return;
                }
                byte[] bytes = Arrays.copyOfRange(p, off, end);
                if (p.length > bytes.length) {
                    creditStream(p.length - bytes.length);
                }
                if (port != null) {
                    port.streamData(bytes);
                } else {
                    held = cat(held, bytes);
                }
                if ((flags & FLAG_END_STREAM) != 0) {
                    endOfStream();
                }
                return;
            }
            default:
                return;
        }
    }

    private void onSettings(int flags, int stream, byte[] p) throws ProtocolError {
        if (stream != 0) {
            throw new ProtocolError("SETTINGS on a stream");
        }
        if ((flags & FLAG_ACK) != 0) {
            return;
        }
        if (p.length % 6 != 0) {
            throw new ProtocolError("a SETTINGS frame of a bad size");
        }
        for (int i = 0; i < p.length; i += 6) {
            int id = ((p[i] & 0xFF) << 8) | (p[i + 1] & 0xFF);
            long v = rd32(p, i + 2);
            if (id == 4) {
                if (v > 0x7FFFFFFFL) {
                    throw new ProtocolError("SETTINGS_INITIAL_WINDOW_SIZE too large");
                }
                if (sid > 0) {
                    sendWinStream += v - peerInitialWindow;
                }
                peerInitialWindow = v;
            } else if (id == 5) {
                peerMaxFrame = Math.max(16384, Math.min(v, 16777215));
            } else if (id == 8) {
                peerEnableConnect = (int) v;
            }
        }
        frame(SETTINGS, FLAG_ACK, 0, WsFrame.NONE);
        if (!done && phase == Phase.SETTINGS) {
            if (peerEnableConnect == 1) {
                submitRequest();
            } else {
                // nghttp2 does not check ENABLE_CONNECT_PROTOCOL for a client: this protocol does.
                phase = Phase.DONE;
                sendGoaway(0);
                fallback();
            }
        }
    }

    private void headersDone() throws WsHpack.Failure {
        byte[] block = headerBlock.toByteArray();
        headerBlock = null;
        List<String[]> fields = hpack.decode(block);
        boolean end = (headerFlags & FLAG_END_STREAM) != 0;
        if (headerStream != sid || sid < 0 || done) {
            return;
        }
        if (phase == Phase.REQUESTED) {
            int status = 0;
            headers = new ArrayList<>();
            for (String[] f : fields) {
                if (f[0].equals(":status")) {
                    int st = 0;
                    boolean ok = true;
                    for (int i = 0; i < f[1].length() && ok; i++) {
                        char ch = f[1].charAt(i);
                        if (ch < '0' || ch > '9') {
                            ok = false;
                        } else {
                            st = st * 10 + (ch - '0');
                            ok = st <= 999;
                        }
                    }
                    if (ok) {
                        status = st;
                    }
                } else if (f[0].isEmpty() || f[0].charAt(0) != ':') {
                    headers.add(f);
                }
            }
            if (status >= 100 && status < 200 && !end) {
                return;
            }
            if (status == 0) {
                failDial("ERR_WS_HANDSHAKE", "invalid HTTP/2 response: no :status");
                return;
            }
            phase = Phase.HELD;
            if (end) {
                remoteEnded = true;
                heldEnd = true;
            }
            conn.setDeadline(WsConn.TIMER_HEADERS, 0);
            job.h2HeadDone(conn, status, headers);
            headers = new ArrayList<>();
            return;
        }
        if (end) {
            endOfStream();
        }
    }

    private void consumeConnection(long n) {
        recvConnUnacked += n;
        if (recvConnUnacked >= 65535 / 2) {
            frame(WINDOW_UPDATE, 0, 0, u32(recvConnUnacked));
            recvConnUnacked = 0;
        }
    }

    private void creditStream(long n) {
        recvStreamUnacked += n;
        if (recvStreamUnacked >= INITIAL_WINDOW / 2) {
            frame(WINDOW_UPDATE, 0, sid, u32(recvStreamUnacked));
            recvStreamUnacked = 0;
        }
    }

    private void submitRequest() {
        List<String[]> fields = new ArrayList<>();
        WsDial.DialSpec sp = job.spec();
        fields.add(new String[] {":method", "CONNECT"});
        fields.add(new String[] {":protocol", "websocket"});
        fields.add(new String[] {":scheme", "https"});
        fields.add(new String[] {":path", sp.target.isEmpty() ? "/" : sp.target});
        fields.add(new String[] {":authority", sp.authority});
        fields.addAll(sp.h2Headers);
        byte[] block = WsHpack.encode(fields);
        int at = 0;
        boolean first = true;
        do {
            int n = (int) Math.min(block.length - at, peerMaxFrame);
            boolean last = at + n >= block.length;
            frame(first ? HEADERS : CONTINUATION, last ? FLAG_END_HEADERS : 0, SID,
                    Arrays.copyOfRange(block, at, at + n));
            at += n;
            first = false;
        } while (at < block.length);
        sid = SID;
        sendWinStream = peerInitialWindow;
        phase = Phase.REQUESTED;
    }

    private void endOfStream() {
        remoteEnded = true;
        if (port != null) {
            port.streamEnd();
        } else {
            heldEnd = true;
        }
        maybeStreamClosed();
    }

    /** nghttp2 closes a stream (code 0) once both sides have ended it. */
    private void maybeStreamClosed() {
        if (remoteEnded && endSent && !streamClosed && (phase == Phase.HELD || phase == Phase.BOUND)) {
            streamGone(0);
        }
    }

    private void streamGone(int code) {
        if (streamClosed) {
            return;
        }
        streamClosed = true;
        if (phase == Phase.SETTINGS || phase == Phase.REQUESTED) {
            failDial("ERR_WS_HANDSHAKE", "the server reset the opening stream");
            return;
        }
        if (port != null) {
            port.streamReset(code);
        }
        endSession();
    }

    private void endSession() {
        if (ending) {
            return;
        }
        ending = true;
        sendGoaway(0);
    }

    private void sendGoaway(int code) {
        if (goawaySent || conn == null) {
            return;
        }
        goawaySent = true;
        byte[] p = new byte[8];
        System.arraycopy(u32(code), 0, p, 4, 4);
        frame(GOAWAY, 0, 0, p);
    }

    private void fallback() {
        done = true;
        conn.setDeadline(WsConn.TIMER_HEADERS, 0);
        conn.closeGraceful(CLOSE_DRAIN_MS);
        job.redialHttp1();
    }

    /** Frames tunnel bytes as DATA within the flow-control windows and the connection's watermark. */
    private void flush() {
        if (done || conn == null || sid < 0 || streamClosed || endSent || phase == Phase.REQUESTED) {
            return;
        }
        while (conn.outbound() < WsConn.LOW_WATERMARK) {
            int avail = out.length - outOff;
            if (avail == 0) {
                if (outEnd) {
                    frame(DATA, FLAG_END_STREAM, sid, WsFrame.NONE);
                    endSent = true;
                    out = WsFrame.NONE;
                    outOff = 0;
                    maybeStreamClosed();
                }
                break;
            }
            long win = Math.min(sendWinConn, sendWinStream);
            if (win <= 0) {
                break;
            }
            int n = (int) Math.min(Math.min(avail, win), peerMaxFrame);
            byte[] chunk = Arrays.copyOfRange(out, outOff, outOff + n);
            outOff += n;
            sendWinConn -= n;
            sendWinStream -= n;
            boolean last = outEnd && outOff == out.length;
            frame(DATA, last ? FLAG_END_STREAM : 0, sid, chunk);
            if (outOff == out.length) {
                out = WsFrame.NONE;
                outOff = 0;
            }
            if (last) {
                endSent = true;
                maybeStreamClosed();
                break;
            }
        }
        if (conn.outbound() >= WsConn.LOW_WATERMARK) {
            outHigh = true;
        }
    }

    private void afterIo() {
        if (done || conn == null || processing) {
            return;
        }
        flush();
        if (done) {
            return;
        }
        process();
        if (done) {
            return;
        }
        flush();
        if (done) {
            return;
        }
        if (notifyWritable && port != null && tunnelQueued() < WsConn.LOW_WATERMARK) {
            notifyWritable = false;
            port.streamWritable();
            if (done) {
                return;
            }
        }
        if (goawayRecv && (phase == Phase.SETTINGS || phase == Phase.REQUESTED)) {
            failDial("ERR_WS_HANDSHAKE", "the server closed the HTTP/2 session during the opening handshake");
            return;
        }
        if (ending) {
            done = true;
            conn.setDeadline(WsConn.TIMER_HEADERS, 0);
            conn.closeGraceful(CLOSE_DRAIN_MS);
            return;
        }
        conn.updateInterest();
    }

    private void failDial(String code, String message) {
        if (done) {
            return;
        }
        done = true;
        job.failed(code, message);
        if (conn != null) {
            conn.abort();
        }
    }

    @Override
    public void onEof(WsConn c) {
        if (done) {
            return;
        }
        if (phase == Phase.SETTINGS || phase == Phase.REQUESTED) {
            failDial("ERR_WS_HANDSHAKE", "the server closed the connection during the opening handshake");
            return;
        }
        streamGone(H2StreamPort.CANCEL);
        done = true;
        c.closeGraceful(CLOSE_DRAIN_MS);
    }

    @Override
    public void onError(WsConn c, int err, String code) {
        if (done) {
            if (!c.aborted()) {
                c.abort();
            }
            return;
        }
        if (phase == Phase.SETTINGS || phase == Phase.REQUESTED) {
            failDial(WsHandshake.codeOfReason(code), code + " " + job.target());
            return;
        }
        streamGone(H2StreamPort.CANCEL);
        done = true;
        if (!c.aborted()) {
            c.abort();
        }
    }

    @Override
    public void onWritable(WsConn c) {
        outHigh = false;
        afterIo();
    }

    @Override
    public void onTimer(WsConn c, int timerId) {
        if (timerId != WsConn.TIMER_HEADERS || done) {
            return;
        }
        if (phase == Phase.SETTINGS || phase == Phase.REQUESTED) {
            failDial("ETIMEDOUT", "WebSocket handshake ETIMEDOUT " + job.target());
        }
    }

    @Override
    public void onCloseAll(WsConn c) {
        boolean handshaking = phase == Phase.SETTINGS || phase == Phase.REQUESTED;
        boolean wasDone = done;
        done = true;
        if (handshaking && !wasDone) {
            job.failed("ECANCELED", "connect ECANCELED " + job.target());
            return;
        }
        if (!streamClosed) {
            streamClosed = true;
            if (port != null) {
                port.streamReset(H2StreamPort.CANCEL);
            }
        }
    }

    /** {@code bindPort}: binds the held stream to {@code p}, giving it the DATA kept so far. */
    boolean bindPort(WsH2Port p) {
        if (phase != Phase.HELD || port != null) {
            return false;
        }
        phase = Phase.BOUND;
        port = p;
        byte[] h = held;
        held = WsFrame.NONE;
        p.bindNow(streamClosed || done ? null : this, h);
        if (heldEnd && !streamClosed) {
            p.streamEnd();
        }
        afterIo();
        return true;
    }

    // --- H2Tunnel (reactor thread) ------------------------------------------------------------------------

    @Override
    public boolean tunnelWrite(byte[] bytes) {
        if (done || streamClosed || outEnd || sid < 0) {
            return false;
        }
        if (outOff > 0) {
            out = Arrays.copyOfRange(out, outOff, out.length);
            outOff = 0;
        }
        out = cat(out, bytes);
        if (out.length >= WsConn.LOW_WATERMARK) {
            notifyWritable = true;
        }
        afterIo();
        return true;
    }

    @Override
    public long tunnelQueued() {
        return out.length - outOff;
    }

    @Override
    public void tunnelConsume(long n) {
        if (done || streamClosed || n == 0) {
            return;
        }
        creditStream(n);
        afterIo();
    }

    @Override
    public void tunnelEnd() {
        if (done || streamClosed || outEnd) {
            return;
        }
        outEnd = true;
        afterIo();
    }

    @Override
    public void tunnelReset(int code) {
        if (done || streamClosed) {
            return;
        }
        frame(RST_STREAM, 0, sid, u32(code));
        streamGone(code);
        afterIo();
    }
}
