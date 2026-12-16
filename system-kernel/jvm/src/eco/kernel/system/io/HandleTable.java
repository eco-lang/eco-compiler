package eco.kernel.system.io;

import eco.runtime.LongMap;

/**
 * A table from integer handles to Java objects: the JVM form of the native kernels' handle tables
 * (file descriptors, child processes, sockets, watchers), whose ids Elm code holds as plain {@code Int}s.
 * Ids count up from the first id given to the constructor and are never reused within a run, so a
 * stale id finds nothing rather than another object.
 *
 * <p>Thread-safe (every method synchronises), so a service thread may look an entry up; the objects
 * themselves must be safe for whatever threads use them.
 */
public final class HandleTable<T> {
    private final LongMap<T> entries = new LongMap<>();
    private final long firstId;
    private long nextId;

    /** A table whose first id is 1. */
    public HandleTable() {
        this(1);
    }

    /** A table whose first id is {@code firstId}. */
    public HandleTable(long firstId) {
        this.firstId = firstId;
        this.nextId = firstId;
    }

    /** Adds {@code value} (not null) and returns its new id. */
    public synchronized long add(T value) {
        long id = nextId++;
        entries.put(id, value);
        return id;
    }

    /** The entry of {@code id}, or null. */
    public synchronized T get(long id) {
        return entries.get(id);
    }

    /** Removes and returns the entry of {@code id}, or null. */
    public synchronized T remove(long id) {
        return entries.remove(id);
    }

    /** Whether {@code id} has an entry. */
    public synchronized boolean contains(long id) {
        return entries.containsKey(id);
    }

    /** The number of entries. */
    public synchronized int size() {
        return entries.size();
    }

    /** Calls {@code f} on a snapshot of the entries, in ascending id order (ids are given increasing). */
    public void forEach(LongMap.Entry<? super T> f) {
        long[] ks;
        java.util.List<T> vs;
        synchronized (this) {
            ks = entries.keys();
            vs = entries.values();
        }
        for (int i = 0; i < ks.length; i++) {
            f.accept(ks[i], vs.get(i));
        }
    }

    /** Removes every entry and restarts ids at the first id (self-tests). */
    public synchronized void clear() {
        entries.clear();
        nextId = firstId;
    }
}
