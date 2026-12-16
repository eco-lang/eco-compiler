package eco.kernel.system.io.http;

import eco.kernel.system.io.http.HttpModel.Header;
import java.io.ByteArrayOutputStream;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.Iterator;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Map;

/**
 * An HTTP/2 server session over memory, standing in for the nghttp2 1.70.0 session native {@code Http2Protocol}
 * drives (Http2.cpp:330-400): bytes are fed with {@link #recv} one frame at a time and frames are taken with
 * {@link #send}; the protocol is told what happens through {@link Callbacks}, the subset of nghttp2's callbacks
 * Http2.cpp installs. The behaviour follows nghttp2's (build/_deps/nghttp2-src/lib/nghttp2_session.c,
 * nghttp2_http.c), in the options native sets:
 *
 * <ul>
 *   <li>no automatic WINDOW_UPDATE: received DATA is given back with {@link #consumeStream} /
 *       {@link #consumeConnection}, and a WINDOW_UPDATE goes out once half the window was consumed
 *       ({@code nghttp2_should_send_window_update});</li>
 *   <li>at most 8 CONTINUATION frames per header block; a stream reset rate limit of a burst of 1000 and 33 a
 *       second, past which the session sends GOAWAY(INTERNAL_ERROR) ({@code session_update_stream_reset_ratelim});
 *       at most 1000 queued outbound acknowledgements (beyond: a fatal flood error); at most 32 settings per
 *       SETTINGS frame (beyond: GOAWAY(ENHANCE_YOUR_CALM));</li>
 *   <li>nghttp2's HTTP messaging checks ({@code nghttp2_http_on_header}, {@code nghttp2_http_on_request_headers},
 *       content-length against DATA): a malformed request is reset with PROTOCOL_ERROR; an invalid regular field
 *       is dropped silently;</li>
 *   <li>connection errors send GOAWAY with the last processed stream id and the error code, after which the
 *       session wants neither to read nor to write ({@link #wantRead}, {@link #wantWrite}).</li>
 * </ul>
 *
 * <p>Names and values are byte strings. Single-threaded (the reactor thread).
 */
final class H2Session {
    // Frame types and flags.
    static final int DATA = 0, HEADERS = 1, PRIORITY = 2, RST_STREAM = 3, SETTINGS = 4, PUSH_PROMISE = 5, PING = 6,
            GOAWAY = 7, WINDOW_UPDATE = 8, CONTINUATION = 9;
    static final int FLAG_END_STREAM = 0x1, FLAG_ACK = 0x1, FLAG_END_HEADERS = 0x4, FLAG_PADDED = 0x8,
            FLAG_PRIORITY = 0x20;
    // Error codes.
    static final int NO_ERROR = 0, PROTOCOL_ERROR = 1, INTERNAL_ERROR = 2, FLOW_CONTROL_ERROR = 3,
            STREAM_CLOSED = 5, FRAME_SIZE_ERROR = 6, REFUSED_STREAM = 7, CANCEL = 8, COMPRESSION_ERROR = 9,
            ENHANCE_YOUR_CALM = 11;
    // Settings ids.
    static final int SETTINGS_HEADER_TABLE_SIZE = 1, SETTINGS_ENABLE_PUSH = 2, SETTINGS_MAX_CONCURRENT_STREAMS = 3,
            SETTINGS_INITIAL_WINDOW_SIZE = 4, SETTINGS_MAX_FRAME_SIZE = 5, SETTINGS_MAX_HEADER_LIST_SIZE = 6,
            SETTINGS_ENABLE_CONNECT_PROTOCOL = 8, SETTINGS_NO_RFC7540_PRIORITIES = 9;

    static final byte[] PREFACE = H1Wire.bytes("PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n");
    private static final int DEFAULT_WINDOW = 65535;
    private static final int MAX_WINDOW = Integer.MAX_VALUE;
    private static final int LOCAL_MAX_FRAME = 16384;
    private static final int MAX_CONTINUATIONS = 8;
    private static final long RESET_BURST = 1000, RESET_RATE = 33;
    private static final int MAX_OUTBOUND_ACK = 1000;
    private static final int MAX_SETTINGS = 32;

    /** What the session reports (Http2.cpp {@code Cb}). */
    interface Callbacks {
        /** A request HEADERS opens stream {@code sid}. */
        void beginHeaders(int sid);

        /** One field of the request ({@code trailer} false) or its trailers. */
        void header(int sid, boolean trailer, String name, String value);

        /** A HEADERS (request or trailers) or DATA frame was received; {@code end} for END_STREAM. */
        void frameRecv(int type, int sid, boolean requestHeaders, boolean end);

        void dataChunk(int sid, byte[] b, int off, int len);

        void streamClose(int sid, int code);

        /** A HEADERS or DATA frame with END_STREAM was framed for {@code sid}. */
        void frameSend(int sid);

        /** A HEADERS or DATA frame of {@code sid} cannot be sent. */
        void frameNotSend(int sid);

        /** Response data for {@code sid}, at most {@code max} bytes; see {@link DataResult}. */
        DataResult readData(int sid, int max);
    }

    /** {@code readData}'s answer: bytes (may be empty), EOF, or deferred (nothing now, resumed later). */
    record DataResult(byte[] bytes, boolean eof, boolean deferred) {}

    /** The session's view of one stream. */
    private static final class S {
        final int id;
        boolean shutRd;
        boolean shutWr;
        long recvWindow;
        long consumed;
        long sendWindow;
        // HTTP messaging state.
        int httpFlags;
        long contentLength = -1;
        long recvContentLength;
        boolean failed;
        // The response.
        boolean dataPending;
        boolean deferred;
        boolean rstQueued;

        S(int id, long recvWindow, long sendWindow) {
            this.id = id;
            this.recvWindow = recvWindow;
            this.sendWindow = sendWindow;
        }
    }

    // HTTP flags (nghttp2_http.h).
    private static final int F_AUTHORITY = 1, F_METHOD = 2, F_PATH = 4, F_SCHEME = 8, F_PROTOCOL = 16, F_HOST = 32,
            F_METH_CONNECT = 64, F_METH_HEAD = 128, F_METH_OPTIONS = 256, F_PATH_REGULAR = 512,
            F_PATH_ASTERISK = 1024, F_SCHEME_HTTP = 2048, F_PSEUDO_DISALLOWED = 4096;

    private final Callbacks cb;
    private final Hpack.Decoder decoder = new Hpack.Decoder();
    private final Hpack.Encoder encoder = new Hpack.Encoder();
    private final Map<Integer, S> streams = new HashMap<>();

    // Settings.
    private long localInitialWindow = DEFAULT_WINDOW;
    private long pendingInitialWindow = DEFAULT_WINDOW;
    private long localMaxConcurrent = Long.MAX_VALUE;
    private long pendingMaxConcurrent = Long.MAX_VALUE;
    private boolean enableConnectProtocol;
    private final ArrayDeque<long[][]> pendingSettings = new ArrayDeque<>();
    private long peerInitialWindow = DEFAULT_WINDOW;
    private int peerMaxFrame = 16384;

    // Connection flow control.
    private long recvConnWindow = DEFAULT_WINDOW;
    private long connConsumed;
    private long sendConnWindow = DEFAULT_WINDOW;

    private int lastRecvStreamId;
    private int lastProcStreamId;

    // GOAWAY.
    private boolean goawaySubmitted;
    private boolean goawaySent;
    private boolean goawayRecv;
    private boolean termOnSend;
    private boolean termSent;

    // Input.
    private int prefaceLeft = PREFACE.length;
    private boolean settingsSeen;
    private final ByteArrayOutputStream frameBuf = new ByteArrayOutputStream();
    private final ByteArrayOutputStream headerBlock = new ByteArrayOutputStream();
    private int blockSid;
    private int blockFlags;
    private int continuations;
    private boolean expectContinuation;

    // Output.
    private final ArrayDeque<byte[]> ctrl = new ArrayDeque<>();
    /** Queued HEADERS of responses: the stream id, the fields, whether END_STREAM goes with them. */
    private record HeadersItem(int sid, List<Header> fields, boolean end) {}

    private final ArrayDeque<Object> regular = new ArrayDeque<>();
    private final LinkedHashSet<Integer> dataStreams = new LinkedHashSet<>();
    private int outboundAcks;

    // Reset rate limit (nghttp2_ratelim).
    private long rlVal = RESET_BURST;
    private long rlStamp;
    private final java.util.function.LongSupplier nowSec;

    H2Session(Callbacks cb, java.util.function.LongSupplier nowSec) {
        this.cb = cb;
        this.nowSec = nowSec;
        this.rlStamp = nowSec.getAsLong();
    }

    // --- submission ---------------------------------------------------------------------------------

    /** {@code nghttp2_submit_settings}; queued first. Values apply to receiving once the peer acknowledges. */
    void submitSettings(long[][] iv) {
        ByteArrayOutputStream p = new ByteArrayOutputStream();
        for (long[] e : iv) {
            p.write((int) (e[0] >> 8));
            p.write((int) e[0]);
            for (int k = 3; k >= 0; k--) {
                p.write((int) (e[1] >> (8 * k)));
            }
            if (e[0] == SETTINGS_ENABLE_CONNECT_PROTOCOL) {
                enableConnectProtocol = e[1] == 1;
            } else if (e[0] == SETTINGS_MAX_CONCURRENT_STREAMS) {
                pendingMaxConcurrent = e[1];
            } else if (e[0] == SETTINGS_INITIAL_WINDOW_SIZE) {
                pendingInitialWindow = e[1];
            }
        }
        pendingSettings.add(iv);
        ctrl.add(frame(SETTINGS, 0, 0, p.toByteArray()));
    }

    /** {@code nghttp2_submit_response2}: HEADERS, with END_STREAM when {@code data} is false. */
    boolean submitResponse(int sid, List<Header> fields, boolean data) {
        S s = streams.get(sid);
        if (s == null || s.shutWr || s.rstQueued) {
            return false;
        }
        regular.add(new HeadersItem(sid, fields, !data));
        if (data) {
            s.dataPending = true;
            s.deferred = false;
        }
        return true;
    }

    /** {@code nghttp2_submit_rst_stream}. */
    void submitRst(int sid, int code) {
        S s = streams.get(sid);
        if (s == null || s.rstQueued) {
            return;
        }
        s.rstQueued = true;
        regular.add(new int[] {sid, code});
    }

    /** {@code nghttp2_submit_goaway}. */
    void submitGoaway(int lastSid, int code) {
        goawaySubmitted = true;
        regular.add(new long[] {lastSid, code, 0});
    }

    /** {@code nghttp2_session_terminate_session}: GOAWAY, after which the session ends. */
    void terminate(int code) {
        if (termOnSend || termSent) {
            return;
        }
        goawaySubmitted = true;
        termOnSend = true;
        ctrl.add(goawayFrame(lastProcStreamId, code));
    }

    int lastProcStreamId() {
        return lastProcStreamId;
    }

    /** {@code nghttp2_session_resume_data}. */
    void resumeData(int sid) {
        S s = streams.get(sid);
        if (s != null && s.deferred) {
            s.deferred = false;
            dataStreams.add(sid);
        }
    }

    /** {@code nghttp2_session_consume_stream}. */
    void consumeStream(int sid, long n) {
        S s = streams.get(sid);
        if (s == null || n <= 0) {
            return;
        }
        s.consumed += n;
        if (!s.shutRd && s.consumed > 0 && s.consumed >= localInitialWindow / 2) {
            ctrl.add(windowUpdate(sid, s.consumed));
            s.recvWindow += s.consumed;
            s.consumed = 0;
        }
    }

    /** {@code nghttp2_session_consume_connection}. */
    void consumeConnection(long n) {
        if (n <= 0) {
            return;
        }
        connConsumed += n;
        if (connConsumed >= DEFAULT_WINDOW / 2) {
            ctrl.add(windowUpdate(0, connConsumed));
            recvConnWindow += connConsumed;
            connConsumed = 0;
        }
    }

    /** {@code nghttp2_session_consume}: both. */
    void consume(int sid, long n) {
        consumeConnection(n);
        consumeStream(sid, n);
    }

    boolean remoteClosed(int sid) {
        S s = streams.get(sid);
        return s == null || s.shutRd;
    }

    boolean wantRead() {
        if (termSent) {
            return false;
        }
        if (!streams.isEmpty()) {
            return true;
        }
        return !goawaySent && !goawayRecv;
    }

    boolean wantWrite() {
        if (termSent) {
            return false;
        }
        if (!ctrl.isEmpty() || !regular.isEmpty()) {
            return true;
        }
        if (sendConnWindow > 0) {
            for (int sid : dataStreams) {
                S s = streams.get(sid);
                if (s != null && s.dataPending && !s.deferred && s.sendWindow > 0) {
                    return true;
                }
            }
        }
        return false;
    }

    // --- receiving ------------------------------------------------------------------------------------

    /** The frame-level problem that ends the session (nghttp2's fatal errors): bad preface, ack flood. */
    static final class Fatal extends Exception {
        private static final long serialVersionUID = 1L;

        Fatal(String m) {
            super(m);
        }
    }

    /** Feeds {@code len} bytes (the preface, or part of exactly one frame). */
    void recv(byte[] b, int off, int len) throws Fatal {
        if (prefaceLeft > 0) {
            for (int i = 0; i < len; i++) {
                if (b[off + i] != PREFACE[PREFACE.length - prefaceLeft + i]) {
                    throw new Fatal("bad client magic");
                }
            }
            prefaceLeft -= len;
            return;
        }
        frameBuf.write(b, off, len);
        byte[] f = frameBuf.toByteArray();
        if (f.length < 9) {
            return;
        }
        int flen = ((f[0] & 0xFF) << 16) | ((f[1] & 0xFF) << 8) | (f[2] & 0xFF);
        if (f.length < 9 + flen) {
            return;
        }
        frameBuf.reset();
        if (termOnSend || termSent) {
            return; // the session is ending: input is ignored
        }
        int type = f[3] & 0xFF;
        int flags = f[4] & 0xFF;
        int sid = (((f[5] & 0x7F) << 24) | ((f[6] & 0xFF) << 16) | ((f[7] & 0xFF) << 8) | (f[8] & 0xFF));
        if (flen > LOCAL_MAX_FRAME) {
            connError(FRAME_SIZE_ERROR);
            return;
        }
        if (!settingsSeen) {
            if (type != SETTINGS || (flags & FLAG_ACK) != 0) {
                connError(PROTOCOL_ERROR);
                return;
            }
            settingsSeen = true;
        }
        if (expectContinuation && (type != CONTINUATION || sid != blockSid)) {
            connError(PROTOCOL_ERROR);
            return;
        }
        switch (type) {
            case DATA -> onData(flags, sid, f, 9, flen);
            case HEADERS -> onHeaders(flags, sid, f, 9, flen);
            case PRIORITY -> onPriority(sid, f, 9, flen);
            case RST_STREAM -> onRst(sid, f, flen);
            case SETTINGS -> onSettings(flags, sid, f, flen);
            case PUSH_PROMISE -> connError(PROTOCOL_ERROR);
            case PING -> onPing(flags, sid, f, flen);
            case GOAWAY -> {
                if (sid != 0) {
                    connError(PROTOCOL_ERROR);
                } else if (flen < 8) {
                    connError(FRAME_SIZE_ERROR);
                } else {
                    goawayRecv = true;
                }
            }
            case WINDOW_UPDATE -> onWindowUpdate(sid, f, flen);
            case CONTINUATION -> onContinuation(flags, sid, f, 9, flen);
            default -> {
                // Unknown frame types are ignored (RFC 9113 §4.1).
            }
        }
        if (outboundAcks > MAX_OUTBOUND_ACK) {
            throw new Fatal("flooded");
        }
    }

    private boolean isIdle(int sid) {
        return (sid & 1) == 1 && sid > lastRecvStreamId;
    }

    private void connError(int code) {
        terminate(code);
    }

    private void streamError(int sid, int code) {
        S s = streams.get(sid);
        if (s != null) {
            s.failed = true;
            submitRst(sid, code);
        } else {
            regular.add(new int[] {sid, code});
        }
    }

    private void onData(int flags, int sid, byte[] f, int off, int len) {
        if (sid == 0) {
            connError(PROTOCOL_ERROR);
            return;
        }
        int pad = 0;
        int start = off;
        if ((flags & FLAG_PADDED) != 0) {
            if (len < 1) {
                connError(FRAME_SIZE_ERROR);
                return;
            }
            pad = f[off] & 0xFF;
            start = off + 1;
            if (pad + 1 > len) {
                connError(PROTOCOL_ERROR);
                return;
            }
        }
        if (len > recvConnWindow) {
            connError(FLOW_CONTROL_ERROR);
            return;
        }
        recvConnWindow -= len;
        int dataLen = len - (start - off) - pad;
        S s = streams.get(sid);
        if (s == null) {
            if (isIdle(sid) || (sid & 1) == 0 && sid != 0) {
                connError(PROTOCOL_ERROR);
                return;
            }
            consumeConnection(len); // a closed stream's DATA only uses the connection window
            return;
        }
        if (s.shutRd) {
            consumeConnection(len);
            connError(STREAM_CLOSED);
            return;
        }
        if (len > s.recvWindow) {
            consumeConnection(len);
            streamError(sid, FLOW_CONTROL_ERROR);
            return;
        }
        s.recvWindow -= len;
        // Padding is given back at once, as nghttp2 does.
        int padBytes = len - dataLen;
        if (padBytes > 0) {
            consume(sid, padBytes);
        }
        if (s.failed || s.rstQueued) {
            consume(sid, dataLen);
            return;
        }
        s.recvContentLength += dataLen;
        if (s.contentLength != -1 && s.recvContentLength > s.contentLength) {
            consume(sid, dataLen);
            streamError(sid, PROTOCOL_ERROR);
            return;
        }
        if (dataLen > 0) {
            cb.dataChunk(sid, f, start, dataLen);
        }
        boolean end = (flags & FLAG_END_STREAM) != 0;
        if (end) {
            if (s.contentLength != -1 && s.contentLength != s.recvContentLength) {
                streamError(sid, PROTOCOL_ERROR);
                return;
            }
            s.shutRd = true;
        }
        cb.frameRecv(DATA, sid, false, end);
        maybeClose(sid);
    }

    private void onHeaders(int flags, int sid, byte[] f, int off, int len) {
        if (sid == 0) {
            connError(PROTOCOL_ERROR);
            return;
        }
        int start = off;
        int pad = 0;
        if ((flags & FLAG_PADDED) != 0) {
            if (len < 1) {
                connError(FRAME_SIZE_ERROR);
                return;
            }
            pad = f[off] & 0xFF;
            start++;
        }
        if ((flags & FLAG_PRIORITY) != 0) {
            if (start + 5 > off + len) {
                connError(FRAME_SIZE_ERROR);
                return;
            }
            int dep = ((f[start] & 0x7F) << 24) | ((f[start + 1] & 0xFF) << 16) | ((f[start + 2] & 0xFF) << 8)
                    | (f[start + 3] & 0xFF);
            if (dep == sid) {
                connError(PROTOCOL_ERROR);
                return;
            }
            start += 5;
        }
        int blockLen = off + len - start - pad;
        if (blockLen < 0) {
            connError(PROTOCOL_ERROR);
            return;
        }
        headerBlock.reset();
        headerBlock.write(f, start, blockLen);
        blockSid = sid;
        blockFlags = flags;
        continuations = 0;
        if ((flags & FLAG_END_HEADERS) == 0) {
            expectContinuation = true;
            return;
        }
        headerBlockDone();
    }

    private void onContinuation(int flags, int sid, byte[] f, int off, int len) {
        if (!expectContinuation) {
            connError(PROTOCOL_ERROR);
            return;
        }
        if (++continuations > MAX_CONTINUATIONS) {
            connError(PROTOCOL_ERROR); // NGHTTP2_ERR_TOO_MANY_CONTINUATIONS ends the session
            return;
        }
        headerBlock.write(f, off, len);
        if ((flags & FLAG_END_HEADERS) != 0) {
            expectContinuation = false;
            headerBlockDone();
        }
    }

    private void headerBlockDone() {
        int sid = blockSid;
        boolean end = (blockFlags & FLAG_END_STREAM) != 0;
        byte[] block = headerBlock.toByteArray();
        List<Header> fields;
        try {
            fields = decoder.decode(block, 0, block.length);
        } catch (Hpack.HpackException e) {
            connError(COMPRESSION_ERROR);
            return;
        }
        S s = streams.get(sid);
        if (s == null) {
            if ((sid & 1) == 0) {
                connError(PROTOCOL_ERROR);
                return;
            }
            if (sid <= lastRecvStreamId) {
                return; // a closed stream: ignored (nghttp2 NGHTTP2_ERR_IGN_HEADER_BLOCK)
            }
            lastRecvStreamId = sid;
            if (streams.size() >= localMaxConcurrent) {
                connError(PROTOCOL_ERROR);
                return;
            }
            if (goawaySent || termOnSend) {
                return; // no new streams after GOAWAY
            }
            if (streams.size() >= pendingMaxConcurrent) {
                regular.add(new int[] {sid, REFUSED_STREAM});
                return;
            }
            s = new S(sid, localInitialWindow, peerInitialWindow);
            streams.put(sid, s);
            lastProcStreamId = sid;
            cb.beginHeaders(sid);
            for (Header h : fields) {
                int r = checkRequestField(s, h);
                if (r < 0) {
                    streamError(sid, PROTOCOL_ERROR);
                    return;
                }
                if (r == 0) {
                    cb.header(sid, false, h.name(), h.value());
                }
            }
            if (!requestHeadersOk(s)) {
                streamError(sid, PROTOCOL_ERROR);
                return;
            }
            if (end) {
                if (s.contentLength != -1 && s.contentLength != 0) {
                    streamError(sid, PROTOCOL_ERROR);
                    return;
                }
                s.shutRd = true;
            }
            cb.frameRecv(HEADERS, sid, true, end);
            maybeClose(sid);
            return;
        }
        if (s.shutRd) {
            connError(STREAM_CLOSED);
            return;
        }
        // Trailers.
        if (!end) {
            streamError(sid, PROTOCOL_ERROR);
            return;
        }
        for (Header h : fields) {
            if (!h.name().isEmpty() && h.name().charAt(0) == ':') {
                streamError(sid, PROTOCOL_ERROR);
                return;
            }
            cb.header(sid, true, h.name(), h.value());
        }
        if (s.contentLength != -1 && s.contentLength != s.recvContentLength) {
            streamError(sid, PROTOCOL_ERROR);
            return;
        }
        s.shutRd = true;
        cb.frameRecv(HEADERS, sid, false, true);
        maybeClose(sid);
    }

    // --- nghttp2_http.c ---------------------------------------------------------------------------------

    private static final String METHOD_CHARS = "!#$%&'*+-.^_`|~";
    private static final String AUTHORITY_CHARS = "!$%&'()*+,-.:;=[]_~";

    private static boolean alnum(char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    }

    private static boolean checkAuthority(String v) {
        for (int i = 0; i < v.length(); i++) {
            char c = v.charAt(i);
            if (!alnum(c) && AUTHORITY_CHARS.indexOf(c) < 0) {
                return false;
            }
        }
        return true;
    }

    private static boolean checkMethod(String v) {
        if (v.isEmpty()) {
            return false;
        }
        for (int i = 0; i < v.length(); i++) {
            char c = v.charAt(i);
            if (!alnum(c) && METHOD_CHARS.indexOf(c) < 0) {
                return false;
            }
        }
        return true;
    }

    private static boolean checkPath(String v) {
        for (int i = 0; i < v.length(); i++) {
            char c = v.charAt(i);
            if (!((c > 0x20 && c < 0x7F) || c >= 0x80)) {
                return false;
            }
        }
        return true;
    }

    private static boolean checkScheme(String v) {
        if (v.isEmpty() || !Character.isLetter(v.charAt(0)) || v.charAt(0) >= 0x80) {
            return false;
        }
        for (int i = 1; i < v.length(); i++) {
            char c = v.charAt(i);
            if (!alnum(c) && c != '+' && c != '-' && c != '.') {
                return false;
            }
        }
        return true;
    }

    /** {@code nghttp2_check_header_value}: HTAB, SP, VCHAR, obs-text. */
    static boolean checkValue(String v) {
        for (int i = 0; i < v.length(); i++) {
            char c = v.charAt(i);
            if (!(c == '\t' || (c >= 0x20 && c < 0x7F) || c >= 0x80)) {
                return false;
            }
        }
        return true;
    }

    private static boolean checkValue9113(String v) {
        if (v.isEmpty()) {
            return true;
        }
        char a = v.charAt(0);
        char z = v.charAt(v.length() - 1);
        if (a == ' ' || a == '\t' || z == ' ' || z == '\t') {
            return false;
        }
        return checkValue(v);
    }

    /** {@code nghttp2_check_header_name} (VALID_HD_NAME_CHARS): 1 valid, 0 invalid, 2 has an upper-case letter. */
    static int nameClass(String n) {
        int r = 1;
        for (int i = 0; i < n.length(); i++) {
            char c = n.charAt(i);
            if (c >= 'A' && c <= 'Z') {
                return 2;
            }
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || "!#$%&'*+-.^_`|~".indexOf(c) >= 0)) {
                r = 0;
            }
        }
        return r;
    }

    private static boolean pseudoOnce(S s, String v, int flag) {
        if ((s.httpFlags & flag) != 0 || v.isEmpty()) {
            return false;
        }
        s.httpFlags |= flag;
        return true;
    }

    /** {@code nghttp2_http_on_header} for a request: -1 resets the stream, 1 ignores the field, 0 keeps it. */
    private int checkRequestField(S s, Header h) {
        String n = h.name();
        String v = h.value();
        if (n.isEmpty()) {
            s.httpFlags |= F_PSEUDO_DISALLOWED;
            return 1;
        }
        if (n.charAt(0) == ':') {
            if ((s.httpFlags & F_PSEUDO_DISALLOWED) != 0) {
                return -1;
            }
            switch (n) {
                case ":authority":
                    return checkAuthority(v) && pseudoOnce(s, v, F_AUTHORITY) ? 0 : -1;
                case ":method":
                    if (!checkMethod(v) || !pseudoOnce(s, v, F_METHOD)) {
                        return -1;
                    }
                    if (v.equals("HEAD")) {
                        s.httpFlags |= F_METH_HEAD;
                    } else if (v.equals("CONNECT")) {
                        s.httpFlags |= F_METH_CONNECT;
                    } else if (v.equals("OPTIONS")) {
                        s.httpFlags |= F_METH_OPTIONS;
                    }
                    return 0;
                case ":path":
                    if (!checkPath(v) || !pseudoOnce(s, v, F_PATH)) {
                        return -1;
                    }
                    if (v.charAt(0) == '/') {
                        s.httpFlags |= F_PATH_REGULAR;
                    } else if (v.equals("*")) {
                        s.httpFlags |= F_PATH_ASTERISK;
                    }
                    return 0;
                case ":scheme":
                    if (!checkScheme(v) || !pseudoOnce(s, v, F_SCHEME)) {
                        return -1;
                    }
                    if (v.equalsIgnoreCase("http") || v.equalsIgnoreCase("https")) {
                        s.httpFlags |= F_SCHEME_HTTP;
                    }
                    return 0;
                case ":protocol":
                    if (!enableConnectProtocol || !pseudoOnce(s, v, F_PROTOCOL)) {
                        return -1;
                    }
                    return checkValue9113(v) ? 0 : -1;
                default:
                    return -1;
            }
        }
        s.httpFlags |= F_PSEUDO_DISALLOWED;
        int nc = nameClass(n);
        if (nc == 0) {
            return 1;
        }
        if (nc == 2) {
            return -1;
        }
        switch (n) {
            case "host":
                if (!checkAuthority(v)) {
                    return 1;
                }
                return pseudoOnce(s, v, F_HOST) ? 0 : -1;
            case "content-length": {
                if (s.contentLength != -1) {
                    return -1;
                }
                long x = parseUint(v);
                if (x == -1) {
                    return -1;
                }
                s.contentLength = x;
                return 0;
            }
            case "connection", "keep-alive", "proxy-connection", "transfer-encoding", "upgrade":
                return -1;
            case "te":
                return v.equalsIgnoreCase("trailers") ? 0 : -1;
            case "priority":
                return checkValue9113(v) ? 0 : 1;
            default:
                return checkValue9113(v) ? 0 : 1;
        }
    }

    private static long parseUint(String v) {
        if (v.isEmpty()) {
            return -1;
        }
        long n = 0;
        for (int i = 0; i < v.length(); i++) {
            char c = v.charAt(i);
            if (c < '0' || c > '9') {
                return -1;
            }
            if (n > (Long.MAX_VALUE - (c - '0')) / 10) {
                return -1;
            }
            n = n * 10 + (c - '0');
        }
        return n;
    }

    /** {@code nghttp2_http_on_request_headers}. */
    private boolean requestHeadersOk(S s) {
        int fl = s.httpFlags;
        if ((fl & F_PROTOCOL) == 0 && (fl & F_METH_CONNECT) != 0) {
            if ((fl & (F_SCHEME | F_PATH)) != 0 || (fl & F_AUTHORITY) == 0) {
                return false;
            }
            s.contentLength = -1;
            return true;
        }
        if ((fl & (F_METHOD | F_PATH | F_SCHEME)) != (F_METHOD | F_PATH | F_SCHEME)
                || (fl & (F_AUTHORITY | F_HOST)) == 0) {
            return false;
        }
        if ((fl & F_PROTOCOL) != 0 && ((fl & F_METH_CONNECT) == 0 || (fl & F_AUTHORITY) == 0)) {
            return false;
        }
        // check_path: for http(s), a regular path, or * for OPTIONS.
        return (fl & F_SCHEME_HTTP) == 0 || (fl & F_PATH_REGULAR) != 0
                || ((fl & F_METH_OPTIONS) != 0 && (fl & F_PATH_ASTERISK) != 0);
    }

    // --- other frames -----------------------------------------------------------------------------------

    private void onPriority(int sid, byte[] f, int off, int len) {
        if (sid == 0) {
            connError(PROTOCOL_ERROR);
            return;
        }
        if (len != 5) {
            streamError(sid, FRAME_SIZE_ERROR);
            return;
        }
        int dep = ((f[off] & 0x7F) << 24) | ((f[off + 1] & 0xFF) << 16) | ((f[off + 2] & 0xFF) << 8)
                | (f[off + 3] & 0xFF);
        if (dep == sid) {
            streamError(sid, PROTOCOL_ERROR);
        }
        // RFC 7540 priorities are off (SETTINGS_NO_RFC7540_PRIORITIES): nothing else to do.
    }

    private void onRst(int sid, byte[] f, int len) {
        if (len != 4) {
            connError(FRAME_SIZE_ERROR);
            return;
        }
        if (sid == 0 || isIdle(sid) || ((sid & 1) == 0)) {
            connError(PROTOCOL_ERROR);
            return;
        }
        int code = ((f[9] & 0xFF) << 24) | ((f[10] & 0xFF) << 16) | ((f[11] & 0xFF) << 8) | (f[12] & 0xFF);
        S s = streams.get(sid);
        if (s != null) {
            s.shutRd = true;
            closeStream(sid, code);
        }
        // session_update_stream_reset_ratelim
        if (!goawaySubmitted) {
            long now = nowSec.getAsLong();
            if (now != rlStamp) {
                long d = now > rlStamp ? now - rlStamp : 1;
                rlStamp = now;
                rlVal = Math.min(RESET_BURST, rlVal + RESET_RATE * d);
            }
            if (rlVal < 1) {
                goawaySubmitted = true;
                regular.add(new long[] {lastRecvStreamId, INTERNAL_ERROR, 0});
            } else {
                rlVal--;
            }
        }
    }

    private void onSettings(int flags, int sid, byte[] f, int len) {
        if (sid != 0) {
            connError(PROTOCOL_ERROR);
            return;
        }
        if ((flags & FLAG_ACK) != 0) {
            if (len != 0) {
                connError(FRAME_SIZE_ERROR);
                return;
            }
            long[][] iv = pendingSettings.poll();
            if (iv == null) {
                connError(PROTOCOL_ERROR);
                return;
            }
            for (long[] e : iv) {
                if (e[0] == SETTINGS_INITIAL_WINDOW_SIZE) {
                    long delta = e[1] - localInitialWindow;
                    localInitialWindow = e[1];
                    for (S s : streams.values()) {
                        s.recvWindow += delta;
                    }
                } else if (e[0] == SETTINGS_MAX_CONCURRENT_STREAMS) {
                    localMaxConcurrent = e[1];
                }
            }
            return;
        }
        if (len % 6 != 0) {
            connError(FRAME_SIZE_ERROR);
            return;
        }
        if (len / 6 > MAX_SETTINGS) {
            connError(ENHANCE_YOUR_CALM);
            return;
        }
        for (int i = 0; i < len; i += 6) {
            int id = ((f[9 + i] & 0xFF) << 8) | (f[10 + i] & 0xFF);
            long v = ((f[11 + i] & 0xFFL) << 24) | ((f[12 + i] & 0xFFL) << 16) | ((f[13 + i] & 0xFFL) << 8)
                    | (f[14 + i] & 0xFFL);
            switch (id) {
                case SETTINGS_HEADER_TABLE_SIZE -> encoder.tableSizeChanged();
                case SETTINGS_ENABLE_PUSH -> {
                    if (v > 1) {
                        connError(PROTOCOL_ERROR);
                        return;
                    }
                }
                case SETTINGS_INITIAL_WINDOW_SIZE -> {
                    if (v > MAX_WINDOW) {
                        connError(FLOW_CONTROL_ERROR);
                        return;
                    }
                    long delta = v - peerInitialWindow;
                    for (S s : streams.values()) {
                        if (s.sendWindow + delta > MAX_WINDOW) {
                            connError(FLOW_CONTROL_ERROR);
                            return;
                        }
                    }
                    peerInitialWindow = v;
                    for (S s : streams.values()) {
                        s.sendWindow += delta;
                        if (s.sendWindow > 0 && s.dataPending && !s.deferred) {
                            dataStreams.add(s.id);
                        }
                    }
                }
                case SETTINGS_MAX_FRAME_SIZE -> {
                    if (v < 16384 || v > 16777215) {
                        connError(PROTOCOL_ERROR);
                        return;
                    }
                    peerMaxFrame = (int) v;
                }
                case SETTINGS_ENABLE_CONNECT_PROTOCOL, SETTINGS_NO_RFC7540_PRIORITIES -> {
                    if (v > 1) {
                        connError(PROTOCOL_ERROR);
                        return;
                    }
                }
                default -> {
                    // MAX_CONCURRENT_STREAMS and MAX_HEADER_LIST_SIZE limit what we send; unknown ids are ignored.
                }
            }
        }
        ctrl.add(frame(SETTINGS, FLAG_ACK, 0, new byte[0]));
        outboundAcks++;
    }

    private void onPing(int flags, int sid, byte[] f, int len) {
        if (sid != 0) {
            connError(PROTOCOL_ERROR);
            return;
        }
        if (len != 8) {
            connError(FRAME_SIZE_ERROR);
            return;
        }
        if ((flags & FLAG_ACK) != 0) {
            return;
        }
        byte[] p = new byte[8];
        System.arraycopy(f, 9, p, 0, 8);
        ctrl.add(frame(PING, FLAG_ACK, 0, p));
        outboundAcks++;
    }

    private void onWindowUpdate(int sid, byte[] f, int len) {
        if (len != 4) {
            connError(FRAME_SIZE_ERROR);
            return;
        }
        long inc = ((f[9] & 0x7FL) << 24) | ((f[10] & 0xFFL) << 16) | ((f[11] & 0xFFL) << 8) | (f[12] & 0xFFL);
        if (sid == 0) {
            if (inc == 0) {
                connError(PROTOCOL_ERROR);
                return;
            }
            if (sendConnWindow + inc > MAX_WINDOW) {
                connError(FLOW_CONTROL_ERROR);
                return;
            }
            sendConnWindow += inc;
            return;
        }
        if (isIdle(sid)) {
            connError(PROTOCOL_ERROR);
            return;
        }
        S s = streams.get(sid);
        if (s == null) {
            return;
        }
        if (inc == 0) {
            streamError(sid, PROTOCOL_ERROR);
            return;
        }
        if (s.sendWindow + inc > MAX_WINDOW) {
            streamError(sid, FLOW_CONTROL_ERROR);
            return;
        }
        s.sendWindow += inc;
        if (s.dataPending && !s.deferred) {
            dataStreams.add(sid);
        }
    }

    // --- stream lifetime ----------------------------------------------------------------------------------

    private void maybeClose(int sid) {
        S s = streams.get(sid);
        if (s != null && s.shutRd && s.shutWr) {
            closeStream(sid, NO_ERROR);
        }
    }

    private void closeStream(int sid, int code) {
        S s = streams.remove(sid);
        if (s == null) {
            return;
        }
        dataStreams.remove(sid);
        // Queued HEADERS of the stream are not sent.
        boolean dropped = false;
        for (Iterator<Object> it = regular.iterator(); it.hasNext();) {
            Object o = it.next();
            if (o instanceof HeadersItem h && h.sid() == sid) {
                it.remove();
                dropped = true;
            }
        }
        if (dropped || s.dataPending) {
            cb.frameNotSend(sid);
        }
        if (s.consumed > 0) {
            s.consumed = 0;
        }
        cb.streamClose(sid, code);
    }

    // --- sending ------------------------------------------------------------------------------------------

    private static byte[] frame(int type, int flags, int sid, byte[] payload) {
        byte[] out = new byte[9 + payload.length];
        out[0] = (byte) (payload.length >> 16);
        out[1] = (byte) (payload.length >> 8);
        out[2] = (byte) payload.length;
        out[3] = (byte) type;
        out[4] = (byte) flags;
        out[5] = (byte) ((sid >> 24) & 0x7F);
        out[6] = (byte) (sid >> 16);
        out[7] = (byte) (sid >> 8);
        out[8] = (byte) sid;
        System.arraycopy(payload, 0, out, 9, payload.length);
        return out;
    }

    private static byte[] windowUpdate(int sid, long inc) {
        return frame(WINDOW_UPDATE, 0, sid,
                new byte[] {(byte) ((inc >> 24) & 0x7F), (byte) (inc >> 16), (byte) (inc >> 8), (byte) inc});
    }

    private static byte[] goawayFrame(int lastSid, int code) {
        return frame(GOAWAY, 0, 0, new byte[] {(byte) ((lastSid >> 24) & 0x7F), (byte) (lastSid >> 16),
            (byte) (lastSid >> 8), (byte) lastSid, (byte) (code >> 24), (byte) (code >> 16), (byte) (code >> 8),
            (byte) code});
    }

    /** {@code nghttp2_session_mem_send2}: the next frames to write, or null when nothing can be sent now. */
    byte[] send() {
        if (termSent) {
            return null;
        }
        byte[] c = ctrl.poll();
        if (c != null) {
            if (c[3] == SETTINGS && (c[4] & FLAG_ACK) != 0 || c[3] == PING) {
                outboundAcks = Math.max(0, outboundAcks - 1);
            }
            if (c[3] == GOAWAY) {
                goawaySent = true;
                if (termOnSend) {
                    termSent = true;
                }
            }
            return c;
        }
        Object r;
        while ((r = regular.poll()) != null) {
            byte[] out = sendRegular(r);
            if (out.length > 0) {
                return out;
            }
        }
        return sendData();
    }

    private byte[] sendRegular(Object r) {
        if (r instanceof HeadersItem h) {
            S s = streams.get(h.sid());
            if (s == null) {
                cb.frameNotSend(h.sid());
                return new byte[0];
            }
            byte[] block = encoder.encode(h.fields());
            ByteArrayOutputStream out = new ByteArrayOutputStream(block.length + 18);
            int max = peerMaxFrame;
            int first = Math.min(block.length, max);
            int flags = (first == block.length ? FLAG_END_HEADERS : 0) | (h.end() ? FLAG_END_STREAM : 0);
            out.writeBytes(frame(HEADERS, flags, h.sid(), java.util.Arrays.copyOfRange(block, 0, first)));
            int pos = first;
            while (pos < block.length) {
                int n = Math.min(max, block.length - pos);
                out.writeBytes(frame(CONTINUATION, pos + n == block.length ? FLAG_END_HEADERS : 0, h.sid(),
                        java.util.Arrays.copyOfRange(block, pos, pos + n)));
                pos += n;
            }
            if (h.end()) {
                s.shutWr = true;
                cb.frameSend(h.sid());
                maybeClose(h.sid());
            } else if (s.dataPending) {
                dataStreams.add(h.sid());
            }
            return out.toByteArray();
        }
        if (r instanceof int[] rst) {
            byte[] fr = frame(RST_STREAM, 0, rst[0], new byte[] {(byte) (rst[1] >> 24), (byte) (rst[1] >> 16),
                (byte) (rst[1] >> 8), (byte) rst[1]});
            S s = streams.get(rst[0]);
            if (s != null) {
                closeStream(rst[0], rst[1]);
            }
            return fr;
        }
        long[] g = (long[]) r;
        goawaySent = true;
        return goawayFrame((int) g[0], (int) g[1]);
    }

    private byte[] sendData() {
        if (sendConnWindow <= 0) {
            return null;
        }
        for (Iterator<Integer> it = dataStreams.iterator(); it.hasNext();) {
            int sid = it.next();
            S s = streams.get(sid);
            if (s == null || !s.dataPending || s.deferred || s.shutWr) {
                it.remove();
                continue;
            }
            if (s.sendWindow <= 0) {
                it.remove(); // back once a WINDOW_UPDATE opens it
                continue;
            }
            // Headers of this stream not yet sent: wait.
            boolean headersQueued = false;
            for (Object o : regular) {
                if (o instanceof HeadersItem h && h.sid() == sid) {
                    headersQueued = true;
                    break;
                }
            }
            if (headersQueued) {
                continue;
            }
            int max = (int) Math.min(Math.min(s.sendWindow, sendConnWindow), peerMaxFrame);
            DataResult d = cb.readData(sid, max);
            if (d.deferred()) {
                s.deferred = true;
                it.remove();
                continue;
            }
            byte[] bytes = d.bytes();
            s.sendWindow -= bytes.length;
            sendConnWindow -= bytes.length;
            it.remove();
            byte[] fr = frame(DATA, d.eof() ? FLAG_END_STREAM : 0, sid, bytes);
            if (d.eof()) {
                s.dataPending = false;
                s.shutWr = true;
                cb.frameSend(sid);
                maybeClose(sid);
            } else {
                dataStreams.add(sid); // to the back: round robin
            }
            return fr;
        }
        return null;
    }
}
