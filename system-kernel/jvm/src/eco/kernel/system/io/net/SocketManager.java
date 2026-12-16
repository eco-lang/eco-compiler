package eco.kernel.system.io.net;

import eco.runtime.platform.KSlot;
import eco.runtime.platform.EventLoop;
import eco.runtime.platform.Manager;
import eco.runtime.platform.Router;
import eco.runtime.platform.Task;
import eco.runtime.Closure;
import eco.runtime.Custom;
import eco.runtime.LongMap;
import eco.runtime.Shapes;
import java.util.ArrayList;
import java.util.List;

/**
 * The effect managers "Socket" ({@code OnConnection listenerId tagger}) and "Socket.Udp"
 * ({@code OnMessage socketId tagger}): ports of SocketManager.cpp and UdpManager.cpp. Both have one subscription
 * constructor, {@code Custom(0, [Int id, tagger])}, and no commands. {@code onEffects} records the taggers by id, in
 * subscription order, and brings the tables in line ({@link SocketTables#syncSubscriptions} /
 * {@link UdpTables#syncSubscriptions}); it calls no Elm code. Delivery calls each tagger of an id, in order, on the
 * same value, sending each message to the application and draining the run queue after each, from a snapshot of the
 * taggers (draining may run {@code onEffects} again). Eco thread only.
 */
public final class SocketManager implements Manager {
    private final boolean udp;
    private Router router;
    private LongMap<List<Object>> taggers = new LongMap<>();

    private static SocketManager stream;
    private static SocketManager datagram;

    private SocketManager(boolean udp) {
        this.udp = udp;
    }

    /** A new "Socket" manager, which becomes the one the tables consult. */
    public static Manager newStreamManager() {
        stream = new SocketManager(false);
        return stream;
    }

    /** A new "Socket.Udp" manager, which becomes the one the UDP tables consult. */
    public static Manager newUdpManager() {
        datagram = new SocketManager(true);
        return datagram;
    }

    @Override
    public Task init() {
        return Task.succeed(eco.runtime.Empty.INSTANCE);
    }

    @Override
    public Task onEffects(Router router, List<Object> cmds, List<Object> subs, Object state) {
        LongMap<List<Object>> wanted = new LongMap<>();
        for (Object s : subs) {
            if (!(s instanceof Custom c) || c.tag() != 0) {
                continue;
            }
            long id = c.getLong(0);
            List<Object> ts = wanted.get(id);
            if (ts == null) {
                ts = new ArrayList<>();
                wanted.put(id, ts);
            }
            ts.add(c.get(1));
        }
        this.router = router;
        this.taggers = wanted;
        if (udp) {
            UdpTables.ensure();
            UdpTables.syncSubscriptions();
        } else {
            SocketTables.ensure();
            SocketTables.syncSubscriptions();
        }
        return Task.succeed(eco.runtime.Empty.INSTANCE);
    }

    @Override
    public boolean hasSubMap() {
        return true;
    }

    @Override
    public Object subMap(Object f, Object sub) {
        if (!(sub instanceof Custom c) || c.tag() != 0) {
            return sub;
        }
        Object old = c.get(1);
        return Shapes.customJO(0, c.getLong(0), KSlot.compose(f, old));
    }

    private boolean has(long id) {
        if (router == null) {
            return false;
        }
        List<Object> t = taggers.get(id);
        return t != null && !t.isEmpty();
    }

    private void send(long id, Object value) {
        if (!has(id)) {
            return;
        }
        List<Object> snapshot = new ArrayList<>(taggers.get(id));
        Router r = router;
        for (Object tagger : snapshot) {
            r.sendToApp(new KSlot().set(value).mapBy(tagger));
            EventLoop.drain();
        }
    }

    /** Whether an {@code onConnection} subscription names listener {@code id}. */
    public static boolean hasSubscribers(long id) {
        return stream != null && stream.has(id);
    }

    /** Sends {@code connT} through every {@code onConnection} tagger of listener {@code id}. */
    public static void deliver(long id, Object connT) {
        if (stream != null) {
            stream.send(id, connT);
        }
    }

    /** Whether an {@code onMessage} subscription names UDP socket {@code id}. */
    public static boolean udpHasSubscribers(long id) {
        return datagram != null && datagram.has(id);
    }

    /** Sends {@code dgramT} through every {@code onMessage} tagger of UDP socket {@code id}. */
    public static void udpDeliver(long id, Object dgramT) {
        if (datagram != null) {
            datagram.send(id, dgramT);
        }
    }
}
