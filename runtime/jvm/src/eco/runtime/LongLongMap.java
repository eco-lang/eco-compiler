package eco.runtime;

/**
 * A map from {@code long} to {@code long} (no iteration): the kernels' id-to-id tables (a channel's
 * stream pair…), a {@code HashMap<Long, Long>} without boxes. Open addressing, linear probing,
 * deletion by backward shift. Not thread-safe.
 */
public final class LongLongMap {
    private long[] keys = new long[16];
    private long[] vals = new long[16];
    private boolean[] full = new boolean[16];
    private int size;

    private static int hash(long k, int mask) {
        long h = k * 0x9E3779B97F4A7C15L;
        return (int) (h ^ (h >>> 32)) & mask;
    }

    private int find(long k) {
        int mask = keys.length - 1;
        int s = hash(k, mask);
        while (full[s]) {
            if (keys[s] == k) {
                return s;
            }
            s = (s + 1) & mask;
        }
        return -1;
    }

    /** The value of {@code k}, or {@code absent}. */
    public long get(long k, long absent) {
        int s = find(k);
        return s < 0 ? absent : vals[s];
    }

    /** Whether {@code k} has a value. */
    public boolean containsKey(long k) {
        return find(k) >= 0;
    }

    /** Sets the value of {@code k}. */
    public void put(long k, long v) {
        int s = find(k);
        if (s >= 0) {
            vals[s] = v;
            return;
        }
        if ((size + 1) * 2 > keys.length) {
            long[] ok = keys;
            long[] ov = vals;
            boolean[] of = full;
            keys = new long[ok.length * 2];
            vals = new long[ok.length * 2];
            full = new boolean[ok.length * 2];
            size = 0;
            for (int i = 0; i < ok.length; i++) {
                if (of[i]) {
                    put(ok[i], ov[i]);
                }
            }
        }
        int mask = keys.length - 1;
        s = hash(k, mask);
        while (full[s]) {
            s = (s + 1) & mask;
        }
        full[s] = true;
        keys[s] = k;
        vals[s] = v;
        size++;
    }

    /** Removes {@code k}; returns whether it had a value. */
    public boolean remove(long k) {
        int s = find(k);
        if (s < 0) {
            return false;
        }
        int mask = keys.length - 1;
        full[s] = false;
        size--;
        // Backward shift: move later entries of the probe run into the hole when their home allows.
        int hole = s;
        int i = (s + 1) & mask;
        while (full[i]) {
            int home = hash(keys[i], mask);
            boolean move = hole <= i ? (home <= hole || home > i) : (home <= hole && home > i);
            if (move) {
                keys[hole] = keys[i];
                vals[hole] = vals[i];
                full[hole] = true;
                full[i] = false;
                hole = i;
            }
            i = (i + 1) & mask;
        }
        return true;
    }

    /** The number of entries. */
    public int size() {
        return size;
    }

    /** Removes every entry. */
    public void clear() {
        keys = new long[16];
        vals = new long[16];
        full = new boolean[16];
        size = 0;
    }
}
