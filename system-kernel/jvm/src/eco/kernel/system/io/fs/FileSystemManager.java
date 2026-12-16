package eco.kernel.system.io.fs;

import eco.runtime.platform.KSlot;
import eco.runtime.platform.EventLoop;
import eco.runtime.platform.Manager;
import eco.runtime.platform.Router;
import eco.runtime.platform.Task;
import eco.runtime.Closure;
import eco.runtime.Custom;
import eco.runtime.Empty;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.Iterator;
import java.util.List;
import java.util.Map;
import java.util.TreeMap;

/**
 * The {@code FileSystem} effect manager: a port of
 * system-kernel/src/eco-system/FileSystem/FileSystemManager.cpp. Its one subscription is
 * {@code Watch path recursive tagger} (constructor 0, fields path, recursive, tagger;
 * FileSystemManager.hpp:39-46). Subscriptions with the same path and flag share one
 * {@link WatchService} watch; each event goes to every tagger of that key as {@code ( kind, Maybe
 * relativePath )}, each message delivered to the program and the run queue drained after it. While a
 * watch is active it holds a SUBSCRIPTION hold; a path that cannot be watched holds nothing and reports
 * nothing. No commands. Eco thread only.
 */
public final class FileSystemManager implements Manager {
    /** The home string the compiler gives {@code FileSystem}'s subscriptions. */
    public static final String HOME = "FileSystem";

    private record Key(String path, boolean recursive) {}

    private static final Comparator<Key> KEY_ORDER =
            Comparator.comparing(Key::path).thenComparing(Key::recursive);

    private static final class WatchEntry {
        long watchId;
        EventLoop.Hold hold;
        List<Object> taggers = new ArrayList<>();
    }

    private Router router;
    private final Map<Key, WatchEntry> watches = new TreeMap<>(KEY_ORDER);
    private boolean sourceRegistered;

    @Override
    public Task init() {
        return Task.succeed(Empty.INSTANCE);
    }

    private static void stopWatch(WatchEntry e) {
        if (e.watchId != 0) {
            WatchService.remove(e.watchId);
        }
        if (e.hold != null) {
            e.hold.release();
        }
        e.watchId = 0;
        e.hold = null;
    }

    /** {@code onEffectsEval} (FileSystemManager.cpp:174-216). */
    @Override
    public Task onEffects(Router r, List<Object> cmds, List<Object> subs, Object state) {
        Map<Key, List<Object>> wanted = new TreeMap<>(KEY_ORDER);
        for (Object s : subs) {
            if (!(s instanceof Custom c) || c.tag() != 0) {
                continue;
            }
            Key k = new Key(Rt.str(c.get(0)), c.get(1) == Boolean.TRUE);
            wanted.computeIfAbsent(k, x -> new ArrayList<>()).add(c.get(2));
        }
        router = r;
        for (Iterator<Map.Entry<Key, WatchEntry>> it = watches.entrySet().iterator(); it.hasNext();) {
            Map.Entry<Key, WatchEntry> e = it.next();
            if (!wanted.containsKey(e.getKey())) {
                stopWatch(e.getValue());
                it.remove();
            }
        }
        for (Map.Entry<Key, List<Object>> w : wanted.entrySet()) {
            WatchEntry e = watches.get(w.getKey());
            if (e == null) {
                e = new WatchEntry();
                e.watchId = WatchService.add(w.getKey().path(), w.getKey().recursive());
                if (e.watchId != 0) {
                    if (!sourceRegistered) {
                        sourceRegistered = true;
                        EventLoop.registerAsyncSource(this::watchDrain, WatchService::hasEvents);
                    }
                    e.hold = EventLoop.acquireHold(EventLoop.HoldKind.SUBSCRIPTION, "FileSystem.watch");
                }
                watches.put(w.getKey(), e);
            }
            e.taggers = w.getValue();
        }
        return Task.succeed(state);
    }

    /** {@code watchDrain}: delivers every queued event. */
    private void watchDrain() {
        for (WatchService.Event ev : WatchService.drain()) {
            deliver(ev);
        }
    }

    /** {@code deliver} (FileSystemManager.cpp:86-129). */
    private void deliver(WatchService.Event ev) {
        if (router == null) {
            return;
        }
        WatchEntry entry = null;
        for (WatchEntry e : watches.values()) {
            if (e.watchId == ev.watchId()) {
                entry = e;
                break;
            }
        }
        if (entry == null || entry.taggers.isEmpty()) {
            return;
        }
        List<Object> taggers = new ArrayList<>(entry.taggers);
        Router r = router;
        for (Object tagger : taggers) {
            Object rel = ev.path() == null ? Empty.INSTANCE
                    : Rt.custom(0, new Object[] {Rt.fromJavaString(ev.path())});
            Object arg = Shapes.tuple2JO(ev.kind(), rel);
            r.sendToApp(new KSlot().set(arg).mapBy(tagger));
            EventLoop.drain();
        }
    }

    /** {@code subMapEval}: {@code Watch path recursive (f << tagger)}. */
    @Override
    public boolean hasSubMap() {
        return true;
    }

    @Override
    public Object subMap(Object f, Object sub) {
        if (!(sub instanceof Custom c) || c.tag() != 0) {
            return sub;
        }
        Object old = c.get(2);
        Object composed = KSlot.compose(f, old);
        return Rt.custom(0, new Object[] {c.get(0), c.get(1), composed});
    }
}
