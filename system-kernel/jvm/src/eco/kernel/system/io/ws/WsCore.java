package eco.kernel.system.io.ws;

import eco.kernel.system.io.Errno;
import eco.kernel.system.io.stream.ChannelResult;
import eco.kernel.system.io.stream.Channels;
import eco.runtime.LongDeque;
import eco.runtime.LongMap;
import java.io.ByteArrayOutputStream;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Iterator;
import java.util.List;
import java.util.function.IntConsumer;

/**
 * The state machine of one open WebSocket, independent of its transport: a line-by-line port of
 * {@code WsCore} (system-kernel/src/eco-system/WebSocket/WsProtocol.{hpp,cpp}), whose file comment is the
 * contract (input and pausing, output and fragmenting, the closing handshake, liveness, streamed receive and
 * send, permessage-deflate). Every method runs on the {@link WsReactor} thread; results leave as channel
 * results ({@link Channels#post}) and {@link WsEvents.Event}s.
 */
public final class WsCore implements WsFrame.Sink {
    /** {@code WsConfig}. */
    public static final class Config {
        public boolean server;
        /** Unsigned; -1 is "no limit" (UINT64_MAX). */
        public long maxMessage = 16L * 1024 * 1024;
        public long heartbeatInterval;
        public long heartbeatTimeout;
        public long closeTimeout = 30000;
        public long wsId;
        public boolean streamed;
        public boolean deflate;
        public long threshold;
        public boolean ourNoContext;
        public int ourBits = 15;
        public boolean peerNoContext;
        public int peerBits = 15;
    }

    /** {@code WsPort}: a transport the core runs over. Reactor thread. */
    public interface Port {
        void portWrite(byte[] bytes, IntConsumer done);

        long portOutbound();

        void portSetDeadline(int timerId, long monoMs);

        void portUpdateInterest();

        void portCloseGraceful(long drainMs);

        void portAbort();
    }

    public static final long READ_HIGH_BYTES = 1024 * 1024;
    public static final int READ_HIGH_COUNT = 1024;
    public static final long WRITE_HIGH_BYTES = 64 * 1024;
    public static final int FRAGMENT = 256 * 1024;
    public static final int BODY_CHUNK = 256 * 1024;
    public static final long DRAIN_MS = 2000;

    private static final String SOCKET_CLOSED = "socket closed";
    private static final long DEFAULT_PING_TIMEOUT_MS = 30000;

    private enum ReadEnd { NONE, EOF, ERROR }

    private static final class OutItem {
        byte[] frame = WsFrame.NONE;
        int offset;
        int opcode;
        long chan, token;
        boolean isClose;
        long streamSeq;
        boolean prepared;
        boolean compressed;
        long size;
    }

    private static final class OutStream {
        int opcode;
        boolean started;
        boolean compress;
        boolean closing;
        boolean dead;
        long closeChan, closeToken;
        final ArrayDeque<OutItem> chunks = new ArrayDeque<>();
    }

    private static final class InMsg {
        long tag;
        byte[] data = WsFrame.NONE;
        boolean ready = true;
        long bodySeq;
    }

    private static final class Ping {
        byte[] payload;
        long token;
        long sentMs;
        long deadline;
    }

    private record ReadReq(long chan, long token) {}

    private static final class Body {
        long seq;
        boolean text;
        long pairId;
        final ArrayDeque<byte[]> q = new ArrayDeque<>();
        long qBytes;
        byte[] partial = WsFrame.NONE;
        final ArrayDeque<ReadReq> reads = new ArrayDeque<>();
        ReadEnd end = ReadEnd.NONE;
        int err;
        String reason = "";
        boolean cancelled;
        boolean endDelivered;
        boolean messageDone;
    }

    private final Config cfg;
    private Port port;
    private boolean attached;
    private boolean transportGone;
    private final WsFrame.Decoder decoder;

    private boolean processing;
    private byte[] pendingIn = WsFrame.NONE;
    private boolean inputDone;
    private long rxBytes;
    private long lastRxMs;

    private boolean rxActive;
    private boolean rxCompressed;
    private boolean rxEndPending;
    private int rxOpcode;
    private long rxSize;
    private ByteArrayOutputStream rxBuf = new ByteArrayOutputStream();
    private final WsFrame.Utf8Validator rxUtf8 = new WsFrame.Utf8Validator();
    private boolean pumpingInflate;
    private WsDeflate.Inflater inflater;
    private WsDeflate.Deflater deflater;

    private Body body;
    private long bodySeq;
    private boolean held;
    private boolean discardAfterMessage;

    private final ArrayDeque<InMsg> msgQ = new ArrayDeque<>();
    private long msgQBytes;
    private final ArrayDeque<ReadReq> readReqs = new ArrayDeque<>();
    private ReadEnd readEnd = ReadEnd.NONE;
    private int readErr;
    private String readReason = "";
    private boolean readShut;
    private boolean paused;

    private final ArrayDeque<OutItem> outQ = new ArrayDeque<>();
    private boolean pumping;
    private boolean writeClosed;
    private final List<long[]> closeWaiters = new ArrayList<>();
    private final LongDeque closeOps = new LongDeque();
    /** By sequence number; walked in ascending order (sorted keys), as the TreeMap it was. */
    private final LongMap<OutStream> outStreams = new LongMap<>();

    private boolean closeQueued;
    private boolean closeSent;
    private boolean closeWritten;
    private boolean closeReceived;
    private boolean failed;
    private boolean infoSet;
    private int closeCode = WsFrame.CLOSE_ABNORMAL;
    private byte[] closeReason = WsFrame.NONE;
    private boolean clean;
    private boolean closedPosted;
    private boolean tcpClosing;

    private long pingCounter;
    private final List<Ping> pings = new ArrayList<>();
    private boolean hbPingSent;
    private long rxAtPing;
    private long hbDeadline;

    public WsCore(Config cfg) {
        this.cfg = cfg;
        this.decoder = new WsFrame.Decoder(cfg.server, cfg.streamed ? -1L : cfg.maxMessage);
        decoder.setRawData(cfg.streamed || cfg.deflate);
        decoder.setAllowRsv1(cfg.deflate);
    }

    public long wsId() {
        return cfg.wsId;
    }

    private static long now() {
        return WsReactor.nowMs();
    }

    // --- Port side ----------------------------------------------------------------------------------

    public void attach(Port p) {
        port = p;
        attached = true;
        lastRxMs = now();
        if (cfg.heartbeatInterval > 0) {
            armHeartbeat(lastRxMs + cfg.heartbeatInterval);
        }
        pumpWrites();
    }

    public void detachPort(Port p) {
        if (port == p) {
            port = null;
        }
        transportGone = true;
    }

    public boolean wantsRead() {
        return attached && !transportGone && (!paused || inputDone);
    }

    public boolean isAttached() {
        return attached;
    }

    private void updateInterest() {
        if (port != null && !transportGone) {
            port.portUpdateInterest();
        }
    }

    public void portData(byte[] data, int off, int n) {
        rxBytes += n;
        lastRxMs = now();
        if (inputDone) {
            return;
        }
        if (processing || held || pendingIn.length > 0) {
            pendingIn = concat(pendingIn, data, off, n);
            processInput();
            return;
        }
        processing = true;
        int used = decoder.feed(data, off, n, this);
        if (used < n && !inputDone && !decoder.failed()) {
            byte[] rest = Arrays.copyOfRange(data, off + used, off + n);
            pendingIn = concat(rest, pendingIn, 0, pendingIn.length);
        }
        processing = false;
        processInput();
    }

    private static byte[] concat(byte[] a, byte[] b, int off, int n) {
        if (n == 0) {
            return a;
        }
        byte[] r = Arrays.copyOf(a, a.length + n);
        System.arraycopy(b, off, r, a.length, n);
        return r;
    }

    private void processInput() {
        if (processing) {
            return;
        }
        processing = true;
        while (!inputDone && !decoder.failed() && !held && pendingIn.length > 0) {
            byte[] chunk = pendingIn;
            pendingIn = WsFrame.NONE;
            int used = decoder.feed(chunk, 0, chunk.length, this);
            if (used < chunk.length && !inputDone && !decoder.failed()) {
                byte[] rest = Arrays.copyOfRange(chunk, used, chunk.length);
                pendingIn = concat(rest, pendingIn, 0, pendingIn.length);
            }
        }
        if (inputDone || decoder.failed()) {
            pendingIn = WsFrame.NONE;
        }
        processing = false;
        if (decoder.failed() && !failed) {
            failConnection(decoder.failCode(), decoder.failText());
        }
    }

    @Override
    public void onMessage(int opcode, byte[] payload) {
        if (inputDone || readShut) {
            return;
        }
        msgQBytes += payload.length;
        InMsg m = new InMsg();
        m.tag = opcode == WsFrame.OP_TEXT ? 1 : 2;
        m.data = payload;
        msgQ.add(m);
        deliverReads();
    }

    @Override
    public void onControl(int opcode, byte[] payload) {
        if (inputDone) {
            return;
        }
        switch (opcode) {
            case WsFrame.OP_PING:
                if (!closeQueued) {
                    writeControl(WsFrame.OP_PONG, payload, null);
                }
                return;
            case WsFrame.OP_PONG: {
                long t = now();
                if (hbPingSent && payload.length == 8 && (payload[0] & 0x80) != 0) {
                    hbPingSent = false;
                    hbDeadline = 0;
                    if (cfg.heartbeatInterval > 0) {
                        armHeartbeat(t + cfg.heartbeatInterval);
                    }
                }
                int idx = -1;
                for (int i = 0; i < pings.size(); i++) {
                    if (Arrays.equals(pings.get(i).payload, payload)) {
                        idx = i;
                        break;
                    }
                }
                if (idx >= 0) {
                    List<Ping> done = new ArrayList<>(pings.subList(0, idx + 1));
                    pings.subList(0, idx + 1).clear();
                    for (Ping p : done) {
                        postPing(p.token, true, t - p.sentMs, "", "");
                    }
                }
                armPongTimer();
                return;
            }
            case WsFrame.OP_CLOSE: {
                closeReceived = true;
                inputDone = true;
                decoder.stop();
                WsFrame.CloseParse cp = WsFrame.parseClose(payload);
                if (!cp.ok) {
                    failConnection(cp.failCode, cp.failText);
                    return;
                }
                setCloseInfo(cp.code, cp.reason, true);
                if (rxActive && !rxEndPending) {
                    if (body != null && !body.messageDone) {
                        bodyFail(Errno.ECANCELED, SOCKET_CLOSED);
                    }
                    abandonRx();
                }
                endReadable(ReadEnd.EOF, 0, "");
                if (!closeQueued) {
                    closeQueued = true;
                    writeClosed = true;
                    failQueued(SOCKET_CLOSED);
                    if (port != null && !transportGone) {
                        port.portSetDeadline(WsConn.TIMER_CLOSE_HANDSHAKE, now() + cfg.closeTimeout);
                    }
                    byte[] echo = cp.code == WsFrame.CLOSE_NO_STATUS ? WsFrame.NONE
                            : WsFrame.closePayload(cp.code, WsFrame.NONE);
                    closeSent = true;
                    writeControl(WsFrame.OP_CLOSE, echo, this::closeFrameWritten);
                }
                finishIfDone();
                return;
            }
            default:
                return;
        }
    }

    public void portEof() {
        if (closeReceived || failed) {
            if (!tcpClosing && port != null) {
                tcpClosing = true;
                port.portCloseGraceful(DRAIN_MS);
            }
            return;
        }
        ended(Errno.ECONNRESET, SOCKET_CLOSED, false);
        if (!tcpClosing && port != null) {
            tcpClosing = true;
            port.portCloseGraceful(DRAIN_MS);
        }
    }

    public void portError(int err, String reason) {
        ended(err != 0 ? err : Errno.EIO, reason, true);
        if (port != null) {
            port.portAbort();
        }
    }

    public void portClosed() {
        transportGone = true;
        ended(Errno.ECANCELED, SOCKET_CLOSED, true);
    }

    // --- Raw data mode --------------------------------------------------------------------------------

    @Override
    public void onDataStart(int opcode, boolean compressed) {
        if (inputDone) {
            return;
        }
        rxActive = true;
        rxOpcode = opcode;
        rxCompressed = compressed;
        rxEndPending = false;
        rxSize = 0;
        rxBuf = new ByteArrayOutputStream();
        rxUtf8.reset();
        if (compressed && inflater == null) {
            inflater = new WsDeflate.Inflater(cfg.peerNoContext);
        }
        if (cfg.streamed) {
            startBody(opcode);
        }
    }

    @Override
    public void onDataChunk(byte[] data, int off, int n) {
        if (inputDone || !rxActive) {
            return;
        }
        if (rxCompressed) {
            inflater.push(data, off, n);
            pumpInflate();
        } else {
            deliverData(data, off, n);
        }
    }

    @Override
    public void onDataEnd() {
        if (inputDone || !rxActive) {
            return;
        }
        if (cfg.streamed) {
            if (discardAfterMessage) {
                discardAfterMessage = false;
                decoder.setDiscardData(true);
            } else {
                held = true;
                decoder.stop();
            }
        }
        if (rxCompressed) {
            inflater.finish();
            rxEndPending = true;
            pumpInflate();
        } else {
            messageComplete();
        }
        checkPause();
    }

    private void deliverData(byte[] p, int off, int n) {
        if (!rxActive || failed || (inputDone && !rxEndPending)) {
            return;
        }
        if (rxOpcode == WsFrame.OP_TEXT && !rxUtf8.feed(p, off, n)) {
            failConnection(WsFrame.CLOSE_INVALID_DATA, "invalid UTF-8 in a text message");
            return;
        }
        if (!cfg.streamed) {
            rxSize += n;
            if (Long.compareUnsigned(rxSize, cfg.maxMessage) > 0) {
                failConnection(WsFrame.CLOSE_MESSAGE_TOO_BIG, "the message is larger than maxMessageSize");
                return;
            }
            if (!readShut) {
                rxBuf.write(p, off, n);
            }
            return;
        }
        Body b = body;
        if (b == null || b.cancelled || b.end != ReadEnd.NONE) {
            return;
        }
        if (b.text) {
            b.partial = concat(b.partial, p, off, n);
            int k = WsFrame.utf8CompletePrefix(b.partial, b.partial.length);
            if (k == 0) {
                return;
            }
            b.qBytes += k;
            if (k == b.partial.length) {
                b.q.add(b.partial);
                b.partial = WsFrame.NONE;
            } else {
                b.q.add(Arrays.copyOf(b.partial, k));
                b.partial = Arrays.copyOfRange(b.partial, k, b.partial.length);
            }
        } else {
            b.qBytes += n;
            b.q.add(Arrays.copyOfRange(p, off, off + n));
        }
        deliverBody();
    }

    private void pumpInflate() {
        if (pumpingInflate) {
            return;
        }
        pumpingInflate = true;
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        while (rxActive && rxCompressed && inflater != null && !failed && (!inputDone || rxEndPending)) {
            if (cfg.streamed && body != null && !body.cancelled && body.end == ReadEnd.NONE
                    && body.qBytes >= READ_HIGH_BYTES) {
                break;
            }
            out.reset();
            WsDeflate.Inflater.Step st = inflater.step(out, WsDeflate.INFLATE_STEP);
            if (st == WsDeflate.Inflater.Step.OUTPUT) {
                byte[] b = out.toByteArray();
                deliverData(b, 0, b.length);
                continue;
            }
            if (st == WsDeflate.Inflater.Step.NEED_INPUT) {
                break;
            }
            if (st == WsDeflate.Inflater.Step.DONE) {
                messageComplete();
                break;
            }
            failConnection(WsFrame.CLOSE_INVALID_DATA, "invalid compressed data: " + inflater.error());
            break;
        }
        pumpingInflate = false;
        checkPause();
    }

    private void messageComplete() {
        if (!rxActive) {
            return;
        }
        rxActive = false;
        rxEndPending = false;
        if (rxOpcode == WsFrame.OP_TEXT && !rxUtf8.complete()) {
            failConnection(WsFrame.CLOSE_INVALID_DATA, "invalid UTF-8 in a text message");
            return;
        }
        if (!cfg.streamed) {
            byte[] payload = rxBuf.toByteArray();
            rxBuf = new ByteArrayOutputStream();
            if (readShut) {
                return;
            }
            onMessage(rxOpcode, payload);
            return;
        }
        Body b = body;
        if (b != null) {
            b.messageDone = true;
            if (b.end == ReadEnd.NONE) {
                b.end = ReadEnd.EOF;
            }
            deliverBody();
            maybeFinishBody();
        }
    }

    private void abandonRx() {
        rxActive = false;
        rxEndPending = false;
        rxBuf = new ByteArrayOutputStream();
        if (inflater != null) {
            inflater.abandonMessage();
        }
    }

    // --- Streamed bodies ------------------------------------------------------------------------------

    private void startBody(int opcode) {
        body = new Body();
        body.seq = ++bodySeq;
        body.text = opcode == WsFrame.OP_TEXT;
        InMsg m = new InMsg();
        m.tag = body.text ? 3 : 4;
        m.ready = false;
        m.bodySeq = body.seq;
        msgQ.add(m);
        WsEvents.Event ev = new WsEvents.Event();
        ev.kind = WsEvents.Kind.BODY_NEEDED;
        ev.wsId = cfg.wsId;
        ev.bodySeq = body.seq;
        ev.bodyText = body.text;
        WsEvents.post(ev);
    }

    public void bodyReady(long seq, long pairId) {
        boolean found = false;
        for (InMsg m : msgQ) {
            if (!m.ready && m.bodySeq == seq) {
                m.ready = true;
                m.data = Long.toString(pairId).getBytes(java.nio.charset.StandardCharsets.US_ASCII);
                found = true;
                break;
            }
        }
        if (found && body != null && body.seq == seq) {
            body.pairId = pairId;
        }
        if (!found) {
            WsEvents.Event ev = new WsEvents.Event();
            ev.kind = WsEvents.Kind.BODY_DISPOSE;
            ev.wsId = cfg.wsId;
            ev.pairId = pairId;
            WsEvents.post(ev);
            return;
        }
        deliverReads();
    }

    private static void postRead(long chan, long token, int err) {
        ChannelResult r = new ChannelResult(chan, token, ChannelResult.Op.READ, err);
        Channels.post(r);
    }

    public void bodyReqRead(long seq, long chan, long token) {
        if (body == null || body.seq != seq || body.cancelled) {
            postRead(chan, token, Errno.ECANCELED);
            return;
        }
        body.reads.add(new ReadReq(chan, token));
        deliverBody();
    }

    public void bodyClose(long chan, long token) {
        if (token == 0) {
            return;
        }
        Channels.post(new ChannelResult(chan, token, ChannelResult.Op.CLOSE, 0));
    }

    public void bodyCancel(long seq) {
        Body b = body;
        if (b == null || b.seq != seq || b.cancelled) {
            return;
        }
        b.cancelled = true;
        b.q.clear();
        b.qBytes = 0;
        b.partial = WsFrame.NONE;
        List<ReadReq> reqs = new ArrayList<>(b.reads);
        b.reads.clear();
        for (ReadReq rq : reqs) {
            postRead(rq.chan(), rq.token(), Errno.ECANCELED);
        }
        if (rxActive && rxCompressed) {
            pumpInflate();
        }
        maybeFinishBody();
        checkPause();
    }

    private void deliverBody() {
        Body b = body;
        if (b == null) {
            return;
        }
        while (!b.reads.isEmpty()) {
            ReadReq rq = b.reads.peekFirst();
            ChannelResult r = new ChannelResult(rq.chan(), rq.token(), ChannelResult.Op.READ, 0);
            if (!b.q.isEmpty()) {
                r.text = b.text;
                byte[] first = b.q.pollFirst();
                if (!b.q.isEmpty() && first.length + b.q.peekFirst().length <= BODY_CHUNK) {
                    ByteArrayOutputStream acc = new ByteArrayOutputStream();
                    acc.write(first, 0, first.length);
                    while (!b.q.isEmpty() && acc.size() + b.q.peekFirst().length <= BODY_CHUNK) {
                        byte[] x = b.q.pollFirst();
                        acc.write(x, 0, x.length);
                    }
                    first = acc.toByteArray();
                }
                r.bytes = first;
                b.qBytes -= first.length;
            } else if (b.end == ReadEnd.EOF) {
                r.eof = true;
                b.endDelivered = true;
            } else if (b.end == ReadEnd.ERROR) {
                r.err = b.err != 0 ? b.err : Errno.EIO;
                r.reason = b.reason;
                b.endDelivered = true;
            } else {
                break;
            }
            b.reads.pollFirst();
            Channels.post(r);
            if (b.endDelivered) {
                break;
            }
        }
        if (rxActive && rxCompressed && inflater != null && (inflater.hasInput() || rxEndPending)) {
            pumpInflate();
        }
        checkPause();
        maybeFinishBody();
    }

    private void bodyFail(int err, String reason) {
        Body b = body;
        if (b == null) {
            return;
        }
        if (b.end == ReadEnd.NONE) {
            b.end = ReadEnd.ERROR;
            b.err = err;
            b.reason = reason;
            b.partial = WsFrame.NONE;
        }
        b.messageDone = true;
        deliverBody();
    }

    private void maybeFinishBody() {
        Body b = body;
        if (b == null) {
            return;
        }
        boolean over = b.messageDone || b.end == ReadEnd.ERROR;
        if (!(b.endDelivered || (b.cancelled && over))) {
            return;
        }
        body = null;
        releaseHold();
    }

    private void releaseHold() {
        if (!held) {
            return;
        }
        held = false;
        checkPause();
        processInput();
        updateInterest();
    }

    // --- The readable ---------------------------------------------------------------------------------

    public void reqRead(long chan, long token) {
        if (readShut) {
            postRead(chan, token, Errno.ECANCELED);
            return;
        }
        readReqs.add(new ReadReq(chan, token));
        deliverReads();
    }

    private void deliverReads() {
        while (!readReqs.isEmpty()) {
            ReadReq rq = readReqs.peekFirst();
            ChannelResult r = new ChannelResult(rq.chan(), rq.token(), ChannelResult.Op.READ, 0);
            if (!msgQ.isEmpty()) {
                InMsg m = msgQ.peekFirst();
                if (!m.ready) {
                    break;
                }
                msgQBytes -= m.tag <= 2 ? m.data.length : 0;
                r.tag = m.tag;
                r.text = m.tag != 2;
                r.bytes = m.data;
                msgQ.pollFirst();
            } else if (readEnd == ReadEnd.EOF) {
                r.eof = true;
            } else if (readEnd == ReadEnd.ERROR) {
                r.err = readErr != 0 ? readErr : Errno.EIO;
                r.reason = readReason;
            } else {
                break;
            }
            readReqs.pollFirst();
            Channels.post(r);
        }
        checkPause();
    }

    private void endReadable(ReadEnd how, int err, String reason) {
        if (readEnd != ReadEnd.NONE) {
            return;
        }
        readEnd = how;
        readErr = err;
        readReason = reason;
        deliverReads();
    }

    public void readClose(long chan, long token) {
        Channels.post(new ChannelResult(chan, token, ChannelResult.Op.CLOSE, 0));
    }

    public void readShutdown() {
        readShut = true;
        if (cfg.streamed && decoder.inMessage()) {
            discardAfterMessage = true;
        } else {
            decoder.setDiscardData(true);
            if (rxActive && !cfg.streamed) {
                abandonRx();
            }
        }
        List<InMsg> q = new ArrayList<>(msgQ);
        msgQ.clear();
        for (InMsg m : q) {
            if (m.tag >= 3 && m.ready) {
                WsEvents.Event ev = new WsEvents.Event();
                ev.kind = WsEvents.Kind.BODY_DISPOSE;
                ev.wsId = cfg.wsId;
                ev.pairId = parseLongPrefix(m.data);
                WsEvents.post(ev);
            }
        }
        msgQBytes = 0;
        List<ReadReq> reqs = new ArrayList<>(readReqs);
        readReqs.clear();
        for (ReadReq rq : reqs) {
            postRead(rq.chan(), rq.token(), Errno.ECANCELED);
        }
        if (held && body != null && body.pairId == 0) {
            body.cancelled = true;
            maybeFinishBody();
        }
        if (held) {
            releaseHold();
        }
        checkPause();
    }

    private static long parseLongPrefix(byte[] b) {
        long v = 0;
        for (byte x : b) {
            if (x < '0' || x > '9') {
                break;
            }
            v = v * 10 + (x - '0');
        }
        return v;
    }

    private void checkPause() {
        boolean high = msgQBytes >= READ_HIGH_BYTES || msgQ.size() >= READ_HIGH_COUNT || held
                || (body != null && body.qBytes >= READ_HIGH_BYTES)
                || (rxActive && rxCompressed && inflater != null && inflater.hasInput());
        if (high && !paused) {
            paused = true;
            if (port != null && !transportGone) {
                port.portSetDeadline(WsConn.TIMER_HEARTBEAT, 0);
                port.portSetDeadline(WsConn.TIMER_PONG, 0);
            }
            return;
        }
        if (!high && paused) {
            paused = false;
            long t = now();
            lastRxMs = t;
            long pingTimeout = pingTimeoutMs();
            if (hbPingSent) {
                hbDeadline = t + pingTimeout;
            } else if (cfg.heartbeatInterval > 0) {
                armHeartbeat(t + cfg.heartbeatInterval);
            }
            for (Ping p : pings) {
                p.deadline = t + pingTimeout;
            }
            armPongTimer();
            updateInterest();
        }
    }

    // --- The writable ---------------------------------------------------------------------------------

    private byte[] buildFrame(boolean fin, int opcode, byte[] p, int off, int n, boolean rsv1) {
        if (cfg.server) {
            return WsFrame.encodeFrame(fin, opcode, rsv1, p, off, n, null);
        }
        byte[] mask = new byte[4];
        nextMask(mask);
        return WsFrame.encodeFrame(fin, opcode, rsv1, p, off, n, mask);
    }

    private static final ThreadLocal<byte[]> MASK_POOL = new ThreadLocal<>();
    private static final ThreadLocal<int[]> MASK_AT = ThreadLocal.withInitial(() -> new int[] {4096});

    /** {@code nextMask}: 4 bytes from a per-thread pool of 4096 random bytes. */
    private static void nextMask(byte[] out) {
        int[] at = MASK_AT.get();
        byte[] pool = MASK_POOL.get();
        if (pool == null || at[0] + 4 > 4096) {
            if (pool == null) {
                pool = new byte[4096];
                MASK_POOL.set(pool);
            }
            WsHandshake.randomBytes(pool);
            at[0] = 0;
        }
        System.arraycopy(pool, at[0], out, 0, 4);
        at[0] += 4;
    }

    private void writeControl(int opcode, byte[] payload, IntConsumer done) {
        if (port == null || transportGone) {
            if (done != null) {
                done.accept(Errno.ECANCELED);
            }
            return;
        }
        port.portWrite(buildFrame(true, opcode, payload, 0, payload.length, false), done);
    }

    public void reqWrite(long chan, long token, long tag, boolean text, byte[] bytes) {
        if (writeClosed || transportGone) {
            postWriteResult(chan, token, Errno.ECANCELED, SOCKET_CLOSED, 0);
            return;
        }
        queueMessage(tag == 1 ? WsFrame.OP_TEXT : WsFrame.OP_BINARY, bytes, chan, token);
        pumpWrites();
    }

    private void queueMessage(int opcode, byte[] bytes, long chan, long token) {
        OutItem it = new OutItem();
        it.size = bytes.length;
        it.frame = bytes;
        it.chan = chan;
        it.token = token;
        it.opcode = opcode;
        outQ.add(it);
    }

    private IntConsumer writeDone(long chan, long token, long size) {
        return err -> {
            if (err == 0) {
                postWriteResult(chan, token, 0, "", size);
            } else {
                postWriteResult(chan, token, err, err == Errno.ECANCELED ? SOCKET_CLOSED : "write " + Errno.name(err), 0);
            }
        };
    }

    private void pumpWrites() {
        if (pumping || port == null || transportGone) {
            return;
        }
        pumping = true;
        while (!outQ.isEmpty() && port != null && !transportGone && port.portOutbound() < WRITE_HIGH_BYTES) {
            OutItem it = outQ.peekFirst();
            if (it.isClose) {
                byte[] frame = it.frame;
                outQ.pollFirst();
                closeSent = true;
                port.portWrite(frame, this::closeFrameWritten);
                continue;
            }
            if (it.streamSeq != 0) {
                OutStream st = outStreams.get(it.streamSeq);
                if (st == null) {
                    outQ.pollFirst();
                    continue;
                }
                if (!st.chunks.isEmpty()) {
                    OutItem c = st.chunks.peekFirst();
                    if (!c.prepared) {
                        c.prepared = true;
                        if (st.compress) {
                            if (deflater == null) {
                                deflater = new WsDeflate.Deflater(cfg.ourBits, cfg.ourNoContext);
                            }
                            ByteArrayOutputStream z = new ByteArrayOutputStream();
                            if (!deflater.chunk(c.frame, 0, c.frame.length, z)) {
                                pumping = false;
                                failConnection(WsFrame.CLOSE_INTERNAL_ERROR, "compression failed");
                                return;
                            }
                            c.frame = z.toByteArray();
                        }
                    }
                    int n = Math.min(FRAGMENT, c.frame.length - c.offset);
                    boolean first = !st.started;
                    st.started = true;
                    byte[] frame = buildFrame(false, first ? st.opcode : WsFrame.OP_CONTINUATION, c.frame, c.offset, n,
                            first && st.compress);
                    c.offset += n;
                    if (c.offset < c.frame.length) {
                        port.portWrite(frame, null);
                        continue;
                    }
                    st.chunks.pollFirst();
                    port.portWrite(frame, writeDone(c.chan, c.token, c.size));
                    continue;
                }
                if (!st.closing) {
                    break;
                }
                boolean first = !st.started;
                boolean compressedEnd = st.compress && st.started;
                byte[] payload = compressedEnd ? new byte[] {0} : WsFrame.NONE;
                byte[] frame = buildFrame(true, first ? st.opcode : WsFrame.OP_CONTINUATION, payload, 0,
                        payload.length, false);
                if (st.compress && st.started && deflater != null) {
                    deflater.endMessage();
                }
                long chan = st.closeChan, token = st.closeToken;
                outStreams.remove(it.streamSeq);
                outQ.pollFirst();
                port.portWrite(frame, err -> {
                    ChannelResult r = new ChannelResult(chan, token, ChannelResult.Op.CLOSE, 0);
                    if (err != 0) {
                        r.err = err;
                        r.reason = SOCKET_CLOSED;
                    }
                    Channels.post(r);
                });
                continue;
            }
            if (!it.prepared) {
                it.prepared = true;
                if (cfg.deflate && it.frame.length >= cfg.threshold) {
                    if (deflater == null) {
                        deflater = new WsDeflate.Deflater(cfg.ourBits, cfg.ourNoContext);
                    }
                    ByteArrayOutputStream z = new ByteArrayOutputStream();
                    if (!deflater.message(it.frame, 0, it.frame.length, z)) {
                        pumping = false;
                        failConnection(WsFrame.CLOSE_INTERNAL_ERROR, "compression failed");
                        return;
                    }
                    it.frame = z.toByteArray();
                    it.compressed = true;
                }
            }
            int n = Math.min(FRAGMENT, it.frame.length - it.offset);
            boolean first = it.offset == 0;
            boolean fin = it.offset + n >= it.frame.length;
            byte[] frame = buildFrame(fin, first ? it.opcode : WsFrame.OP_CONTINUATION, it.frame, it.offset, n,
                    first && it.compressed);
            it.offset += n;
            if (!fin) {
                port.portWrite(frame, null);
                continue;
            }
            outQ.pollFirst();
            port.portWrite(frame, writeDone(it.chan, it.token, it.size));
        }
        pumping = false;
    }

    // --- Outgoing streams -----------------------------------------------------------------------------

    public void openOutgoing(long seq, int opcode) {
        OutStream st = new OutStream();
        st.opcode = opcode;
        st.compress = cfg.deflate;
        if (writeClosed || transportGone) {
            st.dead = true;
            outStreams.put(seq, st);
            return;
        }
        outStreams.put(seq, st);
        OutItem it = new OutItem();
        it.streamSeq = seq;
        outQ.add(it);
        pumpWrites();
    }

    public void outWrite(long seq, long chan, long token, byte[] bytes) {
        OutStream s = outStreams.get(seq);
        if (s == null || s.dead || s.closing || transportGone) {
            postWriteResult(chan, token, Errno.ECANCELED, SOCKET_CLOSED, 0);
            return;
        }
        if (bytes.length == 0) {
            postWriteResult(chan, token, 0, "", 0);
            return;
        }
        OutItem c = new OutItem();
        c.size = bytes.length;
        c.frame = bytes;
        c.chan = chan;
        c.token = token;
        s.chunks.add(c);
        pumpWrites();
    }

    public void outClose(long seq, long chan, long token) {
        OutStream s = outStreams.get(seq);
        if (s == null || s.dead || s.closing || transportGone) {
            if (s != null && s.dead) {
                outStreams.remove(seq);
            }
            ChannelResult r = new ChannelResult(chan, token, ChannelResult.Op.CLOSE, Errno.ECANCELED);
            r.reason = SOCKET_CLOSED;
            Channels.post(r);
            return;
        }
        s.closing = true;
        s.closeChan = chan;
        s.closeToken = token;
        pumpWrites();
    }

    public void outAbort(long seq) {
        OutStream s = outStreams.get(seq);
        if (s == null) {
            return;
        }
        if (s.started && !failed && !closedPosted && !transportGone) {
            failConnection(WsFrame.CLOSE_INTERNAL_ERROR, "an outgoing message stream was cancelled");
            return;
        }
        failStream(s, "the message was cancelled");
        outStreams.remove(seq);
        for (Iterator<OutItem> i = outQ.iterator(); i.hasNext();) {
            if (i.next().streamSeq == seq) {
                i.remove();
                break;
            }
        }
        pumpWrites();
    }

    private void failStream(OutStream s, String reason) {
        for (OutItem c : s.chunks) {
            postWriteResult(c.chan, c.token, Errno.ECANCELED, reason, 0);
        }
        s.chunks.clear();
        if (s.closing && s.closeToken != 0) {
            ChannelResult r = new ChannelResult(s.closeChan, s.closeToken, ChannelResult.Op.CLOSE, Errno.ECANCELED);
            r.reason = reason;
            Channels.post(r);
            s.closeToken = 0;
        }
        s.dead = true;
    }

    public void portWritable() {
        pumpWrites();
    }

    private static void postWriteResult(long chan, long token, int err, String reason, long n) {
        ChannelResult r = new ChannelResult(chan, token, ChannelResult.Op.WRITE, err);
        r.reason = reason;
        r.written = n;
        Channels.post(r);
    }

    private void failQueued(String reason) {
        List<OutItem> q = new ArrayList<>(outQ);
        outQ.clear();
        for (OutItem it : q) {
            if (it.streamSeq != 0) {
                continue;
            }
            if (!it.isClose) {
                postWriteResult(it.chan, it.token, Errno.ECANCELED, reason, 0);
            }
        }
        long[] seqs = outStreams.keys();
        Arrays.sort(seqs);
        for (long seq : seqs) {
            failStream(outStreams.get(seq), reason);
        }
    }

    public void writeClose(long chan, long token) {
        if (closeWritten || closedPosted || transportGone) {
            ChannelResult r = new ChannelResult(chan, token, ChannelResult.Op.CLOSE, 0);
            if (!clean && !closeWritten) {
                r.err = Errno.ECANCELED;
                r.reason = SOCKET_CLOSED;
            }
            Channels.post(r);
            return;
        }
        closeWaiters.add(new long[] {chan, token});
        queueGracefulClose(WsFrame.CLOSE_NORMAL, WsFrame.NONE);
    }

    public void writeShutdown() {
        if (writeClosed || failed || closedPosted || transportGone) {
            return;
        }
        failConnection(WsFrame.CLOSE_INTERNAL_ERROR, "the writable was cancelled");
    }

    public void startClose(int code, byte[] reason, long token) {
        if (closeWritten || closedPosted || transportGone) {
            postOpDone(token);
            return;
        }
        closeOps.add(token);
        queueGracefulClose(code, reason);
    }

    private void queueGracefulClose(int code, byte[] reason) {
        if (closeQueued) {
            return;
        }
        closeQueued = true;
        writeClosed = true;
        decoder.setDiscardData(true);
        if (rxActive && !rxEndPending) {
            if (body != null && !body.messageDone) {
                bodyFail(Errno.ECANCELED, SOCKET_CLOSED);
            }
            abandonRx();
        }
        releaseHold();
        byte[] payload = WsFrame.closePayload(code, reason);
        OutItem it = new OutItem();
        it.isClose = true;
        it.frame = buildFrame(true, WsFrame.OP_CLOSE, payload, 0, payload.length, false);
        outQ.add(it);
        if (port != null && !transportGone) {
            port.portSetDeadline(WsConn.TIMER_CLOSE_HANDSHAKE, now() + cfg.closeTimeout);
        }
        pumpWrites();
    }

    private void closeFrameWritten(int err) {
        if (err != 0) {
            if (!closedPosted) {
                infoSet = true;
                closeCode = WsFrame.CLOSE_ABNORMAL;
                closeReason = WsFrame.NONE;
                clean = false;
            }
            return;
        }
        closeWritten = true;
        long[] ops = closeOps.toArray();
        closeOps.clear();
        for (long t : ops) {
            postOpDone(t);
        }
        List<long[]> waiters = new ArrayList<>(closeWaiters);
        closeWaiters.clear();
        for (long[] w : waiters) {
            Channels.post(new ChannelResult(w[0], w[1], ChannelResult.Op.CLOSE, 0));
        }
        finishIfDone();
    }

    private void finishIfDone() {
        if (!closeWritten || !closeReceived || failed) {
            return;
        }
        postClosed();
        if (cfg.server && !tcpClosing && port != null && !transportGone) {
            tcpClosing = true;
            port.portCloseGraceful(DRAIN_MS);
        }
    }

    // --- Failing and ending ---------------------------------------------------------------------------

    private static String reasonFor(int code, String text) {
        switch (code) {
            case WsFrame.CLOSE_INVALID_DATA:
                return "ERR_WS_INVALID_DATA: " + text;
            case WsFrame.CLOSE_MESSAGE_TOO_BIG:
                return "ERR_WS_MESSAGE_TOO_BIG";
            case WsFrame.CLOSE_INTERNAL_ERROR:
                return "ERR_WS_INTERNAL_ERROR: " + text;
            default:
                return "ERR_WS_PROTOCOL: " + text;
        }
    }

    private static int errnoFor(int code) {
        return code == WsFrame.CLOSE_MESSAGE_TOO_BIG ? Errno.EMSGSIZE : 71 /* EPROTO */;
    }

    private void failConnection(int code, String text) {
        failWith(code, text, code, text, errnoFor(code), reasonFor(code, text));
    }

    private void failWith(int frameCode, String frameText, int infoCode, String infoReason, int readErrno,
            String readReasonText) {
        if (failed || closedPosted) {
            return;
        }
        failed = true;
        inputDone = true;
        decoder.stop();
        setCloseInfo(infoCode, WsFrame.truncateUtf8(WsFrame.utf8(infoReason), WsFrame.MAX_CONTROL_PAYLOAD - 2), false);
        if (body != null && !body.messageDone) {
            bodyFail(readErrno, readReasonText);
        }
        abandonRx();
        endReadable(ReadEnd.ERROR, readErrno, readReasonText);
        writeClosed = true;
        failQueued(SOCKET_CLOSED);
        if (!closeSent) {
            closeQueued = true;
            closeSent = true;
            writeControl(WsFrame.OP_CLOSE, WsFrame.closePayload(frameCode, WsFrame.utf8(frameText)),
                    this::closeFrameWritten);
        }
        postClosed();
        if (!tcpClosing && port != null && !transportGone) {
            tcpClosing = true;
            port.portCloseGraceful(DRAIN_MS);
        }
    }

    private void heartbeatTimeout() {
        failWith(WsFrame.CLOSE_GOING_AWAY, "", WsFrame.CLOSE_ABNORMAL, "", Errno.ETIMEDOUT, "heartbeat ETIMEDOUT");
    }

    private void ended(int err, String reason, boolean abort) {
        setCloseInfo(WsFrame.CLOSE_ABNORMAL, WsFrame.NONE, false);
        if (body != null && !body.messageDone) {
            bodyFail(err, reason);
        }
        if (rxActive) {
            abandonRx();
        }
        endReadable(ReadEnd.ERROR, err, reason);
        writeClosed = true;
        failQueued(SOCKET_CLOSED);
        if (!closeWritten && (!closeOps.isEmpty() || !closeWaiters.isEmpty())) {
            long[] ops = closeOps.toArray();
            closeOps.clear();
            for (long t : ops) {
                postOpDone(t);
            }
            List<long[]> waiters = new ArrayList<>(closeWaiters);
            closeWaiters.clear();
            for (long[] w : waiters) {
                ChannelResult r = new ChannelResult(w[0], w[1], ChannelResult.Op.CLOSE, Errno.ECANCELED);
                r.reason = SOCKET_CLOSED;
                Channels.post(r);
            }
        }
        postClosed();
    }

    public void abortNow() {
        if (port != null && !transportGone) {
            port.portAbort();
            return;
        }
        portClosed();
    }

    private void setCloseInfo(int code, byte[] reason, boolean isClean) {
        if (infoSet) {
            return;
        }
        infoSet = true;
        closeCode = code;
        closeReason = reason;
        clean = isClean;
    }

    private void postClosed() {
        if (closedPosted) {
            return;
        }
        closedPosted = true;
        setCloseInfo(WsFrame.CLOSE_ABNORMAL, WsFrame.NONE, false);
        List<Ping> ps = new ArrayList<>(pings);
        pings.clear();
        for (Ping p : ps) {
            postPing(p.token, false, 0, "ECANCELED", "ping ECANCELED: the WebSocket closed");
        }
        if (port != null && !transportGone) {
            port.portSetDeadline(WsConn.TIMER_HEARTBEAT, 0);
            port.portSetDeadline(WsConn.TIMER_PONG, 0);
        }
        hbPingSent = false;
        WsEvents.Event ev = new WsEvents.Event();
        ev.kind = WsEvents.Kind.CLOSED;
        ev.wsId = cfg.wsId;
        ev.closeCode = closeCode;
        ev.reason = closeReason;
        ev.clean = clean;
        WsEvents.post(ev);
    }

    private void postOpDone(long token) {
        if (token == 0) {
            return;
        }
        WsEvents.Event ev = new WsEvents.Event();
        ev.kind = WsEvents.Kind.OP_DONE;
        ev.token = token;
        ev.wsId = cfg.wsId;
        WsEvents.post(ev);
    }

    private void postPing(long token, boolean ok, long rtt, String code, String msg) {
        WsEvents.Event ev = new WsEvents.Event();
        ev.kind = WsEvents.Kind.PING_DONE;
        ev.token = token;
        ev.wsId = cfg.wsId;
        ev.rtt = rtt;
        ev.failed = !ok;
        ev.code = code;
        ev.message = msg;
        WsEvents.post(ev);
    }

    // --- Ping / heartbeat -----------------------------------------------------------------------------

    private static byte[] pingPayload(long n) {
        byte[] p = new byte[8];
        for (int i = 7; i >= 0; --i) {
            p[i] = (byte) (n & 0xFF);
            n >>>= 8;
        }
        return p;
    }

    public void startPing(long token) {
        if (closeQueued || closedPosted || transportGone || failed) {
            postPing(token, false, 0, "ECANCELED", "ping ECANCELED: the WebSocket is closing");
            return;
        }
        long t = now();
        long timeout = pingTimeoutMs();
        Ping p = new Ping();
        p.payload = pingPayload(++pingCounter & 0x7FFFFFFFFFFFFFFFL);
        p.token = token;
        p.sentMs = t;
        p.deadline = paused ? 0 : t + timeout;
        pings.add(p);
        armPongTimer();
        writeControl(WsFrame.OP_PING, p.payload, null);
    }

    private long pingTimeoutMs() {
        return cfg.heartbeatTimeout > 0 ? cfg.heartbeatTimeout : DEFAULT_PING_TIMEOUT_MS;
    }

    private void armHeartbeat(long at) {
        if (cfg.heartbeatInterval > 0 && port != null && !transportGone) {
            port.portSetDeadline(WsConn.TIMER_HEARTBEAT, at);
        }
    }

    private void armPongTimer() {
        if (port == null || transportGone) {
            return;
        }
        long earliest = hbPingSent ? hbDeadline : 0;
        for (Ping p : pings) {
            if (p.deadline > 0 && (earliest == 0 || p.deadline < earliest)) {
                earliest = p.deadline;
            }
        }
        port.portSetDeadline(WsConn.TIMER_PONG, earliest);
    }

    public void portTimer(int timerId) {
        long t = now();
        switch (timerId) {
            case WsConn.TIMER_HEARTBEAT: {
                if (cfg.heartbeatInterval <= 0 || closeQueued || closeReceived || failed || paused || hbPingSent) {
                    return;
                }
                if (t - lastRxMs < cfg.heartbeatInterval) {
                    armHeartbeat(lastRxMs + cfg.heartbeatInterval);
                    return;
                }
                hbPingSent = true;
                rxAtPing = rxBytes;
                hbDeadline = t + pingTimeoutMs();
                armPongTimer();
                writeControl(WsFrame.OP_PING, pingPayload((++pingCounter & 0x7FFFFFFFFFFFFFFFL) | (1L << 63)), null);
                return;
            }
            case WsConn.TIMER_PONG: {
                if (paused) {
                    return;
                }
                List<Ping> expired = new ArrayList<>();
                for (Iterator<Ping> i = pings.iterator(); i.hasNext();) {
                    Ping p = i.next();
                    if (p.deadline > 0 && p.deadline <= t) {
                        expired.add(p);
                        i.remove();
                    }
                }
                for (Ping p : expired) {
                    postPing(p.token, false, 0, "ETIMEDOUT", "ping ETIMEDOUT");
                }
                if (hbPingSent && hbDeadline > 0 && hbDeadline <= t) {
                    if (rxBytes > rxAtPing) {
                        hbPingSent = false;
                        hbDeadline = 0;
                        armHeartbeat(Math.max(t, lastRxMs + cfg.heartbeatInterval));
                    } else {
                        heartbeatTimeout();
                        return;
                    }
                }
                armPongTimer();
                return;
            }
            case WsConn.TIMER_CLOSE_HANDSHAKE:
                ended(Errno.ETIMEDOUT, SOCKET_CLOSED, true);
                if (port != null && !transportGone) {
                    port.portAbort();
                }
                return;
            default:
                return;
        }
    }
}
