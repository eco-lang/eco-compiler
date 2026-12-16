package eco.kernel.system.io.ws;

import eco.kernel.system.io.Args;
import eco.kernel.system.io.stream.Streams;
import eco.runtime.platform.Resume;
import eco.runtime.platform.Task;
import eco.runtime.platform.Tasks;
import eco.runtime.Cons;
import eco.runtime.Empty;
import eco.runtime.Rt;
import eco.runtime.Tuple2;
import eco.runtime.Tuple3;
import java.util.ArrayList;
import java.util.List;

/**
 * The bodies of the WebSocket kernels (system-kernel/src/eco-system/WebSocket/WebSocket.{hpp,cpp}), whose
 * header comments are the contracts. Each builds a Task; the work runs each time the Task is stepped, on the eco
 * thread, and hands IO to the {@link WsReactor} (or a service thread). Eco thread only.
 */
public final class WsKernels {
    private WsKernels() {}

    // --- Argument decoding ----------------------------------------------------------------------------

    private static long i(Object v) {
        return (Long) v;
    }

    private static boolean b(Object v) {
        return v == Boolean.TRUE;
    }

    /** An Elm String in head form (its UTF-8 bytes, one char each). */
    private static String hs(Object elm) {
        byte[] u = WsTables.utf8(elm);
        return WsHandshake.l1(u, 0, u.length);
    }

    /** {@code headerPairs}: an Elm {@code List ( String, String )} in head form. */
    private static List<String[]> headerPairs(Object list) {
        List<String[]> out = new ArrayList<>();
        for (Object c = list; c instanceof Cons cons; c = cons.tail()) {
            Tuple2 t = (Tuple2) cons.head();
            out.add(new String[] {hs(t.get(0)), hs(t.get(1))});
        }
        return out;
    }

    private static List<String> strings(Object list) {
        List<String> out = new ArrayList<>();
        for (Object c = list; c instanceof Cons cons; c = cons.tail()) {
            out.add(Rt.str(cons.head()));
        }
        return out;
    }

    /** Java strings of head-form pairs (for the HTTP/2 owners, which take Java strings). */
    private static List<String[]> javaPairs(List<String[]> head) {
        List<String[]> out = new ArrayList<>();
        for (String[] h : head) {
            out.add(new String[] {WsHandshake.toElmText(h[0]), WsHandshake.toElmText(h[1])});
        }
        return out;
    }

    private static Task fail(String code, String message) {
        return WsTables.failFErr(code, message);
    }

    // --- handshakeKey / acceptFor ----------------------------------------------------------------------

    public static Object handshakeKey() {
        return Tasks.sync(() -> {
            String key = WsHandshake.newKey();
            String accept = WsHandshake.acceptFor(key);
            return Task.succeed(Rt.tuple2(Rt.fromJavaString(key), Rt.fromJavaString(accept)));
        });
    }

    public static Object acceptFor(Object key) {
        return Rt.fromJavaString(WsHandshake.acceptFor(hs(key)));
    }

    // --- dial -------------------------------------------------------------------------------------------

    /** {@code h2RequestFields}. */
    private static void h2RequestFields(List<String[]> headers, String[] authority, List<String[]> out) {
        for (String[] h : headers) {
            String n = WsHandshake.lowerAscii(h[0]);
            if (n.equals("host")) {
                authority[0] = h[1];
                continue;
            }
            if (n.equals("upgrade") || n.equals("connection") || n.equals("sec-websocket-key")
                    || n.equals("keep-alive") || n.equals("proxy-connection") || n.equals("transfer-encoding")
                    || n.equals("te") || n.isEmpty() || n.charAt(0) == ':') {
                continue;
            }
            if (!WsHandshake.headerValid(h[0], h[1])) {
                continue;
            }
            out.add(new String[] {n, h[1]});
        }
    }

    private static final class DialArgs {
        List<String> addresses;
        long port, timeoutMs;
        boolean tls;
        String serverName;
        long verification;
        String pem;
        String request;
        boolean http2;
        String target, authority = "";
        List<String[]> h2Headers = new ArrayList<>();
    }

    public static Object dial(Object target, Object tls, Object request) {
        Tuple3 tt = (Tuple3) target;
        Tuple3 tl = (Tuple3) tls;
        Tuple2 rq = (Tuple2) request;
        DialArgs a = new DialArgs();
        a.addresses = strings(tt.get(0));
        a.port = Args.i(tt, 1);
        a.timeoutMs = Args.i(tt, 2);
        Tuple2 first = (Tuple2) tl.get(0);
        a.tls = b(first.get(0));
        a.serverName = Rt.str(first.get(1));
        Tuple2 verif = (Tuple2) tl.get(1);
        a.verification = Args.i(verif, 0);
        a.pem = Rt.str(verif.get(1));
        a.http2 = b(((Tuple2) tl.get(2)).get(0));
        a.target = hs(rq.get(0));
        List<String[]> pairs = headerPairs(rq.get(1));
        a.request = WsHandshake.serializeRequest(a.target, pairs);
        if (a.http2) {
            String[] auth = {""};
            h2RequestFields(pairs, auth, a.h2Headers);
            a.authority = auth[0];
        }
        if (a.timeoutMs < 0) {
            a.timeoutMs = 0;
        }
        return Task.binding(resume -> {
            WsTables.ensure();
            if (a.addresses.isEmpty()) {
                return WsPark.now(resume, fail("ENOTFOUND", "connect ENOTFOUND"));
            }
            if (!a.tls) {
                a.http2 = false;
                return startDial(a, null, null, resume);
            }
            return prepareTls(a, resume);
        });
    }

    /** The first stage of a TLS dial: the client settings are built on a service thread (loading CAs blocks). */
    private static Runnable prepareTls(DialArgs a, Resume resume) {
        Task stage1 = Tasks.blocking(() -> {
            WsNet.Connector cn = WsNet.connector();
            List<String> h1 = List.of("http/1.1");
            Object cfg, cfgH1 = null;
            try {
                cfg = cn.tlsClient(a.verification, a.pem, a.serverName, a.http2 ? List.of("h2", "http/1.1") : h1);
                if (a.http2) {
                    cfgH1 = cn.tlsClient(a.verification, a.pem, a.serverName, h1);
                }
            } catch (WsTls.Failure f) {
                return new Object[] {null, null, f.code.isEmpty() ? "ERR_SSL_UNKNOWN" : f.code, f.getMessage()};
            }
            return new Object[] {cfg, cfgH1, null, null};
        }, r -> {
            if (r[2] != null) {
                return fail((String) r[2], (String) r[3]);
            }
            // The second stage, as dialStage2Body: a Task of its own that the first stage continues with.
            return Task.binding(res2 -> startDial(a, r[0], r[1], res2));
        });
        // Run stage 1 as this binding's continuation.
        resume.resume(stage1);
        return null;
    }

    private static Runnable startDial(DialArgs a, Object tlsCfg, Object h1Cfg, Resume resume) {
        WsTables.ensure();
        long token = WsPark.park(resume, "WebSocket.dial");
        WsDial.DialSpec spec = new WsDial.DialSpec();
        spec.addresses = a.addresses;
        spec.port = a.port;
        spec.deadlineMs = a.timeoutMs > 0 ? WsReactor.nowMs() + a.timeoutMs : 0;
        spec.tls = tlsCfg;
        spec.isTls = a.tls;
        spec.request = a.request;
        spec.http2 = a.http2 && a.tls && h1Cfg != null;
        spec.h1Tls = h1Cfg;
        spec.target = a.target;
        spec.authority = a.authority;
        spec.h2Headers = a.h2Headers;
        spec.token = token;
        WsDial.DialJob job = new WsDial.DialJob(spec);
        WsTables.pendingDials.put(token, job);
        WsReactor.submit(job::start);
        return WsPark.killHandle(token, WsTables::cancelPendingDial);
    }

    // --- readUpgrade ------------------------------------------------------------------------------------

    public static Object readUpgrade(long connId, long timeoutMs) {
        return Task.binding(resume -> {
            WsTables.ensure();
            WsNet.TakeOver t = WsNet.takeOver().takeOver(connId, "upgraded to WebSocket");
            long token = WsPark.park(resume, "WebSocket.readUpgrade");
            if (t instanceof WsNet.Ok ok) {
                WsReactor.submit(() -> WsConn.open(ok.transport(), new WsDial.UpgradeReadProtocol(token, timeoutMs),
                        ok.bufferedReadAhead()));
                return null;
            }
            WsEvents.Event ev = new WsEvents.Event();
            ev.kind = WsEvents.Kind.UPGRADE_READ;
            ev.token = token;
            ev.failed = true;
            if (t instanceof WsNet.Taken) {
                ev.code = "EBUSY";
                ev.message = "upgradeRequest EBUSY: the connection was taken over already";
            } else if (t instanceof WsNet.Busy) {
                ev.code = "EBUSY";
                ev.message = "upgradeRequest EBUSY: the connection has a read, write or close in progress";
            } else {
                ev.code = "ECANCELED";
                ev.message = "socket closed";
            }
            WsEvents.post(ev);
            return null;
        });
    }

    // --- open -------------------------------------------------------------------------------------------

    private static long closeTimeoutOverride = -1;

    /** {@code ECO_WS_CLOSE_TIMEOUT_MS_FOR_TEST} (WebSocket.cpp:429-440), read once. */
    private static long closeTimeoutOverrideForTest() {
        if (closeTimeoutOverride < 0) {
            long v = 0;
            String s = java.lang.System.getenv("ECO_WS_CLOSE_TIMEOUT_MS_FOR_TEST");
            if (s != null && !s.isEmpty()) {
                try {
                    v = Long.parseLong(s.trim());
                } catch (NumberFormatException e) {
                    v = 0;
                }
            }
            closeTimeoutOverride = v;
        }
        return closeTimeoutOverride;
    }

    public static Object open(long id, Object response, Object params, Object fromWire, Object toWire) {
        Tuple2 resp = (Tuple2) response;
        long status = Args.i(resp, 0);
        List<String[]> headers = headerPairs(resp.get(1));
        Tuple3 p = (Tuple3) params;
        Tuple3 t1 = (Tuple3) p.get(0), t2 = (Tuple3) p.get(1), t3 = (Tuple3) p.get(2);
        long role = Args.i(t1, 0), mode = Args.i(t1, 1), maxMsg = Args.i(t1, 2);
        long hbInterval = Args.i(t2, 0), hbTimeout = Args.i(t2, 1), closeTimeout = Args.i(t2, 2);
        long threshold = Args.i(t3, 0);
        Tuple2 ours = (Tuple2) t3.get(1), peers = (Tuple2) t3.get(2);
        boolean ourNoCtx = b(ours.get(0)), peerNoCtx = b(peers.get(0));
        long ourBits = Args.i(ours, 1), peerBits = Args.i(peers, 1);
        return Task.binding(resume -> {
            WsTables.ensure();
            WsTables.Handshake h = WsTables.handshakes.get(id);
            if (h == null) {
                return WsPark.now(resume, fail("EINVAL", "open EINVAL: the handshake was answered already"));
            }
            if (mode != 1 && mode != 2) {
                return WsPark.now(resume, fail("EINVAL", "open EINVAL: unknown mode"));
            }
            if (role != (h.server ? 1 : 0)) {
                return WsPark.now(resume, fail("EINVAL", "open EINVAL: the role does not match the handshake"));
            }
            WsTables.handshakes.remove(id);
            long peerHold = h.peerHold;
            try {
                byte[] resp1 = role == 1 && h.h2 == null
                        ? WsHandshake.bytes(WsHandshake.serializeResponse((int) status, headers, false, ""))
                        : WsFrame.NONE;
                WsCore.Config cfg = new WsCore.Config();
                cfg.server = role == 1;
                cfg.maxMessage = maxMsg > 0 ? maxMsg : 0;
                cfg.heartbeatInterval = hbInterval > 0 ? hbInterval : 0;
                cfg.heartbeatTimeout = hbTimeout > 0 ? hbTimeout : 0;
                cfg.closeTimeout = closeTimeout > 0 ? closeTimeout : 30000;
                if (closeTimeoutOverrideForTest() > 0) {
                    cfg.closeTimeout = closeTimeoutOverrideForTest();
                }
                cfg.streamed = mode == 2;
                cfg.deflate = threshold >= 0;
                cfg.threshold = threshold >= 0 ? threshold : 0;
                cfg.ourNoContext = ourNoCtx;
                cfg.ourBits = (int) (ourBits >= 8 && ourBits <= 15 ? ourBits : 15);
                cfg.peerNoContext = peerNoCtx;
                cfg.peerBits = (int) (peerBits >= 8 && peerBits <= 15 ? peerBits : 15);
                cfg.wsId = WsTables.nextWsId++;
                long wsId = cfg.wsId;
                WsCore core = new WsCore(cfg);
                long token = WsPark.park(resume, "WebSocket.open");
                WsTables.Entry entry = new WsTables.Entry();
                entry.core = core;
                WsTables.sockets.put(wsId, entry);
                H2PendingUpgrade h2 = h.h2;
                if (h2 != null) {
                    List<String[]> jh = javaPairs(headers);
                    WsReactor.submit(() -> {
                        WsEvents.Event ev = new WsEvents.Event();
                        ev.kind = WsEvents.Kind.OPENED;
                        ev.token = token;
                        ev.wsId = wsId;
                        WsEndpoint[] eps = new WsEndpoint[2];
                        boolean ok = h2.describe(eps);
                        if (ok) {
                            ev.local = eps[0] != null ? eps[0] : WsEndpoint.NONE;
                            ev.remote = eps[1] != null ? eps[1] : WsEndpoint.NONE;
                            WsH2Port port = new WsH2Port(core);
                            ok = h2.accept((int) status, jh, port);
                            if (!ok) {
                                port.bindNow(null, WsFrame.NONE);
                            }
                        } else {
                            core.portClosed();
                        }
                        if (!ok) {
                            ev.failed = true;
                            ev.code = "ECONNRESET";
                            ev.message = "socket closed";
                        }
                        WsEvents.post(ev);
                    });
                } else {
                    WsTables.Handshake hh = h;
                    WsReactor.submit(() -> openOnConn(hh.conn, core, resp1, token, wsId));
                }
                long rid = Streams.createMappedSource(new WsChannels.Read(core, wsId), fromWire);
                long wid = Streams.createMappedSink(new WsChannels.Write(core, wsId), toWire);
                WsTables.Entry e = WsTables.findWs(wsId);
                if (e != null) {
                    e.readableId = rid;
                    e.writableId = wid;
                }
                return null;
            } finally {
                WsPark.release(peerHold);
            }
        });
    }

    /** {@code wsOpenOnConn} (WebSocket.cpp:378-426). Reactor thread. */
    static void openOnConn(WsConn c, WsCore core, byte[] response, long tok, long wsId) {
        WsHandshake.HoldProtocol hold = c != null && c.protocol() instanceof WsHandshake.HoldProtocol x ? x : null;
        Http2Client h2c = c != null && hold == null && c.protocol() instanceof Http2Client y ? y : null;
        WsEvents.Event ev = new WsEvents.Event();
        ev.kind = WsEvents.Kind.OPENED;
        ev.token = tok;
        ev.wsId = wsId;
        if ((hold == null && h2c == null) || c.phase() != WsConn.Phase.OPEN || c.closing() || c.aborted()) {
            core.portClosed();
            ev.failed = true;
            ev.code = "ECONNRESET";
            ev.message = "socket closed";
            WsEvents.post(ev);
            return;
        }
        ev.local = c.local();
        ev.remote = c.remote();
        if (h2c != null) {
            WsH2Port port = new WsH2Port(core);
            if (!h2c.bindPort(port)) {
                port.bindNow(null, WsFrame.NONE);
                ev.failed = true;
                ev.code = "ECONNRESET";
                ev.message = "socket closed";
            }
            WsEvents.post(ev);
            return;
        }
        byte[] left = hold.takeLeftover();
        c.setNoDelay(true);
        c.setProtocol(new WsProtocol(core, response), left);
        if (!core.isAttached()) {
            core.portClosed();
            ev.failed = true;
            ev.code = "ECONNRESET";
            ev.message = "socket closed";
        }
        WsEvents.post(ev);
    }

    // --- reject / abandon -------------------------------------------------------------------------------

    public static Object reject(long id, Object response) {
        Tuple3 r = (Tuple3) response;
        long status0 = Args.i(r, 0);
        List<String[]> headers = headerPairs(r.get(1));
        String body = hs(r.get(2));
        return Task.binding(resume -> {
            WsTables.ensure();
            WsTables.Handshake h = WsTables.handshakes.get(id);
            if (h == null || !h.server) {
                return WsPark.now(resume, Task.succeed(Empty.INSTANCE));
            }
            WsTables.handshakes.remove(id);
            long peerHold = h.peerHold;
            try {
                long status = status0 < 100 || status0 > 999 ? 400 : status0;
                long token = WsPark.park(resume, "WebSocket.reject");
                Runnable done = () -> {
                    WsEvents.Event ev = new WsEvents.Event();
                    ev.kind = WsEvents.Kind.OP_DONE;
                    ev.token = token;
                    WsEvents.post(ev);
                };
                if (h.h2 != null) {
                    H2PendingUpgrade h2 = h.h2;
                    List<String[]> jh = javaPairs(headers);
                    byte[] bb = WsHandshake.bytes(body);
                    WsReactor.submit(() -> h2.reject((int) status, jh, bb, done));
                    return null;
                }
                byte[] bytes = WsHandshake.bytes(WsHandshake.serializeResponse((int) status, headers, true, body));
                WsReactor.submit(() -> {
                    WsConn c = h.conn;
                    if (c == null || c.phase() != WsConn.Phase.OPEN || c.closing() || c.aborted()) {
                        done.run();
                        return;
                    }
                    c.write(bytes, err -> done.run());
                    c.closeGraceful(WsConn.FACE_DRAIN_MS);
                });
                return null;
            } finally {
                WsPark.release(peerHold);
            }
        });
    }

    public static Object abandon(long id) {
        return Tasks.sync(() -> {
            WsTables.ensure();
            WsTables.Handshake h = WsTables.handshakes.remove(id);
            if (h != null) {
                WsPark.release(h.peerHold);
                WsReactor.submit(() -> {
                    WsConn c = h.conn;
                    if (c != null) {
                        c.abort();
                    }
                });
                if (h.h2 != null) {
                    H2PendingUpgrade h2 = h.h2;
                    WsReactor.submit(h2::abandon);
                }
            }
            return Task.succeed(Empty.INSTANCE);
        });
    }

    // --- close / closed / ping / openOutgoing -----------------------------------------------------------

    public static Object close(long wsId, long code, Object reason) {
        byte[] rs = WsTables.utf8(reason);
        return Task.binding(resume -> {
            WsTables.ensure();
            WsTables.Entry e = WsTables.findWs(wsId);
            if (e == null || e.closed || e.core == null) {
                return WsPark.now(resume, Task.succeed(Empty.INSTANCE));
            }
            WsCore core = e.core;
            WsTables.closeStarted(wsId);
            long token = WsPark.park(resume, "WebSocket.close");
            WsReactor.submit(() -> core.startClose((int) code, rs, token));
            return null;
        });
    }

    public static Object closed(long wsId) {
        return Task.binding(resume -> {
            WsTables.ensure();
            WsTables.Entry e = WsTables.findWs(wsId);
            if (e == null || e.closed) {
                WsTables.CloseInfo info = e != null ? e.info : WsTables.recentCloseInfo(wsId);
                return WsPark.now(resume, Task.succeed(WsTables.closeInfoTuple(info)));
            }
            long token = WsPark.park(resume, "WebSocket.closed");
            e.closedWaiters.add(token);
            return WsPark.killHandle(token, WsTables::cancelClosedWaiter);
        });
    }

    public static Object ping(long wsId) {
        return Task.binding(resume -> {
            WsTables.ensure();
            WsTables.Entry e = WsTables.findWs(wsId);
            if (e == null || e.closed || e.core == null) {
                return WsPark.now(resume, fail("ECANCELED", "ping ECANCELED: the WebSocket is closed"));
            }
            WsCore core = e.core;
            long token = WsPark.park(resume, "WebSocket.ping");
            WsReactor.submit(() -> core.startPing(token));
            return null;
        });
    }

    public static Object openOutgoing(long wsId, long kind) {
        return Tasks.sync(() -> {
            WsTables.ensure();
            WsTables.Entry e = WsTables.findWs(wsId);
            if (e == null || e.closed || e.core == null) {
                return fail("ECANCELED", "socket closed");
            }
            WsCore core = e.core;
            long seq = ++e.outSeq;
            int opcode = kind == 1 ? WsFrame.OP_TEXT : WsFrame.OP_BINARY;
            WsReactor.submit(() -> core.openOutgoing(seq, opcode));
            WsChannels.Out ch = new WsChannels.Out(core, seq);
            long pid = kind == 1 ? Streams.createTextChannelSink(ch) : Streams.createChannelSink(ch);
            return Task.succeedJ(pid);
        });
    }
}
