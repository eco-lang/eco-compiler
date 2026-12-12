package eco.kernel.io.fs;

import java.nio.channels.FileChannel;
import java.util.HashMap;
import java.util.Map;

/**
 * The open-handle table of {@code FileSystem.Handle} (native {@code HandleTable}, FileSystem.cpp:46-63):
 * each id a successful {@code open} returned whose close has not finished, with its channel, the number
 * of operations on it still under way and whether its close has been asked for. Ids count up from 1 and
 * are never reused (FS-01), so a closed handle can never come to name a later open's file. An operation
 * on an id that is missing or closing fails with EBADF before it starts; a close waits until the
 * operations started before it have finished (FileSystem.cpp:316-329). Thread-safe: the eco thread looks
 * ids up and the service threads count operations out.
 */
public final class OpenHandles {
    private OpenHandles() {}

    /** One open handle. {@code path} is the path given to {@code open}, for the path-based f* operations. */
    public static final class Entry {
        public final FileChannel channel;
        public final String path;
        int inFlight;
        boolean closing;

        Entry(FileChannel channel, String path) {
            this.channel = channel;
            this.path = path;
        }
    }

    private static final Map<Long, Entry> entries = new HashMap<>();
    private static long nextId = 1;

    /** Enters a newly opened channel under a fresh id ({@code fsCompleteOpen}). */
    public static synchronized long add(FileChannel ch, String path) {
        long id = nextId++;
        entries.put(id, new Entry(ch, path));
        return id;
    }

    /** Counts one more operation under way on {@code id} and returns its entry, or null (EBADF) when unknown or closing. */
    public static synchronized Entry begin(long id) {
        Entry e = entries.get(id);
        if (e == null || e.closing) {
            return null;
        }
        e.inFlight++;
        return e;
    }

    /** Counts one operation on {@code id} as finished ({@code handleOpDone}) and wakes a waiting close. */
    public static synchronized void done(long id) {
        Entry e = entries.get(id);
        if (e != null) {
            e.inFlight--;
        }
        OpenHandles.class.notifyAll();
    }

    /** Marks {@code id} closing and returns its entry, or null (EBADF) when unknown or already closing. */
    public static synchronized Entry beginClose(long id) {
        Entry e = entries.get(id);
        if (e == null || e.closing) {
            return null;
        }
        e.closing = true;
        return e;
    }

    /** Undoes {@link #beginClose} when the close could not be submitted, so a retried close still works. */
    public static synchronized void undoClose(long id) {
        Entry e = entries.get(id);
        if (e != null) {
            e.closing = false;
        }
    }

    /** Blocks until no operation is under way on {@code id} (or it is gone). Service thread. */
    public static synchronized void awaitIdle(long id) throws InterruptedException {
        for (;;) {
            Entry e = entries.get(id);
            if (e == null || e.inFlight == 0) {
                return;
            }
            OpenHandles.class.wait();
        }
    }

    /** Removes {@code id} once its close has run. */
    public static synchronized void remove(long id) {
        entries.remove(id);
        OpenHandles.class.notifyAll();
    }

    /** The number of open handles (self-tests). */
    public static synchronized int size() {
        return entries.size();
    }
}
