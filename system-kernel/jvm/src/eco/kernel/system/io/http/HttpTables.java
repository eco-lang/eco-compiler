package eco.kernel.system.io.http;

import eco.kernel.system.io.http.HttpModel.HttpEvent;
import eco.kernel.system.io.http.HttpModel.RequestData;
import eco.kernel.system.io.http.HttpModel.ResponseData;
import eco.kernel.system.io.http.HttpModel.ServerConfig;
import eco.kernel.system.io.http.HttpModel.ServerReactorState;
import eco.kernel.system.io.net.Conn;
import eco.kernel.system.io.net.ListenerHandler;
import eco.kernel.system.io.net.NetReactor;
import eco.kernel.system.io.net.Transport;
import eco.runtime.platform.EventLoop;
import eco.runtime.platform.Tasks;
import java.nio.channels.ServerSocketChannel;
import eco.runtime.LongDeque;
import eco.runtime.LongMap;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.concurrent.ConcurrentLinkedQueue;
import java.util.function.IntConsumer;

/**
 * The eco-thread tables of {@code Http.Server}: a port of native HttpTables.hpp/.cpp, whose file comment is the
 * specification. The reactor reports through one queue of {@link HttpEvent}s ({@link #post}, any thread), drained on
 * the eco thread by an event-loop async source; the eco thread reaches the reactor only by submitting commands.
 * Requests that arrive while nothing subscribes to their server are parked (bounded at 4 x {@code maxBodySize},
 * always at least one; 503 beyond, and 503 for those still parked when the server closes). Holds: a server holds one
 * (SUBSCRIPTION) while subscribed and not closed; a delivered request one (ITEM) until answered or taken as an
 * upgrade; a respond or closeServer task one (its Task binding's) until its RespondDone / ServerClosed is drained.
 * The JVM has no heap reset, so the native heap-generation checks have no counterpart. Eco thread only, except
 * {@link #post}.
 */
public final class HttpTables {
    private HttpTables() {}

    /** The manager's side (native {@code HttpManagerHooks}). */
    public interface ManagerHooks {
        boolean hasSubscriber(long serverId);

        /** Hands request {@code key} of {@code serverId} to its subscribers; may run Elm code. */
        void deliver(long serverId, long key, RequestData req);
    }

    private static final class ServerEntry {
        ListenerHandler listener;
        ServerReactorState rstate;
        ServerConfig cfg;
        boolean closed;
        EventLoop.Hold subHold;
        final List<Tasks.Completion> closeWaiters = new ArrayList<>();
        final LongDeque parked = new LongDeque();
        long parkedBytes;
    }

    private static final class KeyEntry {
        long serverId;
        Conn conn;
        EventLoop.Hold hold;
        boolean parked;
        long parkedSize;
        RequestData req;
        boolean gone;
    }

    private static final ConcurrentLinkedQueue<HttpEvent> QUEUE = new ConcurrentLinkedQueue<>();
    private static volatile boolean parkedReady;
    private static boolean installed;
    private static final LongMap<ServerEntry> SERVERS = new LongMap<>();
    private static final LongMap<KeyEntry> KEYS = new LongMap<>();
    private static final LongMap<Tasks.Completion> TOKENS = new LongMap<>();
    private static long nextServerId = 1;
    private static long nextToken = 1;
    private static ManagerHooks hooks;

    /** Queues {@code ev} for the drain and wakes the loop. Any thread. */
    public static void post(HttpEvent ev) {
        QUEUE.add(ev);
        EventLoop.wake();
    }

    /** Registers the drain with the event loop, once. Eco thread. */
    public static void ensure() {
        if (installed) {
            return;
        }
        installed = true;
        EventLoop.registerAsyncSource(HttpTables::drain, () -> !QUEUE.isEmpty() || parkedReady);
    }

    /** Forgets every server, key and queued event (self-tests that reset the event loop between cases). */
    public static void resetForTest() {
        installed = false;
        QUEUE.clear();
        parkedReady = false;
        SERVERS.clear();
        KEYS.clear();
        TOKENS.clear();
        hooks = null;
    }

    /** Installs the manager's hooks. Eco thread. */
    public static void setHooks(ManagerHooks h) {
        hooks = h;
    }

    private static boolean hasSubscriber(long id) {
        return hooks != null && hooks.hasSubscriber(id);
    }

    private static void managerDeliver(long id, long key, RequestData req) {
        if (hooks != null) {
            hooks.deliver(id, key, req);
        }
    }

    private static void eraseKey(long key) {
        KeyEntry k = KEYS.remove(key);
        if (k == null) {
            return;
        }
        if (k.hold != null) {
            k.hold.release();
        }
        if (k.parked) {
            ServerEntry s = SERVERS.get(k.serverId);
            if (s != null) {
                s.parked.remove(key);
                s.parkedBytes -= Math.min(s.parkedBytes, k.parkedSize);
            }
        }
    }

    private static void onConnGone(long key) {
        KeyEntry k = KEYS.get(key);
        if (k == null) {
            return;
        }
        if (k.parked || k.req == null || k.req.upgrade.isEmpty() || k.gone) {
            eraseKey(key);
            return;
        }
        if (k.hold != null) {
            k.hold.release();
        }
        k.hold = null;
        k.req = null;
        k.conn = null;
        k.gone = true;
    }

    private static void submitResponse(Conn conn, long key, ResponseData r, boolean forceClose, long token) {
        NetReactor.instance().submit(() -> {
            IntConsumer done = null;
            if (token != 0) {
                done = err -> {
                    HttpEvent ev = new HttpEvent();
                    ev.kind = HttpEvent.Kind.RESPOND_DONE;
                    ev.token = token;
                    post(ev);
                };
            }
            if (!Http1Protocol.respondOn(conn, key, r, forceClose, done) && done != null) {
                done.accept(eco.kernel.system.io.Errno.ECANCELED);
            }
        });
    }

    private static void respond503(long key) {
        KeyEntry k = KEYS.get(key);
        if (k == null) {
            return;
        }
        Conn conn = k.conn;
        eraseKey(key);
        ResponseData r = new ResponseData();
        r.status = 503;
        submitResponse(conn, key, r, true, 0);
    }

    private static long requestSize(RequestData r) {
        long n = r.method.length() + r.url.length() + r.body.length + 64;
        for (HttpModel.Header h : r.headers) {
            n += h.name().length() + h.value().length() + 4;
        }
        return n;
    }

    private static void onRequest(HttpEvent ev) {
        long id = ev.serverId;
        long key = ev.key;
        KeyEntry k = new KeyEntry();
        k.serverId = id;
        k.conn = ev.conn;
        if (!ev.req.upgrade.isEmpty()) {
            k.req = ev.req;
        }
        KEYS.put(key, k);
        boolean subscribed = hasSubscriber(id);
        ServerEntry s = SERVERS.get(id);
        if (!subscribed && (s == null || s.closed)) {
            respond503(key);
            return;
        }
        if (subscribed && (s == null || s.parked.isEmpty())) {
            k.hold = EventLoop.acquireHold(EventLoop.HoldKind.ITEM, "Http.Server.request");
            managerDeliver(id, key, ev.req);
            return;
        }
        long size = requestSize(ev.req);
        long budget = Math.max(s.cfg.maxBodySize, 0) * 4;
        if (s.parkedBytes + size > budget && !s.parked.isEmpty()) {
            respond503(key);
            return;
        }
        k.parked = true;
        k.parkedSize = size;
        k.req = ev.req;
        s.parked.addLast(key);
        s.parkedBytes += size;
        if (subscribed) {
            parkedReady = true;
        }
    }

    private static void deliverParked() {
        long[] ids = SERVERS.keys();
        Arrays.sort(ids);
        int n = 0;
        for (long id : ids) {
            if (!SERVERS.get(id).parked.isEmpty() && hasSubscriber(id)) {
                ids[n++] = id;
            }
        }
        for (int i = 0; i < n; i++) {
            long id = ids[i];
            while (true) {
                ServerEntry s = SERVERS.get(id);
                if (s == null || s.parked.isEmpty() || !hasSubscriber(id)) {
                    break;
                }
                long key = s.parked.pollFirst();
                KeyEntry k = KEYS.get(key);
                if (k == null) {
                    continue;
                }
                s.parkedBytes -= Math.min(s.parkedBytes, k.parkedSize);
                k.parked = false;
                k.parkedSize = 0;
                k.hold = EventLoop.acquireHold(EventLoop.HoldKind.ITEM, "Http.Server.request");
                RequestData req = k.req;
                if (req.upgrade.isEmpty()) {
                    k.req = null;
                }
                managerDeliver(id, key, req);
            }
        }
    }

    private static void resumeUnit(long token) {
        Tasks.Completion c = TOKENS.remove(token);
        if (c != null) {
            c.succeed(eco.runtime.Empty.INSTANCE);
            EventLoop.drain();
        }
    }

    private static void onServerClosed(long id) {
        ServerEntry e = SERVERS.remove(id);
        if (e == null) {
            return;
        }
        if (e.subHold != null) {
            e.subHold.release();
            e.subHold = null;
        }
        for (long key : KEYS.keys()) {
            KeyEntry k = KEYS.get(key);
            if (k.gone && k.serverId == id) {
                KEYS.remove(key);
            }
        }
        for (long key : e.parked.toArray()) {
            respond503(key);
        }
        for (Tasks.Completion c : e.closeWaiters) {
            c.succeed(eco.runtime.Empty.INSTANCE);
            EventLoop.drain();
        }
    }

    private static void drain() {
        if (parkedReady) {
            parkedReady = false;
            deliverParked();
        }
        HttpEvent ev;
        while ((ev = QUEUE.poll()) != null) {
            switch (ev.kind) {
                case REQUEST -> onRequest(ev);
                case RESPOND_DONE -> resumeUnit(ev.token);
                case CONN_GONE -> onConnGone(ev.key);
                case SERVER_CLOSED -> onServerClosed(ev.serverId);
            }
            if (parkedReady) {
                parkedReady = false;
                deliverParked();
            }
        }
    }

    // --- API ------------------------------------------------------------------------------------------

    /**
     * {@code httpTablesStartServer}: makes the listening {@code channel} a server and returns its id. {@code cfg}
     * gets the id; {@code transport} (null for plain) builds each connection's transport.
     */
    public static long startServer(ServerSocketChannel channel, boolean isV6, ServerConfig cfg, long maxConnections,
            Transport.Factory transport) {
        ensure();
        long id = nextServerId++;
        cfg.serverId = id;
        ServerReactorState rstate = new ServerReactorState(cfg);
        ListenerHandler h = new ListenerHandler(channel, id, false, isV6, "", false, transport);
        h.setCallbackMode(c -> Http1Protocol.makeServerProtocol(c, rstate), maxConnections < 0 ? -1 : maxConnections);
        ServerEntry e = new ServerEntry();
        e.listener = h;
        e.rstate = rstate;
        e.cfg = cfg;
        SERVERS.put(id, e);
        NetReactor.instance().submit(h::start);
        return id;
    }

    /** {@code httpTablesRespond}: false, doing nothing, for an unknown key; else {@code done} is completed later. */
    public static boolean respond(long key, Tasks.Completion done, ResponseData resp) {
        KeyEntry k = KEYS.get(key);
        if (k == null) {
            return false;
        }
        if (k.gone) {
            eraseKey(key);
            return false;
        }
        Conn conn = k.conn;
        eraseKey(key);
        long token = nextToken++;
        TOKENS.put(token, done);
        submitResponse(conn, key, resp, false, token);
        return true;
    }

    /** {@code httpTablesCloseServer}: false for an unknown server; else {@code done} completes at ServerClosed. */
    public static boolean closeServer(long serverId, long deadlineMs, Tasks.Completion done) {
        ServerEntry s = SERVERS.get(serverId);
        if (s == null) {
            return false;
        }
        s.closeWaiters.add(done);
        if (s.closed) {
            return true;
        }
        s.closed = true;
        if (s.subHold != null) {
            s.subHold.release();
            s.subHold = null;
        }
        long[] parked = s.parked.toArray();
        s.parked.clear();
        s.parkedBytes = 0;
        for (long key : parked) {
            KeyEntry k = KEYS.get(key);
            if (k != null) {
                k.parked = false;
            }
            respond503(key);
        }
        ListenerHandler listener = s.listener;
        ServerReactorState rstate = s.rstate;
        long ms = Math.max(0, deadlineMs);
        NetReactor.instance().submit(() -> {
            listener.close();
            Http1Protocol.serverClosing(rstate, NetReactor.instance().nowMs() + ms);
            HttpEvent ev = new HttpEvent();
            ev.kind = HttpEvent.Kind.SERVER_CLOSED;
            ev.serverId = serverId;
            post(ev);
        });
        return true;
    }

    /** What {@link #takeUpgrade} found. */
    public enum Take { TAKEN, GONE, REFUSED }

    /** The result of a take: the request, its connection and its delivery hold (owned by the caller). */
    public static final class Taken {
        public RequestData req;
        public Conn conn;
        public EventLoop.Hold hold;
    }

    /** {@code httpTablesTakeUpgrade}. */
    public static Take takeUpgrade(long key, Taken out) {
        KeyEntry k = KEYS.get(key);
        if (k == null) {
            return Take.REFUSED;
        }
        if (k.gone) {
            eraseKey(key);
            return Take.GONE;
        }
        if (k.parked || k.req == null || k.req.upgrade.isEmpty()) {
            return Take.REFUSED;
        }
        out.req = k.req;
        out.conn = k.conn;
        out.hold = k.hold;
        k.hold = null;
        eraseKey(key);
        return Take.TAKEN;
    }

    /** {@code httpTablesSubscriptionsChanged}. */
    public static void subscriptionsChanged() {
        ensure();
        long[] ids = SERVERS.keys();
        Arrays.sort(ids);
        for (long id : ids) {
            ServerEntry e = SERVERS.get(id);
            boolean want = !e.closed && hasSubscriber(id);
            if (want && e.subHold == null) {
                e.subHold = EventLoop.acquireHold(EventLoop.HoldKind.SUBSCRIPTION, "Http.Server.onRequest");
            }
            if (!want && e.subHold != null) {
                e.subHold.release();
                e.subHold = null;
            }
        }
        for (long id : ids) {
            if (!SERVERS.get(id).parked.isEmpty() && hasSubscriber(id)) {
                parkedReady = true;
                return;
            }
        }
    }
}
