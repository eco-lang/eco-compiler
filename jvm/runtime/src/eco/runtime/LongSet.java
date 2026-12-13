package eco.runtime;

/**
 * A set of {@code long}s for the kernels' token and id sets: a {@code HashSet<Long>} without a box per
 * operation ({@link LongMap}'s table; iteration in insertion order).
 */
public final class LongSet {
    private final LongMap<Boolean> map = new LongMap<>();

    /** Adds {@code k}; returns whether it was absent. */
    public boolean add(long k) {
        return map.put(k, Boolean.TRUE) == null;
    }

    /** Removes {@code k}; returns whether it was present. */
    public boolean remove(long k) {
        return map.remove(k) != null;
    }

    /** Whether {@code k} is in the set. */
    public boolean contains(long k) {
        return map.containsKey(k);
    }

    /** The number of elements. */
    public int size() {
        return map.size();
    }

    /** Whether the set is empty. */
    public boolean isEmpty() {
        return map.isEmpty();
    }

    /** Removes every element. */
    public void clear() {
        map.clear();
    }

    /** The elements in insertion order (a copy). */
    public long[] toArray() {
        return map.keys();
    }
}
