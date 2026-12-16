package eco.runtime;

import java.util.ArrayList;
import java.util.List;
import java.util.function.Consumer;

/**
 * A map from {@code long} keys to values, for the kernels' handle and id tables (stream pairs, tokens,
 * MVar ids, sockets…): a {@code HashMap<Long, V>} without a {@code Long} per lookup (JVM phase 4, cause
 * {@code KI}: the box census counted 1.9 M of them in the E2E suite, natively these tables hold raw
 * words).
 *
 * <p>Open addressing with linear probing and tombstones; the entries are also chained in insertion
 * order, so iteration ({@link #forEach}, {@link #keys}, {@link #values}, {@link #firstKey}) is in the
 * order the keys were first put (a key put again keeps its place; a removed key put again goes last),
 * like {@code LinkedHashMap}, and so independent of hashing. Null values are not allowed (a lookup's
 * null means "absent"). Not thread-safe: each table is used from one thread or under its owner's lock,
 * as the {@code HashMap} it replaces was.
 *
 * @param <V> the value type
 */
public final class LongMap<V> {
    private static final int EMPTY = 0;
    private static final int FULL = 1;
    private static final int DELETED = 2;

    private long[] keys;
    private Object[] vals;
    private byte[] state;
    private int[] prev;
    private int[] next;
    private int head = -1;
    private int tail = -1;
    private int size;
    private int used; // FULL + DELETED slots

    /** An empty map. */
    public LongMap() {
        alloc(16);
    }

    private void alloc(int cap) {
        keys = new long[cap];
        vals = new Object[cap];
        state = new byte[cap];
        prev = new int[cap];
        next = new int[cap];
        head = -1;
        tail = -1;
        size = 0;
        used = 0;
    }

    private static int hash(long k, int mask) {
        long h = k * 0x9E3779B97F4A7C15L;
        return (int) (h ^ (h >>> 32)) & mask;
    }

    /** The slot of {@code k}, or -1. */
    private int find(long k) {
        int mask = keys.length - 1;
        int s = hash(k, mask);
        while (true) {
            byte st = state[s];
            if (st == EMPTY) {
                return -1;
            }
            if (st == FULL && keys[s] == k) {
                return s;
            }
            s = (s + 1) & mask;
        }
    }

    /** The number of entries. */
    public int size() {
        return size;
    }

    /** Whether there is no entry. */
    public boolean isEmpty() {
        return size == 0;
    }

    /** The value of {@code k}, or null. */
    @SuppressWarnings("unchecked")
    public V get(long k) {
        int s = find(k);
        return s < 0 ? null : (V) vals[s];
    }

    /** Whether {@code k} has a value. */
    public boolean containsKey(long k) {
        return find(k) >= 0;
    }

    /** Sets the value of {@code k} ({@code v} not null); returns the previous one, or null. */
    @SuppressWarnings("unchecked")
    public V put(long k, V v) {
        if (v == null) {
            throw new NullPointerException("LongMap value");
        }
        int s = find(k);
        if (s >= 0) {
            V old = (V) vals[s];
            vals[s] = v;
            return old;
        }
        if ((used + 1) * 2 > keys.length) {
            rehash(size + 1 > keys.length / 4 ? keys.length * 2 : keys.length);
        }
        int mask = keys.length - 1;
        s = hash(k, mask);
        while (state[s] == FULL) {
            s = (s + 1) & mask;
        }
        if (state[s] == EMPTY) {
            used++;
        }
        state[s] = FULL;
        keys[s] = k;
        vals[s] = v;
        prev[s] = tail;
        next[s] = -1;
        if (tail >= 0) {
            next[tail] = s;
        } else {
            head = s;
        }
        tail = s;
        size++;
        return null;
    }

    /** {@link #put} unless {@code k} has a value already; returns the value {@code k} has after. */
    public V putIfAbsent(long k, V v) {
        V old = get(k);
        if (old != null) {
            return old;
        }
        put(k, v);
        return v;
    }

    /** Removes {@code k}; returns its value, or null. */
    @SuppressWarnings("unchecked")
    public V remove(long k) {
        int s = find(k);
        if (s < 0) {
            return null;
        }
        V old = (V) vals[s];
        unlink(s);
        return old;
    }

    private void unlink(int s) {
        int p = prev[s];
        int n = next[s];
        if (p >= 0) {
            next[p] = n;
        } else {
            head = n;
        }
        if (n >= 0) {
            prev[n] = p;
        } else {
            tail = p;
        }
        state[s] = DELETED;
        vals[s] = null;
        size--;
    }

    /** Removes every entry. */
    public void clear() {
        alloc(16);
    }

    private void rehash(int cap) {
        long[] ok = keys;
        Object[] ov = vals;
        int[] on = next;
        int h = head;
        alloc(cap);
        for (int s = h; s >= 0; s = on[s]) {
            insertNew(ok[s], ov[s]);
        }
    }

    private void insertNew(long k, Object v) {
        int mask = keys.length - 1;
        int s = hash(k, mask);
        while (state[s] != EMPTY) {
            s = (s + 1) & mask;
        }
        state[s] = FULL;
        used++;
        keys[s] = k;
        vals[s] = v;
        prev[s] = tail;
        next[s] = -1;
        if (tail >= 0) {
            next[tail] = s;
        } else {
            head = s;
        }
        tail = s;
        size++;
    }

    /** The first key in insertion order; the map must not be empty. */
    public long firstKey() {
        if (head < 0) {
            throw new java.util.NoSuchElementException();
        }
        return keys[head];
    }

    /** The keys, in insertion order (a copy). */
    public long[] keys() {
        long[] out = new long[size];
        int i = 0;
        for (int s = head; s >= 0; s = next[s]) {
            out[i++] = keys[s];
        }
        return out;
    }

    /** The values, in insertion order (a copy: the map may change while the caller walks it). */
    @SuppressWarnings("unchecked")
    public List<V> values() {
        List<V> out = new ArrayList<>(size);
        for (int s = head; s >= 0; s = next[s]) {
            out.add((V) vals[s]);
        }
        return out;
    }

    /** A function of a key and its value. */
    @FunctionalInterface
    public interface Entry<V> {
        /** Called with one entry. */
        void accept(long key, V value);
    }

    /**
     * Calls {@code f} with each entry in insertion order, over a snapshot: {@code f} may change the map
     * (an entry it removes or adds is still or not visited as in the snapshot).
     */
    @SuppressWarnings("unchecked")
    public void forEach(Entry<? super V> f) {
        long[] ks = keys();
        Object[] vs = new Object[ks.length];
        int i = 0;
        for (int s = head; s >= 0; s = next[s]) {
            vs[i++] = vals[s];
        }
        for (int j = 0; j < ks.length; j++) {
            f.accept(ks[j], (V) vs[j]);
        }
    }

    /** Calls {@code f} with each value in insertion order, over a snapshot. */
    public void forEachValue(Consumer<? super V> f) {
        for (V v : values()) {
            f.accept(v);
        }
    }

    @Override
    public String toString() {
        StringBuilder sb = new StringBuilder("{");
        for (int s = head; s >= 0; s = next[s]) {
            if (sb.length() > 1) {
                sb.append(", ");
            }
            sb.append(keys[s]).append('=').append(vals[s]);
        }
        return sb.append('}').toString();
    }

    /** For tests: the capacity of the slot arrays. */
    int capacity() {
        return keys.length;
    }
}
