package eco.kernel.system.io;

import java.util.Arrays;

/**
 * A map from Java strings to {@code long}s with no {@code Long} box (phase 4, sub-plan 08: the
 * {@code Map<String, Long>} intern and tracker tables of the regex engine and the Http kernel boxed an id
 * per entry). Open addressing with linear probing and backward-shift deletion; iteration order is not
 * exposed. Not synchronised: callers lock as they did around the map it replaces.
 */
public final class StringLongMap {
    private String[] keys = new String[16];
    private long[] values = new long[16];
    private int size;

    /** Whether {@code key} is present. */
    public boolean containsKey(String key) {
        return slot(key) >= 0;
    }

    /** The value of {@code key}, or {@code missing} when absent. */
    public long get(String key, long missing) {
        int s = slot(key);
        return s < 0 ? missing : values[s];
    }

    /** Puts {@code key -> value}; returns whether {@code key} was present (its old value is then in {@link #lastOld}). */
    public boolean put(String key, long value) {
        if ((size + 1) * 4 > keys.length * 3) {
            grow();
        }
        int mask = keys.length - 1;
        int i = key.hashCode() * 0x9E3779B9 >>> 0 & mask;
        while (keys[i] != null) {
            if (keys[i].equals(key)) {
                lastOld = values[i];
                values[i] = value;
                return true;
            }
            i = i + 1 & mask;
        }
        keys[i] = key;
        values[i] = value;
        size++;
        return false;
    }

    /** The previous value replaced or removed by the last {@link #put} or {@link #remove} that returned true. */
    public long lastOld;

    /** Removes {@code key}; returns whether it was present (its value is then in {@link #lastOld}). */
    public boolean remove(String key) {
        int s = slot(key);
        if (s < 0) {
            return false;
        }
        lastOld = values[s];
        deleteAt(s);
        return true;
    }

    /** Removes one entry whose value is {@code value}; returns whether there was one. */
    public boolean removeValue(long value) {
        for (int i = 0; i < keys.length; i++) {
            if (keys[i] != null && values[i] == value) {
                deleteAt(i);
                return true;
            }
        }
        return false;
    }

    public int size() {
        return size;
    }

    public void clear() {
        Arrays.fill(keys, null);
        size = 0;
    }

    private int slot(String key) {
        int mask = keys.length - 1;
        int i = key.hashCode() * 0x9E3779B9 >>> 0 & mask;
        while (keys[i] != null) {
            if (keys[i].equals(key)) {
                return i;
            }
            i = i + 1 & mask;
        }
        return -1;
    }

    private void deleteAt(int s) {
        int mask = keys.length - 1;
        keys[s] = null;
        size--;
        int i = s + 1 & mask;
        while (keys[i] != null) {
            String k = keys[i];
            long v = values[i];
            keys[i] = null;
            size--;
            reinsert(k, v);
            i = i + 1 & mask;
        }
    }

    private void reinsert(String k, long v) {
        int mask = keys.length - 1;
        int i = k.hashCode() * 0x9E3779B9 >>> 0 & mask;
        while (keys[i] != null) {
            i = i + 1 & mask;
        }
        keys[i] = k;
        values[i] = v;
        size++;
    }

    private void grow() {
        String[] ok = keys;
        long[] ov = values;
        keys = new String[ok.length * 2];
        values = new long[ok.length * 2];
        size = 0;
        for (int i = 0; i < ok.length; i++) {
            if (ok[i] != null) {
                reinsert(ok[i], ov[i]);
            }
        }
    }
}
