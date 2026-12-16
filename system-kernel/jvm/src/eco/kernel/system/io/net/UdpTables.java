package eco.kernel.system.io.net;

import eco.kernel.elm.bytes.ElmBytes;
import eco.kernel.system.io.Errno;
import eco.runtime.platform.EventLoop;
import eco.runtime.platform.Task;
import eco.runtime.platform.Tasks;
import eco.runtime.LongDeque;
import eco.runtime.LongMap;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import java.util.ArrayDeque;
import java.util.Arrays;

/**
 * The eco thread's table of open UDP sockets and the tasks waiting on them (Udp.cpp:390-700; contract Udp.hpp:1-45).
 * A datagram that arrives is appended to its socket's held FIFO (at most {@link #MAX_HELD} kept, the oldest
 * dropped), which is served from the front: the oldest parked receive, else every {@code onMessage} tagger, else it
 * stays held. A bound socket holds nothing; a parked receive holds through its completion, and a socket named by a
 * subscription takes a SUBSCRIPTION hold. Eco thread only.
 */
public final class UdpTables {
    private UdpTables() {}

    /** The most datagrams a socket's held FIFO keeps ({@code kMaxHeldDatagrams}). */
    public static final int MAX_HELD = 64;

    /** One open UDP socket ({@code UdpEntry}). */
    static final class UdpEntry {
        UdpHandler handler;
        SocketEvent.Endpoint bound;
        final LongDeque parkedReceives = new LongDeque();
        final ArrayDeque<SocketEvent> held = new ArrayDeque<>();
        EventLoop.Hold subHold;
        boolean subscribed;
        boolean closed;
    }

    /** By id; ids are fresh and increasing, so insertion order is ascending id order. */
    private static final LongMap<UdpEntry> SOCKETS = new LongMap<>();
    private static long nextId = 1;
    private static boolean installed;

    /** Installs the DATAGRAM and UDP_CLOSED dispatchers ({@code ensureUdpTables}). */
    public static void ensure() {
        SocketTables.ensure();
        if (installed) {
            return;
        }
        installed = true;
        SocketEvents.setDispatch(SocketEvent.Kind.DATAGRAM, UdpTables::onDatagram);
        SocketEvents.setDispatch(SocketEvent.Kind.UDP_CLOSED, UdpTables::onUdpClosed);
    }

    static UdpEntry find(long id) {
        return SOCKETS.get(id);
    }

    /** Records a bound socket and starts its handler; returns the UdpT {@code ( id, ( address, port ) )}. */
    static Object add(java.nio.channels.DatagramChannel ch, boolean isV6, SocketEvent.Endpoint bound) {
        long id = nextId++;
        UdpHandler h = new UdpHandler(ch, id, isV6);
        UdpEntry e = new UdpEntry();
        e.handler = h;
        e.bound = bound;
        SOCKETS.put(id, e);
        NetReactor.instance().submit(h::start);
        return Shapes.tuple2JO(id, Shapes.tuple2OJ(Rt.fromJavaString(bound.text()), bound.port()));
    }

    /** The DgramT {@code ( data, ( fromAddress, fromPort ) )}. */
    static Object buildDgramT(SocketEvent ev) {
        return Rt.tuple2(ElmBytes.wrap(ev.data), Shapes.tuple2OJ(Rt.fromJavaString(ev.remote.text()), ev.remote.port()));
    }

    private static void serveHeld(long id) {
        for (;;) {
            UdpEntry e = find(id);
            if (e == null || e.closed || e.held.isEmpty()) {
                return;
            }
            if (!e.parkedReceives.isEmpty()) {
                long token = e.parkedReceives.pollFirst();
                Tasks.Completion c = SocketTables.take(token);
                if (c == null) {
                    continue;
                }
                SocketEvent ev = e.held.pollFirst();
                c.complete(Task.succeed(buildDgramT(ev)));
                EventLoop.drain();
                continue;
            }
            if (!SocketManager.udpHasSubscribers(id)) {
                return;
            }
            SocketEvent ev = e.held.pollFirst();
            SocketManager.udpDeliver(id, buildDgramT(ev));
        }
    }

    private static void serveAllHeld() {
        long[] ids = SOCKETS.keys();
        Arrays.sort(ids);
        int n = 0;
        for (long id : ids) {
            if (!SOCKETS.get(id).held.isEmpty()) {
                ids[n++] = id;
            }
        }
        for (int i = 0; i < n; i++) {
            serveHeld(ids[i]);
        }
    }

    private static final Runnable SERVE_ALL_HELD = UdpTables::serveAllHeld;

    private static boolean onDatagram(SocketEvent ev) {
        UdpEntry e = find(ev.ownerId);
        if (e == null || e.closed) {
            return false;
        }
        e.held.add(ev);
        while (e.held.size() > MAX_HELD) {
            e.held.pollFirst();
        }
        serveHeld(ev.ownerId);
        return false;
    }

    private static boolean onUdpClosed(SocketEvent ev) {
        UdpEntry entry = SOCKETS.remove(ev.ownerId);
        if (entry == null) {
            return false;
        }
        if (entry.subHold != null) {
            entry.subHold.release();
        }
        boolean resumed = false;
        for (long token : entry.parkedReceives.toArray()) {
            resumed |= SocketTables.resumeFail(token, "ECANCELED", "receive ECANCELED");
        }
        return resumed;
    }

    /** {@code udpReceiveBody}: the oldest held datagram at once, else parks the task with one more credit. */
    static Runnable receive(long id, Tasks.Completion done) {
        UdpEntry e = find(id);
        if (e == null || e.closed) {
            done.complete(Errno.failFErr("ECANCELED", "receive ECANCELED"));
            return null;
        }
        if (!e.held.isEmpty()) {
            done.complete(Task.succeed(buildDgramT(e.held.pollFirst())));
            return null;
        }
        long token = SocketTables.park(done);
        e.parkedReceives.add(token);
        UdpHandler h = e.handler;
        if (h != null) {
            NetReactor.instance().submit(() -> h.addCredit(1));
        }
        return () -> {
            SocketTables.take(token);
            cancelParkedReceive(token);
        };
    }

    private static boolean cancelParkedReceive(long token) {
        for (UdpEntry e : SOCKETS.values()) {
            if (!e.parkedReceives.remove(token)) {
                continue;
            }
            if (e.handler != null && !e.closed) {
                UdpHandler h = e.handler;
                NetReactor.instance().submit(() -> h.addCredit(-1));
            }
            return true;
        }
        return false;
    }

    /** {@code udpCloseBody}: fails the parked receives, drops the held datagrams, closes on the reactor. */
    static void close(long id) {
        UdpEntry e = find(id);
        if (e == null || e.closed) {
            return;
        }
        e.closed = true;
        long[] parked = e.parkedReceives.toArray();
        e.parkedReceives.clear();
        e.held.clear();
        UdpHandler h = e.handler;
        if (h != null) {
            NetReactor.instance().submit(h::close);
        }
        for (long t : parked) {
            SocketTables.resumeFail(t, "ECANCELED", "receive ECANCELED");
        }
    }

    /** Brings every socket in line with the {@code onMessage} subscriptions ({@code udpTablesSyncSubscriptions}). */
    public static void syncSubscriptions() {
        boolean heldWaiting = false;
        // Insertion order (ascending id), the order the HashMap it was walked small ids in; each step touches
        // its own socket only.
        for (long id : SOCKETS.keys()) {
            UdpEntry e = SOCKETS.get(id);
            boolean on = SocketManager.udpHasSubscribers(id);
            boolean wantHold = !e.closed && e.handler != null && on;
            if (wantHold && e.subHold == null) {
                e.subHold = EventLoop.acquireHold(EventLoop.HoldKind.SUBSCRIPTION, "Udp.onMessage");
            }
            if (!wantHold && e.subHold != null) {
                e.subHold.release();
                e.subHold = null;
            }
            if (e.closed || e.handler == null) {
                continue;
            }
            if (on != e.subscribed) {
                e.subscribed = on;
                UdpHandler h = e.handler;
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
