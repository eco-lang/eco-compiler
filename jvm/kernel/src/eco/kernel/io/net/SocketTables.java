package eco.kernel.io.net;

import eco.kernel.platform.EventLoop;
import eco.kernel.platform.Task;
import eco.kernel.platform.Tasks;
import eco.kernel.io.Errno;
import eco.runtime.Rt;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.Iterator;
import java.util.List;
import java.util.Map;
import java.util.TreeMap;

/**
 * The eco thread's record of every stream socket handed to Elm code and every task waiting on one (a port of
 * system-kernel-cpp/src/eco-system/Socket/SocketTables.cpp; contract SocketTables.hpp:1-40).
 *
 * <p>Listeners by id ({@link ListenerEntry}: parked accepts oldest first, the held FIFO of accepted connections
 * nobody took yet, the close tokens), connections by id ({@link ConnEntry}: the {@link Conn} and its two stream ids),
 * and pending connects by token. A <i>token</i> names a parked task's {@link Tasks.Completion}
 * ({@link #park}/{@link #take}), as natively a resume token names a parked resume. Holds: each parked task holds
 * through its Completion; a listener named by an {@code onConnection} subscription takes a SUBSCRIPTION hold; held
 * connections hold nothing.
 *
 * <p>Delivery: an accepted connection is appended to its listener's held FIFO, which is then served from the front:
 * the oldest parked accept, else every {@code onConnection} tagger, else it stays held. A closing listener delivers
 * nothing; its held connections are aborted. Eco thread only.
 */
public final class SocketTables {
    private SocketTables() {}

    /** One open listener (SocketTables.hpp {@code ListenerEntry}). */
    public static final class ListenerEntry {
        public ListenerHandler handler;
        public SocketEvent.Endpoint bound;
        final ArrayDeque<Long> parkedAccepts = new ArrayDeque<>();
        final ArrayDeque<SocketEvent> held = new ArrayDeque<>();
        EventLoop.Hold subHold;
        boolean subscribed;
        boolean closing;
        final List<Long> closeTokens = new ArrayList<>();
    }

    /** One materialized connection (SocketTables.hpp {@code ConnEntry}). */
    public static final class ConnEntry {
        public Conn conn;
        public long readableId, writableId;
        public SocketEvent.Cred cred;
        public SocketEvent.TlsInfo tls;
        public boolean isUnix;
        public SocketEvent.Endpoint local = SocketEvent.Endpoint.NONE, remote = SocketEvent.Endpoint.NONE;
        int facesAlive = 2;
    }

    private static final Map<Long, ListenerEntry> LISTENERS = new HashMap<>();
    private static final Map<Long, ConnEntry> CONNS = new HashMap<>();
    private static final Map<Long, Conn> PENDING_CONNECTS = new HashMap<>();
    private static final Map<Long, Tasks.Completion> PARKED = new HashMap<>();
    private static long nextListenerId = 1;
    private static long nextConnId = 1;
    private static long nextToken = 1;
    private static boolean installed;

    // --- Parked tasks ----------------------------------------------------------------------------------

    /** Parks {@code c} and returns its token. */
    public static long park(Tasks.Completion c) {
        long t = nextToken++;
        PARKED.put(t, c);
        return t;
    }

    /** Takes the completion parked under {@code token}, or null when it was taken or killed. */
    public static Tasks.Completion take(long token) {
        return PARKED.remove(token);
    }

    /** Whether a task is parked under {@code token}. */
    public static boolean findParked(long token) {
        return PARKED.containsKey(token);
    }

    /** Completes the task parked under {@code token} with {@code task}; false if nothing is parked there. */
    public static boolean resume(long token, Task task) {
        Tasks.Completion c = take(token);
        if (c == null) {
            return false;
        }
        c.complete(task);
        return true;
    }

    /** {@code resumeOk}. */
    static boolean resumeOk(long token) {
        return resume(token, Task.succeed(eco.runtime.Empty.INSTANCE));
    }

    /** {@code resumeFail}: fails with the FErr {@code ( code, message )}. */
    static boolean resumeFail(long token, String code, String message) {
        return resume(token, Errno.failFErr(code, message));
    }

    // --- Tables ----------------------------------------------------------------------------------------

    /** Installs the dispatchers of CONNECTED, ACCEPTED, OP_DONE and LISTENER_CLOSED ({@code ensureSocketTables}). */
    public static void ensure() {
        SocketEvents.ensure();
        if (installed) {
            return;
        }
        installed = true;
        SocketEvents.setDispatch(SocketEvent.Kind.CONNECTED, SocketTables::onConnected);
        SocketEvents.setDispatch(SocketEvent.Kind.ACCEPTED, SocketTables::onAccepted);
        SocketEvents.setDispatch(SocketEvent.Kind.OP_DONE, SocketTables::onOpDone);
        SocketEvents.setDispatch(SocketEvent.Kind.LISTENER_CLOSED, SocketTables::onListenerClosed);
    }

    /** The entry of listener {@code id}, or null. */
    public static ListenerEntry findListener(long id) {
        return LISTENERS.get(id);
    }

    /** The entry of connection {@code id}, or null. */
    public static ConnEntry findConn(long id) {
        return CONNS.get(id);
    }

    /** Records a new listener and returns its id. */
    public static long addListener(ListenerHandler h, SocketEvent.Endpoint bound) {
        long id = nextListenerId++;
        ListenerEntry e = new ListenerEntry();
        e.handler = h;
        e.bound = bound;
        LISTENERS.put(id, e);
        return id;
    }

    /** The id the next listener gets (the handler needs it before it is recorded). */
    public static long peekListenerId() {
        return nextListenerId;
    }

    /** Records a pending connect under its task's token. */
    public static void addPendingConnect(long token, Conn c) {
        PENDING_CONNECTS.put(token, c);
    }

    /** Forgets a pending connect. */
    public static void removePendingConnect(long token) {
        PENDING_CONNECTS.remove(token);
    }

    private static void abortConn(Conn c) {
        if (c != null) {
            NetReactor.instance().submit(() -> c.abort(false));
        }
    }

    /** Gives the connection of {@code ev} an id, an entry and its two streams ({@code materializeConnection}). */
    public static long materialize(SocketEvent ev) {
        long connId = nextConnId++;
        ConnEntry ce = new ConnEntry();
        ce.conn = ev.conn;
        ce.cred = ev.cred;
        ce.tls = ev.tls;
        ce.isUnix = ev.isUnix;
        ce.local = ev.local;
        ce.remote = ev.remote;
        CONNS.put(connId, ce);
        long[] ids = ConnFaces.create(ev.conn, connId);
        ConnEntry e = CONNS.get(connId);
        if (e != null) {
            e.readableId = ids[0];
            e.writableId = ids[1];
        }
        return connId;
    }

    /** The EpT {@code ( kind, text, port )} of {@code ep}. */
    public static Object buildEndpoint(SocketEvent.Endpoint ep) {
        return Rt.tuple3((long) ep.kind(), Rt.fromJavaString(ep.text()), ep.port());
    }

    /** The ConnT {@code ( connId, ( readableId, writableId ), ( local, remote ) )}. */
    public static Object buildConnT(long connId, SocketEvent ev) {
        long rid = 0;
        long wid = 0;
        ConnEntry e = CONNS.get(connId);
        if (e != null) {
            rid = e.readableId;
            wid = e.writableId;
        }
        return Rt.tuple3(connId, Rt.tuple2(rid, wid),
                Rt.tuple2(buildEndpoint(ev.local), buildEndpoint(ev.remote)));
    }

    /** The ListenT {@code ( listenerId, endpoint )}. */
    public static Object buildListenT(long listenerId, SocketEvent.Endpoint bound) {
        return Rt.tuple2(listenerId, buildEndpoint(bound));
    }

    /** One stream face of {@code connId} was destroyed; the entry goes with the second. */
    public static void faceGone(long connId) {
        ConnEntry e = CONNS.get(connId);
        if (e == null) {
            return;
        }
        if (--e.facesAlive <= 0) {
            CONNS.remove(connId);
        }
    }

    // --- Delivery --------------------------------------------------------------------------------------

    private static void serveHeld(long id) {
        for (;;) {
            ListenerEntry e = findListener(id);
            if (e == null || e.closing || e.held.isEmpty()) {
                return;
            }
            if (!e.parkedAccepts.isEmpty()) {
                long token = e.parkedAccepts.pollFirst();
                Tasks.Completion c = take(token);
                if (c == null) {
                    continue;
                }
                SocketEvent ev = e.held.pollFirst();
                long connId = materialize(ev);
                c.complete(Task.succeed(buildConnT(connId, ev)));
                EventLoop.drain();
                continue;
            }
            if (!SocketManager.hasSubscribers(id)) {
                return;
            }
            SocketEvent ev = e.held.pollFirst();
            long connId = materialize(ev);
            SocketManager.deliver(id, buildConnT(connId, ev));
        }
    }

    private static void serveAllHeld() {
        List<Long> ids = new ArrayList<>();
        for (Map.Entry<Long, ListenerEntry> kv : new TreeMap<>(LISTENERS).entrySet()) {
            if (!kv.getValue().held.isEmpty()) {
                ids.add(kv.getKey());
            }
        }
        for (long id : ids) {
            serveHeld(id);
        }
    }

    private static final Runnable SERVE_ALL_HELD = SocketTables::serveAllHeld;

    private static boolean onConnected(SocketEvent ev) {
        PENDING_CONNECTS.remove(ev.token);
        Tasks.Completion c = take(ev.token);
        if (c == null) {
            if (!ev.failed) {
                abortConn(ev.conn);
            }
            return false;
        }
        if (ev.failed) {
            c.complete(Errno.failFErr(ev.code, ev.message));
        } else {
            long connId = materialize(ev);
            c.complete(Task.succeed(buildConnT(connId, ev)));
        }
        return true;
    }

    private static boolean onAccepted(SocketEvent ev) {
        ListenerEntry e = findListener(ev.ownerId);
        if (e == null || e.closing) {
            abortConn(ev.conn);
            return false;
        }
        e.held.add(ev);
        serveHeld(ev.ownerId);
        return false;
    }

    private static boolean onOpDone(SocketEvent ev) {
        if (ev.failed) {
            return resumeFail(ev.token, ev.code, ev.message);
        }
        return resumeOk(ev.token);
    }

    private static boolean onListenerClosed(SocketEvent ev) {
        ListenerEntry entry = LISTENERS.remove(ev.ownerId);
        if (entry == null) {
            return false;
        }
        if (entry.subHold != null) {
            entry.subHold.release();
        }
        for (SocketEvent h : entry.held) {
            abortConn(h.conn);
        }
        boolean resumed = false;
        for (long token : entry.parkedAccepts) {
            resumed |= resumeFail(token, "ECANCELED", "accept ECANCELED");
        }
        for (long token : entry.closeTokens) {
            resumed |= resumeOk(token);
        }
        return resumed;
    }

    // --- Kernel operations -----------------------------------------------------------------------------

    /**
     * {@code socketAcceptBody}: the oldest held connection at once, else parks the task on the listener and gives it
     * one more credit. ECANCELED for an unknown or closing listener.
     */
    public static Runnable accept(long id, Tasks.Completion done) {
        ListenerEntry e = findListener(id);
        if (e == null || e.closing) {
            done.complete(Errno.failFErr("ECANCELED", "accept ECANCELED"));
            return null;
        }
        if (!e.held.isEmpty()) {
            SocketEvent ev = e.held.pollFirst();
            long connId = materialize(ev);
            done.complete(Task.succeed(buildConnT(connId, ev)));
            return null;
        }
        long token = park(done);
        e.parkedAccepts.add(token);
        ListenerHandler h = e.handler;
        if (h != null) {
            NetReactor.instance().submit(() -> h.addCredit(1));
        }
        return () -> {
            take(token);
            cancelParkedAccept(token);
        };
    }

    private static boolean cancelParkedAccept(long token) {
        for (ListenerEntry e : LISTENERS.values()) {
            if (!e.parkedAccepts.remove(token)) {
                continue;
            }
            if (e.handler != null && !e.closing) {
                ListenerHandler h = e.handler;
                NetReactor.instance().submit(() -> h.addCredit(-1));
            }
            return true;
        }
        return false;
    }

    /** {@code socketCloseListenerBody}. */
    public static Runnable closeListener(long id, Tasks.Completion done) {
        ListenerEntry e = findListener(id);
        if (e == null) {
            done.complete(Task.succeed(eco.runtime.Empty.INSTANCE));
            return null;
        }
        long token = park(done);
        e.closeTokens.add(token);
        if (e.closing) {
            return null;
        }
        e.closing = true;
        List<Long> parked = new ArrayList<>(e.parkedAccepts);
        e.parkedAccepts.clear();
        List<SocketEvent> held = new ArrayList<>(e.held);
        e.held.clear();
        for (SocketEvent ev : held) {
            abortConn(ev.conn);
        }
        ListenerHandler h = e.handler;
        if (h != null) {
            NetReactor.instance().submit(h::close);
        }
        for (long t : parked) {
            resumeFail(t, "ECANCELED", "accept ECANCELED");
        }
        return null;
    }

    /** Aborts connection {@code connId} on the reactor ({@code abortConnection}); an unknown id is ignored. */
    public static void abortConnection(long connId, boolean reset) {
        ConnEntry e = findConn(connId);
        if (e == null || e.conn == null) {
            return;
        }
        Conn c = e.conn;
        NetReactor.instance().submit(() -> c.abort(reset));
    }

    /** Kills the pending connect of {@code token} ({@code cancelPendingConnect}). */
    public static boolean cancelPendingConnect(long token) {
        Conn c = PENDING_CONNECTS.remove(token);
        if (c == null) {
            return false;
        }
        return c.cancelConnect();
    }

    /**
     * Brings every listener in line with the Socket manager's subscriptions ({@code socketTablesSyncSubscriptions}).
     */
    public static void syncSubscriptions() {
        boolean heldWaiting = false;
        for (Iterator<Map.Entry<Long, ListenerEntry>> it = LISTENERS.entrySet().iterator(); it.hasNext();) {
            Map.Entry<Long, ListenerEntry> kv = it.next();
            ListenerEntry e = kv.getValue();
            boolean on = SocketManager.hasSubscribers(kv.getKey());
            boolean wantHold = !e.closing && e.handler != null && on;
            if (wantHold && e.subHold == null) {
                e.subHold = EventLoop.acquireHold(EventLoop.HoldKind.SUBSCRIPTION, "Socket.onConnection");
            }
            if (!wantHold && e.subHold != null) {
                e.subHold.release();
                e.subHold = null;
            }
            if (e.closing || e.handler == null) {
                continue;
            }
            if (on != e.subscribed) {
                e.subscribed = on;
                ListenerHandler h = e.handler;
                NetReactor.instance().submit(() -> h.setUnlimited(on));
            }
            if (on && !e.held.isEmpty()) {
                heldWaiting = true;
            }
        }
        if (heldWaiting) {
            SocketEvents.requestWork(SERVE_ALL_HELD);
        }
    }
}
