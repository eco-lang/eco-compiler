package eco.kernel.system;

import eco.kernel.system.io.Args;
import eco.kernel.elm.bytes.ElmBytes;
import eco.kernel.elm.html.HtmlWriter;
import eco.kernel.system.io.Errno;
import eco.kernel.system.io.http.H1Wire;
import eco.kernel.system.io.http.HttpModel;
import eco.kernel.system.io.http.HttpModel.Header;
import eco.kernel.system.io.http.HttpModel.RequestData;
import eco.kernel.system.io.http.HttpModel.ResponseData;
import eco.kernel.system.io.http.HttpModel.ServerConfig;
import eco.kernel.system.io.http.HttpTables;
import eco.kernel.system.io.http.HttpText;
import eco.kernel.system.io.http.HttpUpgrade;
import eco.kernel.system.io.net.NetOps;
import eco.kernel.system.io.net.TlsConfig;
import eco.kernel.system.io.net.TlsTransport;
import eco.kernel.system.io.net.Transport;
import eco.kernel.system.io.ws.WsEndpoint;
import eco.kernel.system.io.ws.WsHandshakes;
import eco.runtime.platform.EventLoop;
import eco.runtime.platform.Manager;
import eco.runtime.platform.Router;
import eco.runtime.platform.Task;
import eco.runtime.platform.Tasks;
import eco.runtime.Closure;
import eco.runtime.Cons;
import eco.runtime.Custom;
import eco.runtime.EStrBuilder;
import eco.runtime.Empty;
import eco.runtime.LongMap;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import eco.runtime.Tuple2;
import eco.runtime.Tuple3;
import java.io.IOException;
import java.net.BindException;
import java.net.Inet4Address;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.StandardSocketOptions;
import java.net.UnknownHostException;
import java.nio.channels.ServerSocketChannel;
import java.util.ArrayList;
import java.util.List;

/**
 * The kernels of {@code Eco.Kernel.HttpServer} and the {@code Http.Server} effect manager: a port of
 * system-kernel/src/eco-system/HttpServer/ (HttpServerExports.cpp, HttpServer.cpp, HttpServerManager.cpp,
 * HttpUpgrade.cpp, HttpServerService.cpp {@code listenOn}). The connections run on the shared sockets reactor
 * ({@code eco.kernel.system.io.net}) with the protocols of {@code eco.kernel.system.io.http}; the eco-thread bookkeeping is
 * {@link HttpTables}. Every kernel returns a Task; nothing happens until it runs.
 *
 * <p>Kernels: {@code createServer (Object, long)}, {@code createServerWith (Object, Object, Object)},
 * {@code respond (long, long, Object, Object)}, {@code respondHtml (long, long, Object, Object, Object)},
 * {@code closeServer (long, long)}, {@code takeUpgrade (long)}; all return a Task.
 */
public final class HttpServer {
    private HttpServer() {}

    static {
        Managers.provide("Http.Server", ServerManager::new);
    }

    // =============================================================================================
    // createServer / createServerWith (HttpServer.cpp:140-300)
    // =============================================================================================

    /** The outcome of a listen on a service thread: a channel or a failure (plain data only). */
    private record Listened(ServerSocketChannel channel, boolean isV6, String address, long port, String code,
            String message, TlsConfig.Server tls) {}

    private static Listened failed(String code, String message) {
        return new Listened(null, false, "", 0, code, message, null);
    }

    /**
     * {@code HttpSrv::listenOn} (HttpServerService.cpp:236-310): resolves {@code host} (empty: every address),
     * tries the addresses IPv4 first, and listens (backlog 511, SO_REUSEADDR) on the first that works. Service
     * thread.
     */
    static Listened listenOn(String host, long port) {
        String where = H1Wire.authorityOf(host, port);
        if (port < 0 || port > 65535) {
            return failed("ERR_SOCKET_BAD_PORT", "Port should be >= 0 and < 65536. Received " + port + ".");
        }
        List<InetAddress> addrs = new ArrayList<>();
        try {
            if (host.isEmpty()) {
                addrs.add(InetAddress.getByAddress(new byte[4]));
                addrs.add(InetAddress.getByAddress(new byte[16]));
            } else {
                for (InetAddress a : InetAddress.getAllByName(host)) {
                    addrs.add(a);
                }
            }
        } catch (UnknownHostException e) {
            return failed("ENOTFOUND", "getaddrinfo ENOTFOUND " + host);
        }
        List<InetAddress> ordered = new ArrayList<>();
        for (InetAddress a : addrs) {
            if (a instanceof Inet4Address) {
                ordered.add(a);
            }
        }
        for (InetAddress a : addrs) {
            if (!(a instanceof Inet4Address)) {
                ordered.add(a);
            }
        }
        int lastErr = 0;
        String lastSyscall = "listen";
        for (InetAddress a : ordered) {
            ServerSocketChannel ch;
            try {
                ch = ServerSocketChannel.open(a instanceof Inet4Address ? java.net.StandardProtocolFamily.INET
                        : java.net.StandardProtocolFamily.INET6);
            } catch (IOException | UnsupportedOperationException e) {
                lastErr = Errno.EAFNOSUPPORT;
                lastSyscall = "socket";
                continue;
            }
            try {
                ch.setOption(StandardSocketOptions.SO_REUSEADDR, true);
                ch.bind(new InetSocketAddress(a, (int) port), 511);
                ch.configureBlocking(false);
                long bound = port;
                String text = "";
                if (ch.getLocalAddress() instanceof InetSocketAddress isa) {
                    bound = isa.getPort();
                    text = addressText(isa.getAddress());
                }
                return new Listened(ch, !(a instanceof Inet4Address), text, bound, "", "", null);
            } catch (IOException e) {
                lastErr = Errno.errnoOf(e, e instanceof BindException ? Errno.EADDRINUSE : Errno.EIO);
                lastSyscall = "listen";
                try {
                    ch.close();
                } catch (IOException ignored) {
                    // Closed either way.
                }
            }
        }
        if (lastErr == 0) {
            lastErr = Errno.EADDRNOTAVAIL;
        }
        String code = Errno.name(lastErr);
        return failed(code, lastSyscall + " " + code + ": " + Errno.strerror(lastErr) + " " + where);
    }

    private static String addressText(InetAddress a) {
        return eco.kernel.system.io.net.NetAddr.format(a, !(a instanceof Inet4Address));
    }

    /** {@code serverResult}: {@code ( id, address, port )}. */
    private static Task serverResult(long id, String address, long port) {
        return Task.succeed(Shapes.tuple3JOJ(id, Rt.fromJavaString(address), port));
    }

    /** {@code createServer : String -> Int -> Task ( String, String ) ( Int, String, Int )}. */
    public static Object createServer(Object host, long port) {
        String h = HttpText.decodeLenient(HttpText.byteString(host));
        return Tasks.blocking(() -> listenOn(h, port), r -> {
            if (r.channel() == null) {
                return Errno.failFErr(r.code(), r.message());
            }
            ServerConfig cfg = new ServerConfig();
            cfg.fallbackAuthority = H1Wire.authorityOf(HttpText.toByteString(h), r.port());
            long id = HttpTables.startServer(r.channel(), r.isV6(), cfg, -1, null);
            return serverResult(id, r.address(), r.port());
        });
    }

    private static long i(Object v) {
        return (Long) v;
    }

    /**
     * {@code createServerWith : ( ( String, Int ), ( Int, Int ) ) -> Maybe ( String, String )
     * -> ( ( Int, Int, Int ), ( Int, Int, Int ) ) -> Task ( String, String ) ( Int, String, Int )}.
     */
    public static Object createServerWith(Object target, Object tls, Object limits) {
        Tuple2 t = (Tuple2) target;
        Tuple2 ap = (Tuple2) t.get(0);
        Tuple2 hm = (Tuple2) t.get(1);
        String address = HttpText.decodeLenient(HttpText.byteString(ap.get(0)));
        long port = Args.i(ap, 1);
        long protocols = Args.i(hm, 0);
        long maxConnections = Args.i(hm, 1);
        boolean hasTls = tls instanceof Custom;
        String chain = "";
        String key = "";
        if (hasTls) {
            Tuple2 pair = (Tuple2) ((Custom) tls).get(0);
            chain = HttpText.decodeLenient(HttpText.byteString(pair.get(0)));
            key = HttpText.decodeLenient(HttpText.byteString(pair.get(1)));
        }
        Tuple2 lim = (Tuple2) limits;
        Tuple3 times = (Tuple3) lim.get(0);
        Tuple3 sizes = (Tuple3) lim.get(1);
        ServerConfig cfg = new ServerConfig();
        cfg.keepAliveMs = Args.i(times, 0);
        cfg.headersMs = Args.i(times, 1);
        cfg.requestMs = Args.i(times, 2);
        cfg.maxBodySize = Args.i(sizes, 0);
        cfg.maxHeaderSize = Args.i(sizes, 1);
        cfg.maxConcurrentStreams = Args.i(sizes, 2);
        cfg.tls = hasTls;
        cfg.http1 = (protocols & 1) != 0;
        cfg.http2 = (protocols & 2) != 0;
        String chainPem = chain;
        String keyPem = key;
        return Tasks.binding(done -> {
            if (!cfg.http1 && !cfg.http2) {
                done.complete(Errno.failFErr("EINVAL", "listen: no protocols"));
                return null;
            }
            if (cfg.http2 && !hasTls) {
                done.complete(Errno.failFErr("EINVAL", "listen: http2 requires tls"));
                return null;
            }
            EventLoop.runOnService(() -> {
                TlsConfig.Server server = null;
                if (hasTls) {
                    List<String> alpn = new ArrayList<>();
                    if (cfg.http2) {
                        alpn.add("h2");
                    }
                    if (cfg.http1) {
                        alpn.add("http/1.1");
                    }
                    try {
                        server = TlsConfig.server(chainPem, keyPem, alpn, cfg.http1, cfg.http2);
                    } catch (TlsConfig.TlsError e) {
                        String code = e.code == null || e.code.isEmpty() ? "ERR_SSL_UNKNOWN" : e.code;
                        return failed(code, e.getMessage());
                    }
                }
                NetOps.ListenResult lr = NetOps.tcpListen(address, port, 511, false);
                if (lr.channel == null || !lr.code.isEmpty()) {
                    lr.discard();
                    return failed(lr.code, lr.message);
                }
                return new Listened(lr.channel, lr.isV6, lr.bound.text(), lr.bound.port(), "", "", server);
            }, r -> done.completeWith(() -> {
                if (r.channel() == null) {
                    return Errno.failFErr(r.code(), r.message());
                }
                ServerConfig c = cfg.copy();
                c.fallbackAuthority = H1Wire.authorityOf(HttpText.toByteString(r.address()), r.port());
                Transport.Factory tf = r.tls() == null ? null : TlsTransport.serverFactory(r.tls());
                long id = HttpTables.startServer(r.channel(), r.isV6(), c, maxConnections, tf);
                return serverResult(id, r.address(), r.port());
            }), err -> done.complete(Errno.failFErr(Errno.name(Errno.errnoOf(err)), String.valueOf(err.getMessage()))));
            return null;
        });
    }

    // =============================================================================================
    // respond / respondHtml / closeServer
    // =============================================================================================

    /** {@code copyHeaders}: one line per value of each {@code ( name, values )}. */
    private static List<Header> copyHeaders(Object headers) {
        List<Header> out = new ArrayList<>();
        for (Object l = headers; l instanceof Cons c; l = c.tail()) {
            Tuple2 h = (Tuple2) c.head();
            String name = HttpText.byteString(h.get(0));
            for (Object v = h.get(1); v instanceof Cons vc; v = vc.tail()) {
                out.add(new Header(name, HttpText.byteString(vc.head())));
            }
        }
        return out;
    }

    private static Object submitResponse(long key, ResponseData data) {
        return Tasks.binding(done -> {
            HttpTables.ensure();
            if (!HttpTables.respond(key, done, data)) {
                done.succeed(Empty.INSTANCE);
            }
            return null;
        });
    }

    /** {@code respond : Int -> Int -> List ( String, List String ) -> Bytes -> Task Never ()}. */
    public static Object respond(long key, long status, Object headers, Object body) {
        ResponseData data = new ResponseData();
        data.status = status;
        data.headers = copyHeaders(headers);
        data.body = ElmBytes.toByteArray(body);
        return submitResponse(key, data);
    }

    /**
     * {@code respondHtml : Int -> Int -> List ( String, List String ) -> Bool -> Html.Dom.Node -> Task Never ()}:
     * the body is {@code <!DOCTYPE html>} when {@code doctype}, then the node's HTML (HttpServer.cpp:325-339),
     * written when the Task runs.
     */
    public static Object respondHtml(long key, long status, Object headers, Object doctype, Object node) {
        return Tasks.binding(done -> {
            ResponseData data = new ResponseData();
            data.status = status;
            data.headers = copyHeaders(headers);
            EStrBuilder sb = new EStrBuilder(256);
            if (doctype == Boolean.TRUE) {
                sb.appendJava("<!DOCTYPE html>");
            }
            HtmlWriter.writeHtml(node, sb);
            data.body = HttpText.utf8(sb.build());

            HttpTables.ensure();
            if (!HttpTables.respond(key, done, data)) {
                done.succeed(Empty.INSTANCE);
            }
            return null;
        });
    }

    /** {@code closeServer : Int -> Int -> Task Never ()}. */
    public static Object closeServer(long serverId, long deadlineMs) {
        return Tasks.binding(done -> {
            HttpTables.ensure();
            if (!HttpTables.closeServer(serverId, deadlineMs, done)) {
                done.succeed(Empty.INSTANCE);
            }
            return null;
        });
    }

    // =============================================================================================
    // takeUpgrade (HttpUpgrade.cpp:180-246)
    // =============================================================================================

    /**
     * {@code takeUpgrade : Int -> Task ( String, String ) ( Int, ( String, String, String ), ( List ( String, List
     * String ), Bool, ( Int, String, Int ) ) )}: hands the upgrade request {@code key} to the WebSocket tables.
     */
    public static Object takeUpgrade(long key) {
        return Tasks.sync(() -> {
            HttpTables.ensure();
            HttpTables.Taken taken = new HttpTables.Taken();
            HttpTables.Take t = HttpTables.takeUpgrade(key, taken);
            if (t == HttpTables.Take.GONE) {
                return Errno.failFErr("ECANCELED", "socket closed");
            }
            if (t != HttpTables.Take.TAKEN) {
                return Errno.failFErr("EINVAL",
                        "upgradeRequest EINVAL: the request was answered already or is not an upgrade request");
            }
            RequestData req = taken.req;
            if (taken.conn == null) {
                if (taken.hold != null) {
                    taken.hold.release();
                }
                return Errno.failFErr("ECANCELED", "socket closed");
            }
            List<String[]> headers = new ArrayList<>();
            for (Header h : req.headers) {
                headers.add(new String[] {HttpText.decodeLenient(h.name()), HttpText.decodeLenient(h.value())});
            }
            WsEndpoint remote = new WsEndpoint(req.remote.kind(), req.remote.text(), req.remote.port());
            String method = HttpText.decodeLenient(req.method);
            String target = HttpText.decodeLenient(req.target);
            if ((req.flags & 3) == 2) {
                long hsId = WsHandshakes.addServerH2Handshake(HttpUpgrade.h2Pending(taken.conn, key), taken.hold);
                return Task.succeed(WsHandshakes.upgradeResult(hsId, method, target, "2", headers, true, remote));
            }
            HttpUpgrade.H1Taken h1 = HttpUpgrade.takeH1(taken.conn, key);
            long hsId = WsHandshakes.addServerHandshake(h1.transport(), h1.transport() == null ? null : h1.leftover(),
                    taken.hold);
            String version = (req.flags & 3) == 0 ? "1.0" : "1.1";
            return Task.succeed(WsHandshakes.upgradeResult(hsId, method, target, version, headers, false, remote));
        });
    }

    // =============================================================================================
    // The manager (HttpServerManager.cpp)
    // =============================================================================================

    /**
     * {@code Http.Server}'s manager: {@code MyCmd = Respond (Task Never ())}, {@code MySub = OnRequest Int tagger}.
     * {@code onEffects} replaces the taggers (grouped by server id, in subscription order), tells the tables, then
     * spawns every {@code Respond}'s task in list order and drains (HttpServerManager.cpp:161-210). A request is
     * delivered by calling each tagger of its server, as the subscriptions stood, on
     * {@code ( ( method, url ), ( headers, body ), ( key, flags, upgrade ) )} and sending the result to the program,
     * draining after each.
     */
    static final class ServerManager implements Manager, HttpTables.ManagerHooks {
        private Router router;
        private LongMap<List<Object>> taggers = new LongMap<>();

        ServerManager() {
            HttpTables.setHooks(this);
        }

        @Override
        public Task onEffects(Router r, List<Object> cmds, List<Object> subs, Object state) {
            LongMap<List<Object>> wanted = new LongMap<>();
            for (Object o : subs) {
                Custom sub = (Custom) o;
                if (sub.tag() != 0) {
                    continue;
                }
                long id = sub.getLong(0);
                List<Object> ts = wanted.get(id);
                if (ts == null) {
                    ts = new ArrayList<>();
                    wanted.put(id, ts);
                }
                ts.add(sub.get(1));
            }
            router = r;
            taggers = wanted;
            HttpTables.subscriptionsChanged();
            boolean spawned = false;
            for (Object o : cmds) {
                EventLoop.rawSpawn((Task) ((Custom) o).get(0));
                spawned = true;
            }
            if (spawned) {
                EventLoop.drain();
            }
            return Task.succeed(state);
        }

        @Override
        public boolean hasSubscriber(long serverId) {
            if (router == null) {
                return false;
            }
            List<Object> t = taggers.get(serverId);
            return t != null && !t.isEmpty();
        }

        @Override
        public void deliver(long serverId, long key, RequestData ev) {
            List<Object> ts = taggers.get(serverId);
            if (ts == null || ts.isEmpty()) {
                return;
            }
            Object hdrs = Empty.INSTANCE;
            for (int k = ev.headers.size() - 1; k >= 0; k--) {
                Header h = ev.headers.get(k);
                Object values = Shapes.cons(HttpText.elm(h.value()), Empty.INSTANCE);
                hdrs = Shapes.cons(Shapes.tuple2(HttpText.elm(h.name()), values), hdrs);
            }
            Object body = ElmBytes.wrap(ev.body);
            Object arg = Shapes.tuple3(Shapes.tuple2(HttpText.elm(ev.method), HttpText.elm(ev.url)), Shapes.tuple2(hdrs, body),
                    Shapes.tuple3JJO(key, ev.flags, HttpText.elm(ev.upgrade)));
            List<Object> snapshot = List.copyOf(ts);
            Router r = router;
            for (Object tagger : snapshot) {
                r.sendToApp(((Closure) tagger).call1(arg));
                EventLoop.drain();
            }
        }

        @Override
        public boolean hasCmdMap() {
            return true;
        }

        @Override
        public Object cmdMap(Object tagger, Object cmd) {
            return cmd;
        }

        @Override
        public boolean hasSubMap() {
            return true;
        }

        @Override
        public Object subMap(Object f, Object sub) {
            Custom s = (Custom) sub;
            if (s.tag() != 0) {
                return sub;
            }
            Object old = s.get(1);
            return Shapes.customJO(0, s.getLong(0), Closure.compose(f, old));
        }
    }
}
