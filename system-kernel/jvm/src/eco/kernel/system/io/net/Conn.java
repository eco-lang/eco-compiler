package eco.kernel.system.io.net;

import eco.kernel.system.io.Errno;
import java.io.IOException;
import java.net.SocketAddress;
import java.net.StandardProtocolFamily;
import java.net.StandardSocketOptions;
import java.net.UnixDomainSocketAddress;
import java.nio.ByteBuffer;
import java.nio.channels.SocketChannel;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.function.IntConsumer;

/**
 * One stream connection (TCP or Unix, plain or TLS) on the {@link NetReactor}: a port of {@code Conn},
 * system-kernel/src/eco-system/Socket/Conn.cpp, and of its header's contract (Conn.hpp:1-60).
 *
 * <p>Three layers: the {@link Transport} (plain bytes or TLS), the connection (this class: the channel, the queue of
 * writes, connect, close and timers) and the {@link ConnProtocol} that gives the bytes meaning (a {@link FaceProtocol}
 * until another protocol takes over). Reading is demand-driven: the channel is read only while the protocol's
 * {@code wantsRead} is true. Requested reads and writes are attempted at once and wait for readiness only when they
 * cannot complete.
 *
 * <p>Phases: a client is made Idle by {@link #makeClient}; {@link #startConnect} connects (Connecting), then the
 * transport handshakes (Handshaking) under the same deadline, and the result is reported once, as a
 * {@link SocketEvent.Kind#CONNECTED} event or to a {@link ConnectCallback}. A server connection is made by
 * {@link #makeAccepted}; {@link #beginServer} runs its handshake. An Open connection serves its protocol;
 * {@link #closeGraceful} sends the queued writes, then the FIN (TLS: close_notify first), then drains input until the
 * peer's EOF (Draining) under the drain deadline; {@link #abort} closes at once.
 *
 * <p>Threads: every member runs on the reactor thread, except {@link #makeClient} (before the connection is shared)
 * and {@link #cancelConnect} (any thread; it only changes {@link #resolved} and submits). Holds no Elm values.
 */
public final class Conn {
    /** Where a connection is in its life (Conn.hpp {@code Phase}). */
    public enum Phase { IDLE, CONNECTING, HANDSHAKING, OPEN, DRAINING, CLOSED }

    /** The deadline of the connect and the handshake (used by the connection). */
    public static final int TIMER_CONNECT = 0;
    /** The deadline of {@link #closeGraceful} (used by the connection). */
    public static final int TIMER_DRAIN = 1;
    /** Protocol timer ids, named for what they are meant for; the connection gives them no meaning. */
    public static final int TIMER_IDLE = 2, TIMER_HEADERS = 3, TIMER_REQUEST = 4, TIMER_HEARTBEAT = 5,
            TIMER_PONG = 6, TIMER_CLOSE_HANDSHAKE = 7;
    /** The number of timer ids. */
    public static final int MAX_TIMERS = 8;
    /** Queued outbound bytes below which {@link ConnProtocol#onWritable} is reported once they reached it. */
    public static final long LOW_WATERMARK = 64 * 1024;
    /** The drain time of the faces' final close, and of {@link #closeGraceful} given none. */
    public static final long FACE_DRAIN_MS = 2000;

    /** The size of one read (Conn.cpp {@code kChunk}). */
    private static final int CHUNK = 64 * 1024;
    private static final String SOCKET_CLOSED = "socket closed";

    /** What a client connects to, copied out of the Elm values ({@code ConnectSpec}, Conn.hpp:125-135). */
    public record ConnectSpec(boolean isUnix, String address, long port, long timeoutMs, boolean noDelay,
            long keepAliveSec) {}

    /** Receives a client's connect result instead of a CONNECTED event; on success the connection is Open. */
    @FunctionalInterface
    public interface ConnectCallback {
        void done(Conn c, boolean ok, String code, String message);
    }

    /** Receives a server handshake's outcome ({@link #beginServer}). */
    @FunctionalInterface
    public interface ServerDone {
        void done(Conn c, boolean ok);
    }

    private final class IoHandler extends NetReactor.Handler {
        @Override
        public void onReady(boolean readable, boolean writable, boolean error) {
            Conn.this.onReady(readable, writable, error);
        }

        @Override
        public void onTimer() {
            Conn.this.onTimer();
        }

        @Override
        public void onCloseAll() {
            Conn.this.onCloseAll();
        }
    }

    private final IoHandler handler = new IoHandler();

    // Fixed at construction.
    private boolean isUnix;
    private boolean isClient;
    private boolean isV6;
    private ConnectSpec spec;
    private Transport.Factory factory;
    private long token;
    private ConnectCallback connectCb;

    /** Which side claimed a client connect's result: 0 neither, 1 the reactor, 2 {@link #cancelConnect}. */
    public final AtomicInteger resolved = new AtomicInteger();

    // Reactor thread only.
    private SocketChannel ch;
    private Phase phase = Phase.IDLE;
    private Transport transport;
    private ServerDone serverDone;
    private SocketEvent.TlsInfo tls;
    private ConnProtocol protocol;
    private FaceProtocol face;
    private final List<ConnProtocol> retired = new ArrayList<>();
    private String faceDetachedReason = SOCKET_CLOSED;
    private final ArrayDeque<OutReq> outQ = new ArrayDeque<>();
    private long outBytes;
    private boolean aboveLow;
    private boolean shutRequested;
    private final List<IntConsumer> shutDone = new ArrayList<>();
    private boolean readOnWrite, writeOnRead;
    private boolean readDone, writeDone;
    private boolean eofSeen;
    private boolean closing;
    private boolean discarding;
    private boolean aborted, aborting;
    private int readErr;
    private String readErrReason = "";
    private int writeErr;
    private String writeErrReason = "";
    private boolean busy, again, againRead, againWrite;
    private final long[] deadlines = new long[MAX_TIMERS];
    private final List<java.util.function.Consumer<Conn>> closeHooks = new ArrayList<>();

    private static final class OutReq {
        final byte[] bytes;
        int offset;
        final IntConsumer done;

        OutReq(byte[] bytes, IntConsumer done) {
            this.bytes = bytes;
            this.done = done;
        }
    }

    private Conn() {
        FaceProtocol f = new FaceProtocol();
        face = f;
        protocol = f;
    }

    private static NetReactor reactor() {
        return NetReactor.instance();
    }

    /**
     * A new client connection to {@code spec}, Idle, whose protocol is a {@link FaceProtocol}; {@code factory}
     * (null for plain) builds its transport, and {@code token} is carried by its CONNECTED event. Any thread.
     */
    public static Conn makeClient(ConnectSpec spec, Transport.Factory factory, long token) {
        Conn c = new Conn();
        c.isClient = true;
        c.isUnix = spec.isUnix();
        c.spec = spec;
        c.factory = factory;
        c.token = token;
        return c;
    }

    /** A server connection over the accepted {@code ch}, which it owns; {@code t} null means plain. */
    public static Conn makeAccepted(SocketChannel ch, boolean isUnix, boolean isV6, Transport t) {
        Conn c = new Conn();
        c.isClient = false;
        c.isUnix = isUnix;
        c.isV6 = isV6;
        c.ch = ch;
        c.transport = t != null ? t : Transport.plain(ch);
        return c;
    }

    /** Makes {@code cb} receive the connect result; before {@link #startConnect}. */
    public void setConnectCallback(ConnectCallback cb) {
        connectCb = cb;
    }

    /** The channel (null before a client connects); for registration by a listener. */
    SocketChannel channel() {
        return ch;
    }

    /** The reactor handler of this connection. */
    NetReactor.Handler handler() {
        return handler;
    }

    // ------------------------------------------------------------------------------------------------
    // Guarded steps (Conn.cpp:190-215)
    // ------------------------------------------------------------------------------------------------

    private void guarded(Runnable f) {
        if (busy) {
            f.run();
            return;
        }
        boolean prev = busy;
        busy = true;
        again = againRead = againWrite = false;
        try {
            f.run();
        } finally {
            busy = prev;
        }
        boolean r = againRead;
        boolean w = againWrite;
        again = againRead = againWrite = false;
        if (phase == Phase.OPEN) {
            runIo(r, w);
        }
    }

    // ------------------------------------------------------------------------------------------------
    // Client connect (Conn.cpp:220-370)
    // ------------------------------------------------------------------------------------------------

    private String target() {
        return isUnix ? spec.address() : spec.address() + ":" + spec.port();
    }

    /** Starts a client connect, as the class comment describes. Does nothing but close if already cancelled. */
    public void startConnect() {
        if (resolved.get() != 0) {
            phase = Phase.CLOSED;
            return;
        }
        SocketAddress sa;
        if (isUnix) {
            int e = NetAddr.checkUnixPath(spec.address());
            if (e != 0) {
                connectFailed(e);
                return;
            }
            sa = UnixDomainSocketAddress.of(spec.address());
        } else {
            NetAddr.Inet in = NetAddr.parse(spec.address(), spec.port());
            if (in == null) {
                connectFailed(Errno.EINVAL);
                return;
            }
            isV6 = in.v6();
            sa = in.socketAddress();
        }
        try {
            ch = SocketChannel.open(isUnix ? StandardProtocolFamily.UNIX
                    : isV6 ? StandardProtocolFamily.INET6 : StandardProtocolFamily.INET);
            ch.configureBlocking(false);
        } catch (IOException | UnsupportedOperationException e) {
            connectFailed(Errno.errnoOf(e));
            return;
        }
        if (!isUnix) {
            if (spec.noDelay()) {
                setNoDelay(true);
            }
            if (spec.keepAliveSec() > 0) {
                setKeepAlive(spec.keepAliveSec());
            }
        }
        if (!reactor().add(handler, ch)) {
            connectFailed(Errno.EINVAL);
            return;
        }
        if (spec.timeoutMs() > 0) {
            setDeadline(TIMER_CONNECT, reactor().nowMs() + spec.timeoutMs());
        }
        if (isUnix) {
            UnixPeers.clientConnecting(spec.address());
        }
        try {
            if (ch.connect(sa)) {
                connected();
                return;
            }
            phase = Phase.CONNECTING;
            int ie = reactor().setInterest(handler, false, true);
            if (ie != 0) {
                connectFailed(ie);
            }
        } catch (IOException | RuntimeException e) {
            if (isUnix) {
                UnixPeers.clientGaveUp(spec.address());
            }
            int err = Errno.errnoOf(e);
            if (isUnix && err == Errno.ENOTSOCK) {
                err = Errno.ECONNREFUSED;
            }
            connectFailed(err);
        }
    }

    private void connectFailed(int err) {
        connectFailed(Errno.name(err), "connect " + Errno.name(err) + " " + target());
    }

    private void connectFailed(String code, String message) {
        boolean post = isClient && resolved.compareAndSet(0, 1);
        readDone = writeDone = true;
        closeNow();
        if (!post) {
            return;
        }
        if (connectCb != null) {
            ConnectCallback cb = connectCb;
            connectCb = null;
            cb.done(this, false, code, message);
            return;
        }
        SocketEvent ev = new SocketEvent(SocketEvent.Kind.CONNECTED);
        ev.token = token;
        ev.failed = true;
        ev.code = code;
        ev.message = message;
        SocketEvents.post(ev);
    }

    private void connected() {
        if (factory != null) {
            transport = factory.make(ch, false);
        }
        if (transport == null) {
            transport = Transport.plain(ch);
        }
        phase = Phase.HANDSHAKING;
        runHandshake();
    }

    private void runHandshake() {
        int rc = transport.handshake();
        if (rc == 0) {
            handshakeDone();
            return;
        }
        if (rc > 0) {
            int e = reactor().setInterest(handler, transport.wantRead, transport.wantWrite);
            if (e == 0) {
                return;
            }
            transport.errCode = Errno.name(e);
            transport.errMessage = Errno.strerror(e);
        }
        if (isClient) {
            String code = transport.errCode.isEmpty() ? "EPROTO" : transport.errCode;
            String msg = transport.errMessage.isEmpty() ? code : transport.errMessage;
            connectFailed(code, msg);
            return;
        }
        ServerDone done = serverDone;
        serverDone = null;
        if (done != null) {
            done.done(this, false);
        }
    }

    private void handshakeDone() {
        setDeadline(TIMER_CONNECT, 0);
        reactor().setInterest(handler, false, false);
        phase = Phase.OPEN;
        tls = transport != null ? transport.info() : null;
        if (!isClient) {
            ServerDone done = serverDone;
            serverDone = null;
            if (done != null) {
                done.done(this, true);
            }
            return;
        }
        if (!resolved.compareAndSet(0, 1)) {
            abort(false);
            return;
        }
        if (connectCb != null) {
            ConnectCallback cb = connectCb;
            connectCb = null;
            cb.done(this, true, "", "");
            return;
        }
        SocketEvent ev = new SocketEvent(SocketEvent.Kind.CONNECTED);
        ev.token = token;
        ev.conn = this;
        describe(ev, "");
        SocketEvents.post(ev);
        if (protocol != null) {
            ConnProtocol p = protocol;
            guarded(() -> p.onOpen(this));
        }
    }

    /**
     * Runs a server connection's handshake under the monotonic deadline {@code deadlineMs} (0: none) and reports the
     * outcome to {@code done}; the plain transport reports success before this returns. Must be registered.
     */
    public void beginServer(long deadlineMs, ServerDone done) {
        serverDone = done;
        phase = Phase.HANDSHAKING;
        if (deadlineMs > 0) {
            setDeadline(TIMER_CONNECT, deadlineMs);
        }
        runHandshake();
    }

    /** Registers an accepted connection with the reactor; false when it cannot be watched. */
    boolean register() {
        return reactor().add(handler, ch);
    }

    /**
     * Tries to cancel a client connect, from any thread. True if it won the race on {@link #resolved}: nothing will be
     * reported, and the connection is aborted on the reactor.
     */
    public boolean cancelConnect() {
        if (!resolved.compareAndSet(0, 2)) {
            return false;
        }
        reactor().submit(() -> abort(false));
        return true;
    }

    /**
     * Fills {@code ev} with the endpoints, peer credentials and TLS details of an established connection
     * ({@code Conn::describe}, Conn.cpp:400-440). Unix endpoints come from the arguments: a client's remote is the
     * path it connected to and its local is empty; an accepted connection's local is {@code listenPath}.
     */
    public void describe(SocketEvent ev, String listenPath) {
        ev.isUnix = isUnix;
        if (isUnix) {
            ev.local = new SocketEvent.Endpoint(1, isClient ? "" : listenPath, 0);
            ev.remote = new SocketEvent.Endpoint(1, isClient ? spec.address() : "", 0);
            ev.cred = UnixPeers.credentials(ch, isClient, isClient ? spec.address() : listenPath);
        } else {
            try {
                ev.local = new SocketEvent.Endpoint(0, NetAddr.formatHost(ch.getLocalAddress(), isV6),
                        port(ch.getLocalAddress()));
            } catch (IOException e) {
                // left as it was, as natively when getsockname fails
            }
            try {
                ev.remote = new SocketEvent.Endpoint(0, NetAddr.formatHost(ch.getRemoteAddress(), isV6),
                        port(ch.getRemoteAddress()));
            } catch (IOException e) {
                // left as it was
            }
        }
        if (transport != null) {
            SocketEvent.TlsInfo t = transport.info();
            if (t != null) {
                ev.tls = t;
            }
        }
    }

    private static long port(SocketAddress sa) {
        return sa instanceof java.net.InetSocketAddress isa ? isa.getPort() : 0;
    }

    // ------------------------------------------------------------------------------------------------
    // Options (Conn.cpp:445-485)
    // ------------------------------------------------------------------------------------------------

    /** Sets TCP_NODELAY; 0 or an errno. Nothing for a Unix socket or a connection without a channel. */
    public int setNoDelay(boolean on) {
        if (isUnix || ch == null || !ch.isOpen()) {
            return 0;
        }
        try {
            ch.setOption(StandardSocketOptions.TCP_NODELAY, on);
            return 0;
        } catch (IOException | RuntimeException e) {
            return Errno.errnoOf(e);
        }
    }

    /** Turns TCP keep-alive on with an idle time of {@code seconds}, or off for 0 or less; 0 or an errno. */
    public int setKeepAlive(long seconds) {
        if (isUnix || ch == null || !ch.isOpen()) {
            return 0;
        }
        try {
            ch.setOption(StandardSocketOptions.SO_KEEPALIVE, seconds > 0);
            if (seconds > 0) {
                int idle = seconds > 0x7fffffffL ? 0x7fffffff : (int) seconds;
                ch.setOption(jdk.net.ExtendedSocketOptions.TCP_KEEPIDLE, idle);
            }
            return 0;
        } catch (IOException | RuntimeException e) {
            return Errno.errnoOf(e);
        }
    }

    // ------------------------------------------------------------------------------------------------
    // Protocols (Conn.cpp:490-530)
    // ------------------------------------------------------------------------------------------------

    /**
     * Makes {@code p} the current protocol, retiring the old one (a hand-off). On an open connection that is not
     * closing, {@code p.onOpen} runs, then {@code p.onData(leftover)} if any, then a read is attempted (which also
     * reaches input a TLS transport holds). Otherwise {@code p} is installed and {@code leftover} discarded.
     */
    public void setProtocol(ConnProtocol p, byte[] leftover) {
        if (protocol != null) {
            retired.add(protocol);
        }
        protocol = p;
        face = p instanceof FaceProtocol f ? f : null;
        if (p == null || phase != Phase.OPEN || closing) {
            return;
        }
        guarded(() -> {
            p.onOpen(this);
            if (leftover != null && leftover.length > 0 && protocol == p && phase == Phase.OPEN && !closing) {
                p.onData(this, leftover, 0, leftover.length);
            }
            again = againRead = true;
        });
    }

    /** The current protocol, or null. */
    public ConnProtocol protocol() {
        return protocol;
    }

    /** The {@link FaceProtocol} while it is the current protocol, else null. */
    public FaceProtocol face() {
        return face;
    }

    /** Sets the reason face requests fail with once another protocol has taken over. */
    public void setFaceDetachedReason(String reason) {
        faceDetachedReason = reason;
    }

    private void reapRetired() {
        if (!retired.isEmpty() && !busy && outQ.isEmpty() && shutDone.isEmpty()) {
            retired.clear();
        }
    }

    /** Runs {@code hook} when the connection closes its channel, or at once if it is Closed. */
    public void addCloseHook(java.util.function.Consumer<Conn> hook) {
        if (phase == Phase.CLOSED) {
            hook.accept(this);
            return;
        }
        closeHooks.add(hook);
    }

    // --- Face requests (Conn.cpp:535-575) -----------------------------------------------------------

    /** A read request of the read face. */
    public void reqRead(long channelId, long tok, int maxBytes) {
        if (face != null) {
            face.reqRead(this, channelId, tok, maxBytes);
        } else {
            FaceProtocol.postDetached(channelId, tok, eco.kernel.system.io.stream.ChannelResult.Op.READ,
                    faceDetachedReason);
        }
    }

    /** A write request of the write face. */
    public void reqWrite(long channelId, long tok, byte[] bytes) {
        if (face != null) {
            face.reqWrite(this, channelId, tok, bytes);
        } else {
            FaceProtocol.postDetached(channelId, tok, eco.kernel.system.io.stream.ChannelResult.Op.WRITE,
                    faceDetachedReason);
        }
    }

    /** The write face's close: a graceful half close. */
    public void reqCloseWrite(long channelId, long tok) {
        if (face != null) {
            face.reqCloseWrite(this, channelId, tok);
        } else {
            FaceProtocol.postDetached(channelId, tok, eco.kernel.system.io.stream.ChannelResult.Op.CLOSE,
                    faceDetachedReason);
        }
    }

    /** The read face's close, after the end of input. */
    public void reqCloseRead(long channelId, long tok) {
        if (face != null) {
            face.reqCloseRead(this, channelId, tok);
        } else {
            FaceProtocol.postDetached(channelId, tok, eco.kernel.system.io.stream.ChannelResult.Op.CLOSE,
                    faceDetachedReason);
        }
    }

    /** The read face is cancelled or dropped. */
    public void readFaceShutdown() {
        if (face != null) {
            face.readFaceShutdown(this);
        }
    }

    /** The write face is cancelled or dropped. */
    public void writeFaceShutdown() {
        if (face != null) {
            face.writeFaceShutdown(this);
        }
    }

    // ------------------------------------------------------------------------------------------------
    // Writes (Conn.cpp:580-640)
    // ------------------------------------------------------------------------------------------------

    /**
     * Queues {@code bytes} behind earlier writes and attempts to send them; {@code done} (may be null) gets 0 once the
     * transport took them all, or an errno. On a connection that is not open, has ended writing, or is shutting down
     * or closing, {@code done} gets the recorded write error, or ECANCELED, before this returns.
     */
    public void write(byte[] bytes, IntConsumer done) {
        if (phase != Phase.OPEN || writeDone || shutRequested || closing || aborting) {
            if (done != null) {
                done.accept(writeErr != 0 && !aborted ? writeErr : Errno.ECANCELED);
            }
            return;
        }
        outBytes += bytes.length;
        outQ.add(new OutReq(bytes, done));
        if (outBytes >= LOW_WATERMARK) {
            aboveLow = true;
        }
        runIo(false, true);
    }

    /** The number of queued bytes the transport has not taken. */
    public long outbound() {
        return outBytes;
    }

    /** Re-evaluates interest after the protocol's wants changed, attempting the IO at once. */
    public void updateInterest() {
        if (phase == Phase.OPEN) {
            runIo(true, true);
        }
    }

    /** Sets the monotonic deadline of {@code timerId} ({@link NetReactor#nowMs}), or cancels it for 0 or less. */
    public void setDeadline(int timerId, long monoMs) {
        if (timerId < 0 || timerId >= MAX_TIMERS) {
            return;
        }
        deadlines[timerId] = monoMs > 0 ? monoMs : 0;
        armTimer();
    }

    /** The deadline of {@code timerId}, or 0. */
    public long deadline(int timerId) {
        return timerId < 0 || timerId >= MAX_TIMERS ? 0 : deadlines[timerId];
    }

    /**
     * Requests the end of the write direction after the queued writes; {@code done} (may be null) gets 0 once sent,
     * or an errno. ECANCELED at once on a connection that is not open or is aborting; 0 at once after the FIN.
     */
    public void shutdownWrite(IntConsumer done) {
        if (phase != Phase.OPEN || aborting) {
            if (done != null) {
                done.accept(Errno.ECANCELED);
            }
            return;
        }
        if (writeDone) {
            if (done != null) {
                done.accept(writeErr);
            }
            return;
        }
        if (done != null) {
            shutDone.add(done);
        }
        shutRequested = true;
        runIo(false, true);
    }

    /** Fails every queued write and pending shutdown callback with {@code err}; a requested shutdown proceeds. */
    public void cancelWrites(int err) {
        failOutbound(err);
        runIo(false, true);
    }

    /**
     * Starts an orderly close of an open connection: the queued writes, then the FIN, then draining; closes when the
     * drain ends or {@code drainMs} ({@link #FACE_DRAIN_MS} for 0 or less) passes.
     */
    public void closeGraceful(long drainMs) {
        if (phase != Phase.OPEN || closing || aborting) {
            return;
        }
        closing = true;
        setDeadline(TIMER_DRAIN, reactor().nowMs() + (drainMs > 0 ? drainMs : FACE_DRAIN_MS));
        if (!writeDone) {
            shutRequested = true;
        }
        runIo(false, true);
    }

    private void failOutbound(int err) {
        ArrayDeque<OutReq> q = new ArrayDeque<>(outQ);
        outQ.clear();
        outBytes = 0;
        aboveLow = false;
        for (OutReq o : q) {
            if (o.done != null) {
                o.done.accept(err);
            }
        }
        finishShutdown(err);
    }

    private void finishShutdown(int err) {
        List<IntConsumer> cbs = new ArrayList<>(shutDone);
        shutDone.clear();
        for (IntConsumer cb : cbs) {
            cb.accept(err);
        }
    }

    // ------------------------------------------------------------------------------------------------
    // IO (Conn.cpp:645-800)
    // ------------------------------------------------------------------------------------------------

    private void runIo(boolean tryRead, boolean tryWrite) {
        if (phase != Phase.OPEN || aborting) {
            return;
        }
        if (busy) {
            again = true;
            againRead = againRead || tryRead;
            againWrite = againWrite || tryWrite;
            return;
        }
        boolean prev = busy;
        busy = true;
        try {
            boolean rd = tryRead;
            boolean wr = tryWrite;
            for (;;) {
                again = againRead = againWrite = false;
                if (wr) {
                    flushPending();
                }
                if (phase == Phase.OPEN && (readOnWrite ? wr : rd)) {
                    serviceReads();
                }
                if (phase == Phase.OPEN && (!outQ.isEmpty() || shutRequested) && (writeOnRead ? rd : wr)) {
                    serviceWrites();
                }
                if (!again || phase != Phase.OPEN) {
                    break;
                }
                rd = againRead;
                wr = againWrite;
            }
            again = againRead = againWrite = false;
        } finally {
            busy = prev;
        }
        afterIo();
    }

    private static final ThreadLocal<List<byte[]>> READ_BUFFERS = ThreadLocal.withInitial(ArrayList::new);
    private static final ThreadLocal<int[]> READ_DEPTH = ThreadLocal.withInitial(() -> new int[1]);

    private void serviceReads() {
        int[] depth = READ_DEPTH.get();
        List<byte[]> bufs = READ_BUFFERS.get();
        while (bufs.size() <= depth[0]) {
            bufs.add(new byte[CHUNK]);
        }
        byte[] buf = bufs.get(depth[0]);
        depth[0]++;
        try {
            while (phase == Phase.OPEN && !closing && !readDone && protocol != null && protocol.wantsRead()) {
                int got = transport.read(buf, 0, CHUNK);
                if (got > 0) {
                    protocol.onData(this, buf, 0, got);
                    continue;
                }
                if (got == 0) {
                    eofSeen = true;
                    readDone = true;
                    protocol.onEof(this);
                    return;
                }
                if (got == -1) {
                    readOnWrite = transport.wantWrite;
                    return;
                }
                readErr = transport.errNo != 0 ? transport.errNo : Errno.EIO;
                readErrReason = "read " + (transport.errCode.isEmpty() ? Errno.name(readErr) : transport.errCode);
                readDone = true;
                protocol.onError(this, readErr, readErrReason);
                return;
            }
        } finally {
            depth[0]--;
        }
    }

    private void serviceWrites() {
        while (!outQ.isEmpty() && phase == Phase.OPEN) {
            OutReq w = outQ.peekFirst();
            if (w.offset < w.bytes.length) {
                int put = transport.write(w.bytes, w.offset, w.bytes.length - w.offset);
                if (put == -1 || put == 0) {
                    writeOnRead = put == -1 && transport.wantRead;
                    return;
                }
                if (put < 0) {
                    writeFailed();
                    return;
                }
                w.offset += put;
                outBytes -= put;
                if (w.offset < w.bytes.length) {
                    continue;
                }
            }
            outQ.pollFirst();
            if (w.done != null) {
                w.done.accept(0);
            }
            if (aboveLow && outBytes < LOW_WATERMARK) {
                aboveLow = false;
                if (protocol != null && phase == Phase.OPEN) {
                    protocol.onWritable(this);
                }
            }
        }
        if (shutRequested && outQ.isEmpty() && !writeDone && phase == Phase.OPEN) {
            int rc = transport.shutdownWrite();
            if (rc == 1) {
                writeOnRead = transport.wantRead;
                return;
            }
            shutRequested = false;
            writeDone = true;
            if (rc == 0) {
                finishShutdown(0);
            } else if (!shutDone.isEmpty()) {
                writeErr = transport.errNo != 0 ? transport.errNo : Errno.EIO;
                writeErrReason = "write " + (transport.errCode.isEmpty() ? Errno.name(writeErr) : transport.errCode);
                finishShutdown(writeErr);
            }
        }
    }

    private void writeFailed() {
        writeErr = transport.errNo != 0 ? transport.errNo : Errno.EIO;
        writeErrReason = "write " + (transport.errCode.isEmpty() ? Errno.name(writeErr) : transport.errCode);
        writeDone = true;
        shutRequested = false;
        failOutbound(writeErr);
        if (protocol != null && phase == Phase.OPEN) {
            protocol.onError(this, writeErr, writeErrReason);
        }
    }

    private void flushPending() {
        if (transport == null || !transport.hasPendingWrite()) {
            return;
        }
        if (transport.flush() >= 0) {
            return;
        }
        if (writeErr == 0) {
            writeErr = transport.errNo != 0 ? transport.errNo : Errno.EIO;
            writeErrReason = "write " + (transport.errCode.isEmpty() ? Errno.name(writeErr) : transport.errCode);
        }
        if (!writeDone) {
            writeDone = true;
            shutRequested = false;
            failOutbound(writeErr);
            if (protocol != null && phase == Phase.OPEN) {
                protocol.onError(this, writeErr, writeErrReason);
            }
        }
    }

    private void afterIo() {
        if (phase != Phase.OPEN || busy) {
            return;
        }
        if (closing && outQ.isEmpty() && !shutRequested) {
            enterDraining();
            return;
        }
        applyInterest();
    }

    private void applyInterest() {
        boolean r = false;
        boolean w = false;
        if (!closing && !readDone && protocol != null && protocol.wantsRead()) {
            if (readOnWrite) {
                w = true;
            } else {
                r = true;
            }
        }
        if (!outQ.isEmpty() || shutRequested) {
            if (writeOnRead) {
                r = true;
            } else {
                w = true;
            }
        }
        if (transport != null && transport.hasPendingWrite()) {
            w = true;
        }
        int e = reactor().setInterest(handler, r, w);
        if (e == 0) {
            return;
        }
        String code = Errno.name(e);
        readErr = writeErr = e;
        readErrReason = "read " + code;
        writeErrReason = "write " + code;
        boolean readWasDone = readDone;
        boolean writeWasDone = writeDone;
        readDone = writeDone = true;
        shutRequested = false;
        boolean prev = busy;
        busy = true;
        try {
            if (protocol != null && !readWasDone) {
                protocol.onError(this, e, readErrReason);
            }
            failOutbound(e);
            if (protocol != null && phase == Phase.OPEN && !writeWasDone) {
                protocol.onError(this, e, writeErrReason);
            }
        } finally {
            busy = prev;
        }
        closeNow();
    }

    private void enterDraining() {
        discarding = !eofSeen && readErr == 0 && !aborted;
        boolean flushing = !aborted && transport != null && transport.hasPendingWrite();
        if (!discarding && !flushing) {
            closeNow();
            return;
        }
        phase = Phase.DRAINING;
        if (deadlines[TIMER_DRAIN] == 0) {
            setDeadline(TIMER_DRAIN, reactor().nowMs() + FACE_DRAIN_MS);
        }
        drainStep();
    }

    private static final ThreadLocal<ByteBuffer> SCRATCH = ThreadLocal.withInitial(() -> ByteBuffer.allocate(CHUNK));

    private void drainStep() {
        boolean wantR = false;
        boolean wantW = false;
        if (transport != null && transport.hasPendingWrite()) {
            if (transport.flush() == 1) {
                wantW = true;
            }
        }
        if (discarding) {
            ByteBuffer buf = SCRATCH.get();
            wantR = true;
            for (int i = 0; i < 16; i++) {
                buf.clear();
                int got;
                try {
                    got = ch.read(buf);
                } catch (IOException e) {
                    got = -1;
                }
                if (got > 0) {
                    continue;
                }
                if (got == 0) {
                    break;
                }
                discarding = false;
                wantR = false;
                break;
            }
        }
        if (!wantR && !wantW) {
            closeNow();
            return;
        }
        if (reactor().setInterest(handler, wantR, wantW) != 0) {
            closeNow();
        }
    }

    private void closeNow() {
        NetReactor r = reactor();
        if (handler.isRegistered()) {
            r.remove(handler);
        }
        if (ch != null) {
            try {
                ch.close();
            } catch (IOException e) {
                // nothing to do: the socket is gone either way
            }
        }
        phase = Phase.CLOSED;
        Arrays.fill(deadlines, 0);
        shutRequested = false;
        if (!outQ.isEmpty() || !shutDone.isEmpty()) {
            failOutbound(Errno.ECANCELED);
        }
        List<java.util.function.Consumer<Conn>> hooks = new ArrayList<>(closeHooks);
        closeHooks.clear();
        for (java.util.function.Consumer<Conn> h : hooks) {
            h.accept(this);
        }
    }

    // ------------------------------------------------------------------------------------------------
    // Timers (Conn.cpp:805-880)
    // ------------------------------------------------------------------------------------------------

    private void armTimer() {
        if (!handler.isRegistered()) {
            return;
        }
        long earliest = 0;
        for (long d : deadlines) {
            if (d > 0 && (earliest == 0 || d < earliest)) {
                earliest = d;
            }
        }
        reactor().setTimer(handler, earliest);
    }

    private void onTimer() {
        reapRetired();
        long now = reactor().nowMs();
        long[][] due = new long[MAX_TIMERS][];
        int n = 0;
        for (int i = 0; i < MAX_TIMERS; i++) {
            if (deadlines[i] > 0 && deadlines[i] <= now) {
                due[n++] = new long[] {deadlines[i], i};
                deadlines[i] = 0;
            }
        }
        Arrays.sort(due, 0, n, (a, b) -> a[0] != b[0] ? Long.compare(a[0], b[0]) : Long.compare(a[1], b[1]));
        armTimer();
        for (int k = 0; k < n; k++) {
            if (phase == Phase.CLOSED) {
                return;
            }
            int id = (int) due[k][1];
            if (deadlines[id] != 0) {
                continue;
            }
            fireTimer(id);
        }
    }

    private void fireTimer(int id) {
        switch (phase) {
            case CONNECTING, HANDSHAKING -> {
                if (id == TIMER_CONNECT) {
                    timedOut();
                }
            }
            case DRAINING -> {
                if (id == TIMER_DRAIN) {
                    closeNow();
                }
            }
            case OPEN -> {
                if (closing && id == TIMER_DRAIN) {
                    closeNow();
                    return;
                }
                if (protocol != null) {
                    ConnProtocol p = protocol;
                    guarded(() -> p.onTimer(this, id));
                }
            }
            default -> {
            }
        }
    }

    private void timedOut() {
        if (isClient) {
            connectFailed("ETIMEDOUT", "connect ETIMEDOUT " + target());
            return;
        }
        ServerDone done = serverDone;
        serverDone = null;
        if (done != null) {
            done.done(this, false);
        }
    }

    // ------------------------------------------------------------------------------------------------
    // Abort (Conn.cpp:885-935)
    // ------------------------------------------------------------------------------------------------

    /**
     * Closes now. {@code reset} asks for a TCP reset (SO_LINGER 0; no effect on Unix). An open or draining connection
     * calls {@link ConnProtocol#onCloseAll}, fails its queued writes with ECANCELED and closes without a close_notify.
     * A client still connecting or handshaking fails its connect with ECANCELED (unless cancelled); a server still
     * handshaking closes without calling its {@link ServerDone}.
     */
    public void abort(boolean reset) {
        switch (phase) {
            case IDLE -> {
                aborted = true;
                readDone = writeDone = true;
                phase = Phase.CLOSED;
                return;
            }
            case CONNECTING -> {
                connectFailed("ECANCELED", "connect ECANCELED " + target());
                aborted = true;
                return;
            }
            case HANDSHAKING -> {
                if (isClient) {
                    connectFailed("ECANCELED", "connect ECANCELED " + target());
                } else {
                    serverDone = null;
                    readDone = writeDone = true;
                    closeNow();
                }
                aborted = true;
                return;
            }
            case CLOSED -> {
                aborted = true;
                return;
            }
            default -> {
            }
        }
        if (aborting) {
            return;
        }
        aborting = true;
        if (reset && !isUnix && ch != null) {
            try {
                ch.setOption(StandardSocketOptions.SO_LINGER, 0);
            } catch (IOException | RuntimeException e) {
                // best effort, as natively
            }
        }
        aborted = true;
        if (protocol != null) {
            boolean prev = busy;
            busy = true;
            try {
                protocol.onCloseAll(this);
            } finally {
                busy = prev;
            }
        }
        shutRequested = false;
        failOutbound(Errno.ECANCELED);
        readDone = writeDone = true;
        closeNow();
    }

    private void onReady(boolean readable, boolean writable, boolean error) {
        reapRetired();
        switch (phase) {
            case CONNECTING -> {
                try {
                    if (!ch.finishConnect()) {
                        return;
                    }
                } catch (IOException | RuntimeException e) {
                    if (isUnix) {
                        UnixPeers.clientGaveUp(spec.address());
                    }
                    connectFailed(Errno.errnoOf(e));
                    return;
                }
                reactor().setInterest(handler, false, false);
                connected();
            }
            case HANDSHAKING -> runHandshake();
            case OPEN -> runIo(readable || error, writable || error);
            case DRAINING -> drainStep();
            default -> {
                if (handler.isRegistered()) {
                    reactor().setInterest(handler, false, false);
                }
            }
        }
    }

    private void onCloseAll() {
        serverDone = null;
        abort(false);
        if (handler.isRegistered()) {
            closeNow();
        }
    }

    // --- State the protocols read ---------------------------------------------------------------------

    /** Whether the peer's end of input has been read. */
    public boolean eofSeen() {
        return eofSeen;
    }

    /** The errno of a failed read, or 0. */
    public int readError() {
        return readErr;
    }

    /** {@code "read <CODE>"} of a failed read, or "". */
    public String readErrorReason() {
        return readErrReason;
    }

    /** The errno recorded when writing failed, or 0. */
    public int writeError() {
        return writeErr;
    }

    /** {@code "write <CODE>"} of the recorded write error, or "". */
    public String writeErrorReason() {
        return writeErrReason;
    }

    /** Whether writing has ended (FIN sent, failed, or given up). */
    public boolean writeEnded() {
        return writeDone;
    }

    /** Whether {@link #abort} was called. */
    public boolean aborted() {
        return aborted;
    }

    /** Whether {@link #closeGraceful} was called. */
    public boolean closing() {
        return closing;
    }

    /** Whether this is a Unix socket. */
    public boolean isUnix() {
        return isUnix;
    }

    /** The current phase. */
    public Phase phase() {
        return phase;
    }

    /** What the TLS handshake negotiated, or null. */
    public SocketEvent.TlsInfo tlsInfo() {
        return tls;
    }
}
