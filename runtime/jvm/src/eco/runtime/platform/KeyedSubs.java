package eco.runtime.platform;

import java.util.ArrayList;
import java.util.Iterator;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.function.Function;

/**
 * Subscription diffing for a Java effect manager (design_docs/jvm-backend/kernels-and-platform.md §2
 * "Subscriptions"). {@code Platform.worker} re-evaluates {@code subscriptions model} after every
 * update and hands each manager its whole current list in {@link Manager#onEffects}; a manager that
 * runs something per subscription (a timer per {@code Time.every} interval, a watcher per path)
 * groups the list by a key and starts, keeps or stops one running thing per key. This class does the
 * grouping and the diff, as the native managers do by hand (e.g. TimeEffectManager.cpp onEffects:
 * one entry per distinct interval, survivors keep their running state with the new taggers, dropped
 * ones are stopped).
 *
 * <p>{@link #sync} groups {@code subs} by {@code keyOf} in first-appearance order (a key whose
 * function returns null is skipped), then: stops every running key not in the new list (in the
 * order they were started), updates every surviving key with its new subscriptions, and starts every
 * new key (in list order). Eco thread only.
 *
 * @param <K> the key (compared with {@code equals})
 * @param <S> what runs per key (a timer, a handle)
 */
public final class KeyedSubs<K, S> {
    /** What to do per key. */
    public interface Handler<K, S> {
        /** A key appeared: start it with its subscriptions (in list order); returns its running state. */
        S start(K key, List<Object> subs);

        /** A key is still wanted: its subscriptions (taggers) may have changed. By default nothing. */
        default void update(K key, S state, List<Object> subs) {}

        /** A key is no longer wanted: stop it (withdraw its timer, release its hold). */
        void stop(K key, S state);
    }

    private final Function<Object, K> keyOf;
    private final Handler<K, S> handler;
    private final LinkedHashMap<K, S> running = new LinkedHashMap<>();
    private final Map<K, List<Object>> current = new LinkedHashMap<>();

    /** A diff over subscriptions keyed by {@code keyOf}. */
    public KeyedSubs(Function<Object, K> keyOf, Handler<K, S> handler) {
        this.keyOf = keyOf;
        this.handler = handler;
    }

    /** Applies the manager's new subscription list (see the class comment). */
    public void sync(List<Object> subs) {
        LinkedHashMap<K, List<Object>> groups = new LinkedHashMap<>();
        for (Object sub : subs) {
            K k = keyOf.apply(sub);
            if (k != null) {
                groups.computeIfAbsent(k, x -> new ArrayList<>()).add(sub);
            }
        }
        for (Iterator<Map.Entry<K, S>> it = running.entrySet().iterator(); it.hasNext();) {
            Map.Entry<K, S> e = it.next();
            if (!groups.containsKey(e.getKey())) {
                it.remove();
                current.remove(e.getKey());
                handler.stop(e.getKey(), e.getValue());
            }
        }
        for (Map.Entry<K, List<Object>> g : groups.entrySet()) {
            K k = g.getKey();
            List<Object> list = List.copyOf(g.getValue());
            current.put(k, list);
            if (running.containsKey(k)) {
                handler.update(k, running.get(k), list);
            } else {
                running.put(k, handler.start(k, list));
            }
        }
    }

    /** The running state of {@code key}, or null. */
    public S get(K key) {
        return running.get(key);
    }

    /** The current subscriptions of {@code key} (as last synced), or an empty list. */
    public List<Object> subs(K key) {
        return current.getOrDefault(key, List.of());
    }

    /** The running keys, in start order. */
    public Set<K> keys() {
        return running.keySet();
    }

    /** Stops every key (e.g. at a stop hook). */
    public void stopAll() {
        sync(List.of());
    }
}
