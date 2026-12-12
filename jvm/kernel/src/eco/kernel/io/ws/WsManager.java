package eco.kernel.io.ws;

import eco.kernel.io.stream.ChannelResult;
import eco.kernel.io.stream.Streams;
import eco.kernel.platform.EventLoop;
import eco.kernel.platform.Manager;
import eco.kernel.platform.Router;
import eco.kernel.platform.Task;
import eco.runtime.Closure;
import eco.runtime.Custom;
import eco.runtime.Empty;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import java.util.ArrayList;
import java.util.List;
import java.util.TreeMap;
import java.util.TreeSet;

/**
 * The "WebSocket" effect manager (system-kernel-cpp/src/eco-system/WebSocket/WsManager.{hpp,cpp}):
 * {@code OnMessage Int tagger | OnClose Int tagger}. While an {@code OnMessage} subscription names a WebSocket a
 * subscription reader is attached to its readable; a close is delivered after every message read before it, at
 * most once, and held for a later subscriber. One SUBSCRIPTION hold per WebSocket while a subscription waits for
 * something. Eco thread only.
 */
public final class WsManager implements Manager {
    static final int CTOR_ON_MESSAGE = 0;
    static final int CTOR_ON_CLOSE = 1;

    private static final class Subs {
        final List<Object> messages = new ArrayList<>();
        final List<Object> closes = new ArrayList<>();
    }

    private static final class Aux {
        boolean attached;
        long readableId;
        EventLoop.Hold hold;
        boolean ended;
    }

    private static Router router;
    private static TreeMap<Long, Subs> subs = new TreeMap<>();
    private static final TreeMap<Long, Aux> aux = new TreeMap<>();

    /** Self-tests. */
    public static void resetForTest() {
        router = null;
        subs = new TreeMap<>();
        aux.clear();
    }

    private static Subs subsOf(long wsId) {
        return subs.get(wsId);
    }

    /** {@code deliver}: each tagger of the kind, in order, then the scheduler. */
    private static void deliver(long wsId, boolean closes, Object arg) {
        Subs s = subsOf(wsId);
        if (s == null || router == null) {
            return;
        }
        List<Object> taggers = new ArrayList<>(closes ? s.closes : s.messages);
        Router r = router;
        for (Object t : taggers) {
            r.sendToApp(Closure.apply1(t, arg));
            EventLoop.drain();
        }
    }

    private static boolean closeWaitsForReader(long wsId) {
        Aux a = aux.get(wsId);
        return a != null && a.attached && !a.ended;
    }

    private static void readerFn(long wsId, ChannelResult r) {
        if (r.eof || r.err != 0) {
            aux.computeIfAbsent(wsId, k -> new Aux()).ended = true;
            WsTables.Entry e = WsTables.findWs(wsId);
            Subs s = subsOf(wsId);
            if (e != null && e.closed && !e.closeDelivered && s != null && !s.closes.isEmpty()) {
                deliverClose(wsId);
            }
            reconcile(wsId);
            return;
        }
        Object str;
        Object bytes;
        if (r.text) {
            str = WsTables.string(r.bytes);
            bytes = eco.kernel.elm.bytes.ElmBytes.wrap(new byte[0]);
        } else {
            str = Empty.INSTANCE;
            bytes = eco.kernel.elm.bytes.ElmBytes.wrap(r.bytes);
        }
        deliver(wsId, false, Rt.tuple3(Long.valueOf(r.tag), str, bytes));
    }

    private static boolean hasCloseTaggers(long wsId) {
        Subs s = subsOf(wsId);
        return s != null && !s.closes.isEmpty() && router != null;
    }

    private static void deliverCloseInfo(long wsId, WsTables.CloseInfo info) {
        deliver(wsId, true, WsTables.closeInfoTuple(info));
    }

    private static void deliverClose(long wsId) {
        WsTables.Entry e = WsTables.findWs(wsId);
        if (e == null || !e.closed || e.closeDelivered || !hasCloseTaggers(wsId)) {
            return;
        }
        e.closeDelivered = true;
        deliverCloseInfo(wsId, e.info);
    }

    private static void deliverRecentClose(long wsId) {
        if (WsTables.findWs(wsId) != null) {
            return;
        }
        WsTables.RecentClose r = WsTables.recentClose(wsId);
        if (r == null || r.delivered || !hasCloseTaggers(wsId)) {
            return;
        }
        r.delivered = true;
        deliverCloseInfo(wsId, r.info);
    }

    private static boolean recentCloseHeld(long wsId) {
        if (WsTables.findWs(wsId) != null) {
            return false;
        }
        WsTables.RecentClose r = WsTables.recentClose(wsId);
        return r != null && !r.delivered;
    }

    /** {@code reconcile}. */
    private static boolean reconcile(long wsId) {
        Subs s = subsOf(wsId);
        boolean hasMsg = s != null && !s.messages.isEmpty();
        boolean hasClose = s != null && !s.closes.isEmpty();
        Aux a = aux.computeIfAbsent(wsId, k -> new Aux());
        WsTables.Entry e = WsTables.findWs(wsId);
        if (hasMsg && !a.attached && e != null && e.readableId != 0) {
            a.attached = Streams.attachReader(e.readableId, (pairId, r) -> readerFn(wsId, r));
            if (a.attached) {
                a.readableId = e.readableId;
                a.ended = false;
            }
        } else if (!hasMsg && a.attached) {
            Streams.detachReader(a.readableId);
            a.attached = false;
        }
        boolean waiting = a.attached && !a.ended;
        boolean recentHeld = hasClose && e == null && recentCloseHeld(wsId);
        boolean want = (hasMsg && e != null && (!e.closed || waiting))
                || (hasClose && e != null && !(e.closed && e.closeDelivered)) || recentHeld;
        if (want && a.hold == null) {
            a.hold = EventLoop.acquireHold(EventLoop.HoldKind.SUBSCRIPTION, "WebSocket.subscription");
        } else if (!want && a.hold != null) {
            a.hold.release();
            a.hold = null;
        }
        boolean held = (hasClose && e != null && e.closed && !e.closeDelivered && !waiting) || recentHeld;
        if (!hasMsg && !hasClose && !a.attached && a.hold == null) {
            aux.remove(wsId);
            WsTables.retire(wsId);
        }
        return held;
    }

    private static void deliverHeldCloses() {
        List<Long> ids = new ArrayList<>();
        for (var kv : subs.entrySet()) {
            if (!kv.getValue().closes.isEmpty()) {
                ids.add(kv.getKey());
            }
        }
        for (long id : ids) {
            WsTables.Entry e = WsTables.findWs(id);
            if (e == null) {
                deliverRecentClose(id);
            } else if (e.closed && !e.closeDelivered && !closeWaitsForReader(id)) {
                deliverClose(id);
            }
            reconcile(id);
        }
    }

    private static final Runnable DELIVER_HELD = WsManager::deliverHeldCloses;

    @Override
    public Task onEffects(Router r, List<Object> cmds, List<Object> subList, Object state) {
        TreeMap<Long, Subs> wanted = new TreeMap<>();
        for (Object o : subList) {
            Custom sub = (Custom) o;
            if (sub.tag() != CTOR_ON_MESSAGE && sub.tag() != CTOR_ON_CLOSE) {
                continue;
            }
            Subs s = wanted.computeIfAbsent(sub.getLong(0), k -> new Subs());
            (sub.tag() == CTOR_ON_MESSAGE ? s.messages : s.closes).add(sub.get(1));
        }
        TreeSet<Long> ids = new TreeSet<>(subs.keySet());
        router = r;
        subs = wanted;
        ids.addAll(subs.keySet());
        WsTables.ensure();
        ids.addAll(aux.keySet());
        boolean held = false;
        for (long id : ids) {
            held = reconcile(id) || held;
        }
        if (held) {
            WsEvents.requestWork(DELIVER_HELD);
        }
        return Task.succeed(Empty.INSTANCE);
    }

    @Override
    public boolean hasSubMap() {
        return true;
    }

    @Override
    public Object subMap(Object f, Object sub) {
        Custom s = (Custom) sub;
        if (s.tag() != CTOR_ON_MESSAGE && s.tag() != CTOR_ON_CLOSE) {
            return sub;
        }
        Object old = s.get(1);
        return Shapes.custom(s.tag(), s.get(0), Closure.ofFn1(v -> Closure.apply1(f, Closure.apply1(old, v))));
    }

    /** {@code wsManagerOnClosed}. */
    static void onClosed(long wsId) {
        Subs s = subsOf(wsId);
        if (s != null && !s.closes.isEmpty() && !closeWaitsForReader(wsId)) {
            deliverClose(wsId);
        }
        reconcile(wsId);
    }

    /** {@code wsManagerHasSubscribers}. */
    static boolean hasSubscribers(long wsId) {
        Subs s = subsOf(wsId);
        return s != null && (!s.messages.isEmpty() || !s.closes.isEmpty());
    }
}
