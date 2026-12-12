package eco.kernel.io.ws;

import eco.kernel.elm.bytes.Utf8;
import eco.kernel.io.Errno;
import eco.kernel.io.stream.Streams;
import eco.kernel.platform.EventLoop;
import eco.kernel.platform.Resume;
import eco.kernel.platform.Task;
import eco.runtime.Cons;
import eco.runtime.Empty;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import java.nio.charset.StandardCharsets;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/**
 * The eco-thread WebSocket tables and the dispatch of every {@link WsEvents.Event} (system-kernel-cpp/src/
 * eco-system/WebSocket/WsTables.{hpp,cpp}): handshakes and WebSockets by id, pending dials by token, the
 * 4096-entry list of recently retired WebSockets. Eco thread only.
 */
public final class WsTables {
    private WsTables() {}

    /** {@code WsHandshakeEntry}. */
    static final class Handshake {
        /** Written on the eco thread (dial, readUpgrade) or by an earlier reactor command; read on the reactor. */
        volatile WsConn conn;
        boolean server;
        H2PendingUpgrade h2;
        /** A connection of {@link WsHandshakes#addServerHandshake} not yet driven by a {@link WsConn}. */
        boolean connGone;
        long peerHold;
    }

    /** {@code WsCloseInfo}. */
    record CloseInfo(int code, byte[] reason, boolean clean) {
        static final CloseInfo ABNORMAL = new CloseInfo(WsFrame.CLOSE_ABNORMAL, WsFrame.NONE, false);
    }

    /** {@code WsEntry}. */
    static final class Entry {
        WsCore core;
        long readableId, writableId;
        boolean closed;
        CloseInfo info = CloseInfo.ABNORMAL;
        boolean closeDelivered;
        final List<Long> closedWaiters = new ArrayList<>();
        long closeHold;
        int facesAlive = 2;
        long outSeq;
    }

    /** {@code WsRecentClose}. */
    static final class RecentClose {
        long wsId;
        CloseInfo info;
        boolean delivered;
    }

    private static final int RECENTLY_CLOSED = 4096;

    static final Map<Long, Handshake> handshakes = new HashMap<>();
    static final Map<Long, Entry> sockets = new HashMap<>();
    static final Map<Long, WsDial.DialJob> pendingDials = new HashMap<>();
    static final ArrayDeque<RecentClose> recentlyClosed = new ArrayDeque<>();
    static long nextHsId = 1;
    static long nextWsId = 1;
    private static boolean ensured;

    // --- Elm values -------------------------------------------------------------------------------------

    static byte[] utf8(Object elmString) {
        byte[] out = new byte[(int) Utf8.width(elmString)];
        Utf8.encodeInto(elmString, out, 0);
        return out;
    }

    static Object string(byte[] b) {
        Object s = Utf8.decode(b, 0, b.length);
        return s != null ? s : Rt.fromJavaString(new String(b, StandardCharsets.UTF_8));
    }

    /** A head string (one char per byte) as an Elm String ({@code allocStringFromUTF8}). */
    static Object headString(String l1) {
        return string(WsHandshake.bytes(l1));
    }

    static Object list(List<Object> xs) {
        Object acc = Empty.INSTANCE;
        for (int i = xs.size() - 1; i >= 0; i--) {
            acc = Shapes.cons(xs.get(i), acc);
        }
        return acc;
    }

    static Task failFErr(String code, String message) {
        return Errno.failFErr(code, message);
    }

    /** {@code buildHeaderList}: {@code List ( String, List String )}; names and values in head form. */
    static Object headerList(List<String[]> headers, boolean headForm) {
        List<Object> out = new ArrayList<>();
        for (String[] h : headers) {
            Object n = headForm ? headString(h[0]) : Rt.fromJavaString(h[0]);
            Object v = headForm ? headString(h[1]) : Rt.fromJavaString(h[1]);
            out.add(Rt.tuple2(n, Shapes.cons(v, Empty.INSTANCE)));
        }
        return list(out);
    }

    /** {@code buildEndpoint}: {@code ( kind, text, port )}. */
    static Object endpoint(WsEndpoint ep) {
        return Rt.tuple3(Long.valueOf(ep.kind()), Rt.fromJavaString(ep.text()), Long.valueOf(ep.port()));
    }

    static Object upgradeResult(long hsId, String method, String target, String version, List<String[]> headers,
            boolean isH2, WsEndpoint remote) {
        Object line = Rt.tuple3(Rt.fromJavaString(method), Rt.fromJavaString(target), Rt.fromJavaString(version));
        Object rest = Rt.tuple3(headerList(headers, false), Boolean.valueOf(isH2), endpoint(remote));
        return Rt.tuple3(Long.valueOf(hsId), line, rest);
    }

    static Object closeInfoTuple(CloseInfo info) {
        return Rt.tuple3(Long.valueOf(info.code()), string(info.reason()), Boolean.valueOf(info.clean()));
    }

    // --- Tables -----------------------------------------------------------------------------------------

    static Entry findWs(long wsId) {
        return sockets.get(wsId);
    }

    /** {@code ensureWsTables}. */
    static void ensure() {
        WsEvents.ensure();
        if (ensured) {
            return;
        }
        ensured = true;
        WsEvents.setDispatch(WsEvents.Kind.DIALED, WsTables::onDialed);
        WsEvents.setDispatch(WsEvents.Kind.UPGRADE_READ, WsTables::onUpgradeRead);
        WsEvents.setDispatch(WsEvents.Kind.OPENED, WsTables::onOpened);
        WsEvents.setDispatch(WsEvents.Kind.OP_DONE, WsTables::onOpDone);
        WsEvents.setDispatch(WsEvents.Kind.PING_DONE, WsTables::onPingDone);
        WsEvents.setDispatch(WsEvents.Kind.CLOSED, WsTables::onClosed);
        WsEvents.setDispatch(WsEvents.Kind.BODY_NEEDED, WsTables::onBodyNeeded);
        WsEvents.setDispatch(WsEvents.Kind.BODY_DISPOSE, WsTables::onBodyDispose);
        WsEvents.setDispatch(WsEvents.Kind.HANDSHAKE_GONE, WsTables::onHandshakeGone);
    }

    /** {@code wsTablesAddServerHandshake}: the connection is parked in a watching {@code HoldProtocol}. */
    static long addServerHandshake(WsTransport t, byte[] leftover, EventLoop.Hold peerHold) {
        ensure();
        long id = nextHsId++;
        Handshake e = new Handshake();
        e.server = true;
        e.peerHold = adopt(peerHold);
        handshakes.put(id, e);
        if (t == null) {
            e.connGone = true;
            postGone(id);
            return id;
        }
        // Like the reactor command HttpUpgrade.cpp:225-244: park the connection in watch mode. Reactor commands
        // run in submission order, so a later open, reject or abandon finds `conn` set.
        WsReactor.submit(() -> e.conn = WsConn.open(t, new WsHandshake.HoldProtocol(() -> postGone(id)), leftover));
        return id;
    }

    private static void postGone(long id) {
        WsEvents.Event ev = new WsEvents.Event();
        ev.kind = WsEvents.Kind.HANDSHAKE_GONE;
        ev.wsId = id;
        WsEvents.post(ev);
    }

    /** Keeps an adopted hold under a WsPark token. */
    private static long adopt(EventLoop.Hold h) {
        if (h == null) {
            return 0;
        }
        return WsPark.adopt(h);
    }

    static long addServerH2Handshake(H2PendingUpgrade up, EventLoop.Hold peerHold) {
        ensure();
        long id = nextHsId++;
        Handshake e = new Handshake();
        e.server = true;
        e.h2 = up;
        e.peerHold = adopt(peerHold);
        handshakes.put(id, e);
        return id;
    }

    static CloseInfo recentCloseInfo(long wsId) {
        RecentClose r = recentClose(wsId);
        return r != null ? r.info : CloseInfo.ABNORMAL;
    }

    static RecentClose recentClose(long wsId) {
        for (RecentClose r : recentlyClosed) {
            if (r.wsId == wsId) {
                return r;
            }
        }
        return null;
    }

    /** {@code wsTablesCloseStarted}. */
    static void closeStarted(long wsId) {
        Entry e = findWs(wsId);
        if (e == null || e.closed || e.closeHold != 0) {
            return;
        }
        e.closeHold = WsPark.hold(EventLoop.HoldKind.TASK, "WebSocket.closeHandshake");
    }

    /** {@code wsTablesFaceGone}. */
    static void faceGone(long wsId) {
        Entry e = findWs(wsId);
        if (e == null) {
            return;
        }
        --e.facesAlive;
        maybeRetire(wsId);
    }

    static void retire(long wsId) {
        maybeRetire(wsId);
    }

    private static void maybeRetire(long wsId) {
        Entry e = sockets.get(wsId);
        if (e == null) {
            return;
        }
        if (!e.closed || e.facesAlive > 0 || !e.closedWaiters.isEmpty()) {
            return;
        }
        if (WsManager.hasSubscribers(wsId)) {
            return;
        }
        RecentClose r = new RecentClose();
        r.wsId = wsId;
        r.info = e.info;
        r.delivered = e.closeDelivered;
        recentlyClosed.addLast(r);
        while (recentlyClosed.size() > RECENTLY_CLOSED) {
            recentlyClosed.pollFirst();
        }
        sockets.remove(wsId);
    }

    /** {@code cancelPendingDial}. */
    static boolean cancelPendingDial(long token) {
        WsDial.DialJob job = pendingDials.remove(token);
        if (job == null) {
            return false;
        }
        return job.cancel();
    }

    /** {@code cancelClosedWaiter}. */
    static boolean cancelClosedWaiter(long token) {
        for (Entry e : sockets.values()) {
            if (e.closedWaiters.remove(Long.valueOf(token))) {
                return true;
            }
        }
        return false;
    }

    static void abortConn(WsConn c) {
        if (c != null) {
            WsReactor.submit(c::abort);
        }
    }

    static void abortCore(WsCore k) {
        if (k != null) {
            WsReactor.submit(k::abortNow);
        }
    }

    // --- Dispatchers ------------------------------------------------------------------------------------

    private static boolean onDialed(WsEvents.Event ev) {
        try {
            pendingDials.remove(ev.token);
            Resume resume = WsPark.take(ev.token);
            if (resume == null) {
                abortConn(ev.conn);
                return false;
            }
            Task task;
            if (ev.failed) {
                task = failFErr(ev.code, ev.message);
            } else {
                long hsId = nextHsId++;
                Handshake h = new Handshake();
                h.conn = ev.conn;
                h.server = false;
                handshakes.put(hsId, h);
                Object status = Rt.tuple2(Long.valueOf(ev.status), Boolean.valueOf(ev.isH2));
                task = Task.succeed(Rt.tuple3(Long.valueOf(hsId), status, headerList(ev.headers, true)));
            }
            resume.resume(task);
            return true;
        } finally {
            WsPark.release(ev.token);
        }
    }

    private static boolean onUpgradeRead(WsEvents.Event ev) {
        try {
            Resume resume = WsPark.take(ev.token);
            if (resume == null) {
                abortConn(ev.conn);
                return false;
            }
            Task task;
            if (ev.failed) {
                task = failFErr(ev.code, ev.message);
            } else {
                long upId = nextHsId++;
                Handshake h = new Handshake();
                h.conn = ev.conn;
                h.server = true;
                handshakes.put(upId, h);
                Object line = Rt.tuple3(headString(ev.method), headString(ev.target), headString(ev.version));
                Object rest = Rt.tuple3(headerList(ev.headers, true), Boolean.FALSE, endpoint(ev.remote));
                task = Task.succeed(Rt.tuple3(Long.valueOf(upId), line, rest));
            }
            resume.resume(task);
            return true;
        } finally {
            WsPark.release(ev.token);
        }
    }

    /** {@code discardFaces}: the pairs Elm never received. */
    private static void discardFaces(long wsId) {
        Entry e = findWs(wsId);
        if (e == null) {
            return;
        }
        long rid = e.readableId, wid = e.writableId;
        e.readableId = 0;
        e.writableId = 0;
        if (rid != 0) {
            Streams.discardReadable(rid);
        }
        if (wid != 0) {
            Streams.discardWritable(wid);
        }
    }

    private static boolean onOpened(WsEvents.Event ev) {
        try {
            Resume resume = WsPark.take(ev.token);
            Entry e = findWs(ev.wsId);
            if (resume == null) {
                if (e != null && !ev.failed) {
                    abortCore(e.core);
                }
                discardFaces(ev.wsId);
                return false;
            }
            long rid = e != null ? e.readableId : 0, wid = e != null ? e.writableId : 0;
            Task task;
            if (ev.failed) {
                discardFaces(ev.wsId);
                task = failFErr(ev.code, ev.message);
            } else {
                Object ids = Rt.tuple2(Long.valueOf(rid), Long.valueOf(wid));
                Object eps = Rt.tuple2(endpoint(ev.local), endpoint(ev.remote));
                task = Task.succeed(Rt.tuple3(Long.valueOf(ev.wsId), ids, eps));
            }
            resume.resume(task);
            return true;
        } finally {
            WsPark.release(ev.token);
        }
    }

    private static boolean onOpDone(WsEvents.Event ev) {
        try {
            Resume resume = WsPark.take(ev.token);
            if (resume == null) {
                return false;
            }
            resume.resume(ev.failed ? failFErr(ev.code, ev.message) : Task.succeed(Empty.INSTANCE));
            return true;
        } finally {
            WsPark.release(ev.token);
        }
    }

    private static boolean onPingDone(WsEvents.Event ev) {
        try {
            Resume resume = WsPark.take(ev.token);
            if (resume == null) {
                return false;
            }
            resume.resume(ev.failed ? failFErr(ev.code, ev.message) : Task.succeed(Long.valueOf(ev.rtt)));
            return true;
        } finally {
            WsPark.release(ev.token);
        }
    }

    private static boolean onClosed(WsEvents.Event ev) {
        Entry e = findWs(ev.wsId);
        if (e == null || e.closed) {
            return false;
        }
        e.closed = true;
        e.info = new CloseInfo(ev.closeCode, ev.reason, ev.clean);
        long hs = e.closeHold;
        e.closeHold = 0;
        List<Long> waiters = new ArrayList<>(e.closedWaiters);
        e.closedWaiters.clear();
        CloseInfo info = e.info;
        try {
            for (long token : waiters) {
                try {
                    Resume resume = WsPark.take(token);
                    if (resume == null) {
                        continue;
                    }
                    resume.resume(Task.succeed(closeInfoTuple(info)));
                    EventLoop.drain();
                } finally {
                    WsPark.release(token);
                }
            }
            WsManager.onClosed(ev.wsId);
            maybeRetire(ev.wsId);
        } finally {
            WsPark.release(hs);
        }
        return false;
    }

    private static boolean onBodyNeeded(WsEvents.Event ev) {
        Entry e = findWs(ev.wsId);
        if (e == null || e.core == null) {
            return false;
        }
        WsCore core = e.core;
        long seq = ev.bodySeq;
        long pid = Streams.createChannelSource(new WsChannels.Body(core, seq));
        WsReactor.submit(() -> core.bodyReady(seq, pid));
        return false;
    }

    private static boolean onBodyDispose(WsEvents.Event ev) {
        Streams.discardReadable(ev.pairId);
        return true;
    }

    private static boolean onHandshakeGone(WsEvents.Event ev) {
        Handshake h = handshakes.get(ev.wsId);
        if (h == null || h.peerHold == 0) {
            return false;
        }
        WsPark.release(h.peerHold);
        h.peerHold = 0;
        return false;
    }

    /** Self-tests: forgets everything. */
    public static void resetForTest() {
        handshakes.clear();
        sockets.clear();
        pendingDials.clear();
        recentlyClosed.clear();
        nextHsId = 1;
        nextWsId = 1;
        ensured = false;
    }

}
