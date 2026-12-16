package eco.kernel.system.io.ws;

import eco.runtime.platform.KSlot;
import eco.kernel.system.io.stream.ChannelResult;
import eco.kernel.system.io.stream.Streams;
import eco.runtime.platform.EventLoop;
import eco.runtime.platform.Manager;
import eco.runtime.platform.Router;
import eco.runtime.platform.Task;
import eco.runtime.Closure;
import eco.runtime.Custom;
import eco.runtime.Empty;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import eco.runtime.LongMap;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;

/**
 * The "WebSocket" effect manager (system-kernel/src/eco-system/WebSocket/WsManager.{hpp,cpp}):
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
    /** Subscriptions and per-socket state by WebSocket id; walked in ascending id order (sorted keys). */
    private static LongMap<Subs> subs = new LongMap<>();
    private static final LongMap<Aux> aux = new LongMap<>();

    /** Self-tests. */
    public static void resetForTest() {
        router = null;
        subs = new LongMap<>();
        aux.clear();
    }

    private static Aux auxOf(long wsId) {
        Aux a = aux.get(wsId);
        if (a == null) {
            a = new Aux();
            aux.put(wsId, a);
        }
        return a;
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
            r.sendToApp(new KSlot().set(arg).mapBy(t));
            EventLoop.drain();
        }
    }

    private static boolean closeWaitsForReader(long wsId) {
        Aux a = aux.get(wsId);
        return a != null && a.attached && !a.ended;
    }

    private static void readerFn(long wsId, ChannelResult r) {
        if (r.eof || r.err != 0) {
            auxOf(wsId).ended = true;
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
        deliver(wsId, false, Shapes.tuple3JOO(r.tag, str, bytes));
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
        Aux a = auxOf(wsId);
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
        long[] ids = subs.keys();
        Arrays.sort(ids);
        int n = 0;
        for (long id : ids) {
            if (!subs.get(id).closes.isEmpty()) {
                ids[n++] = id;
            }
        }
        for (int i = 0; i < n; i++) {
            long id = ids[i];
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
        LongMap<Subs> wanted = new LongMap<>();
        for (Object o : subList) {
            Custom sub = (Custom) o;
            if (sub.tag() != CTOR_ON_MESSAGE && sub.tag() != CTOR_ON_CLOSE) {
                continue;
            }
            long id = sub.getLong(0);
            Subs s = wanted.get(id);
            if (s == null) {
                s = new Subs();
                wanted.put(id, s);
            }
            (sub.tag() == CTOR_ON_MESSAGE ? s.messages : s.closes).add(sub.get(1));
        }
        long[] oldIds = subs.keys();
        router = r;
        subs = wanted;
        WsTables.ensure();
        // The union of the old and new subscribed ids and the ids with state, ascending and distinct (the
        // TreeSet it was).
        long[] ids = concat(oldIds, subs.keys(), aux.keys());
        boolean held = false;
        long prev = 0;
        for (int i = 0; i < ids.length; i++) {
            long id = ids[i];
            if (i > 0 && id == prev) {
                continue;
            }
            prev = id;
            held = reconcile(id) || held;
        }
        if (held) {
            WsEvents.requestWork(DELIVER_HELD);
        }
        return Task.succeed(Empty.INSTANCE);
    }

    private static long[] concat(long[] a, long[] b, long[] c) {
        long[] out = new long[a.length + b.length + c.length];
        System.arraycopy(a, 0, out, 0, a.length);
        System.arraycopy(b, 0, out, a.length, b.length);
        System.arraycopy(c, 0, out, a.length + b.length, c.length);
        Arrays.sort(out);
        return out;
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
        return Shapes.customJO(s.tag(), s.getLong(0), KSlot.compose(f, old));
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
