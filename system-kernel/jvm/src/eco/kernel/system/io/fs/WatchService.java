package eco.kernel.system.io.fs;

import eco.runtime.platform.EventLoop;
import eco.runtime.LongMap;
import java.io.IOException;
import java.nio.file.FileVisitOption;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.attribute.FileTime;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import java.util.TreeMap;
import java.util.concurrent.TimeUnit;
import java.util.stream.Stream;

/**
 * The file watcher behind {@code FileSystem.watch}/{@code watchRecursive}: a port of the <b>poll mode</b>
 * of system-kernel/src/eco-system/FileSystem/WatchService.cpp (the mode native uses on macOS, and on
 * Linux under {@code ECO_SYSTEM_WATCH_POLL}). One daemon thread takes a snapshot of every watched tree
 * once a second (type, inode, size, mtime and ctime of each entry; the watched path itself followed if it
 * is a symlink, entries below it not) and compares it with the last one: an entry that appeared,
 * disappeared or changed inode or type is Moved (kind 1); any other difference is Changed (kind 0),
 * except on a directory; the watched path disappearing is one path-less Moved, after which the watch
 * reports nothing more.
 *
 * <p>JVM (E8): the inotify mode is not ported. The poll mode is a native mode with the same event
 * vocabulary, and the FileWatch* tests are written to pass in it (FileWatchTest.elm:3-10); events arrive
 * up to a second later than inotify's and changes inside one second coalesce.
 *
 * <p>{@link #add}, {@link #remove} and {@link #drain} are eco-thread calls; the poll thread only queues
 * events and wakes the loop. The service holds no hold: the manager holds one per active watch.
 */
public final class WatchService {
    private WatchService() {}

    /** One change: {@code kind} 0 Changed / 1 Moved; {@code path} null for the watched path itself. */
    public record Event(long watchId, int kind, String path) {}

    private record Sig(long ino, int type, long mtimeNs, long ctimeNs, long size) {}

    private static final class PollWatch {
        final String root;
        final boolean recursive;
        Map<String, Sig> snap;
        boolean gone;

        PollWatch(String root, boolean recursive, Map<String, Sig> snap) {
            this.root = root;
            this.recursive = recursive;
            this.snap = snap;
        }
    }

    private static final Object LOCK = new Object();
    /** By id; ids are fresh and increasing, so insertion order is the ascending order of the TreeMap it was. */
    private static final LongMap<PollWatch> watches = new LongMap<>();
    private static final ArrayDeque<Event> queue = new ArrayDeque<>();
    private static long nextId = 1;
    private static Thread pollThread;

    /** The poll interval, milliseconds (WatchService.cpp: one second). */
    public static final long INTERVAL_MS = 1000;

    private static long nanos(Object t) {
        return ((FileTime) t).to(TimeUnit.NANOSECONDS);
    }

    /** {@code sigOf}: the signature of {@code p} (lstat, or stat when {@code follow}), or null when unreadable. */
    private static Sig sigOf(Path p, boolean follow) {
        try {
            Map<String, Object> a = follow
                    ? Files.readAttributes(p, "unix:ino,mode,size,lastModifiedTime,ctime")
                    : Files.readAttributes(p, "unix:ino,mode,size,lastModifiedTime,ctime", LinkOption.NOFOLLOW_LINKS);
            return new Sig((Long) a.get("ino"), ((Integer) a.get("mode")) & 0170000,
                    nanos(a.get("lastModifiedTime")), nanos(a.get("ctime")), (Long) a.get("size"));
        } catch (IOException | RuntimeException e) {
            return null;
        }
    }

    /** {@code takeSnapshot}: the root under "" and its entries (the whole tree when recursive), or null. */
    private static Map<String, Sig> snapshot(String root, boolean recursive) {
        Path rp = Path.of(root);
        Sig rs = sigOf(rp, true);
        if (rs == null) {
            return null;
        }
        Map<String, Sig> out = new TreeMap<>();
        out.put("", rs);
        if (rs.type() != 0040000) {
            return out;
        }
        try (Stream<Path> s = recursive ? Files.walk(rp.toRealPath(), Integer.MAX_VALUE, new FileVisitOption[0])
                : Files.list(rp.toRealPath())) {
            Path base = rp.toRealPath();
            s.forEach(p -> {
                if (p.equals(base)) {
                    return;
                }
                Sig sg = sigOf(p, false);
                if (sg != null) {
                    out.put(base.relativize(p).toString(), sg);
                }
            });
        } catch (IOException | RuntimeException e) {
            // entries after an iteration error are left out, as natively
        }
        return out;
    }

    /** {@code add}: a new watch id, or 0 when {@code path} cannot be watched (no events, no error). Eco thread. */
    public static long add(String path, boolean recursive) {
        if (path.isEmpty()) {
            return 0;
        }
        Map<String, Sig> snap = snapshot(path, recursive);
        if (snap == null) {
            return 0;
        }
        synchronized (LOCK) {
            if (pollThread == null) {
                Thread t = new Thread(WatchService::pollLoop, "eco-fs-watch");
                t.setDaemon(true);
                t.start();
                pollThread = t;
            }
            long id = nextId++;
            watches.put(id, new PollWatch(path, recursive, snap));
            return id;
        }
    }

    /** {@code remove}: stops watch {@code id}; unknown ids are ignored. */
    public static void remove(long id) {
        synchronized (LOCK) {
            watches.remove(id);
        }
    }

    /** Takes every queued event, in order. Eco thread. */
    public static List<Event> drain() {
        synchronized (LOCK) {
            List<Event> out = new ArrayList<>(queue);
            queue.clear();
            return out;
        }
    }

    /** Whether events are queued. Any thread. */
    public static boolean hasEvents() {
        synchronized (LOCK) {
            return !queue.isEmpty();
        }
    }

    private record Todo(long id, String root, boolean recursive) {}

    private static void pollLoop() {
        for (;;) {
            try {
                Thread.sleep(INTERVAL_MS);
            } catch (InterruptedException e) {
                return;
            }
            List<Todo> todo = new ArrayList<>();
            synchronized (LOCK) {
                watches.forEach((wid, pw) -> {
                    if (!pw.gone) {
                        todo.add(new Todo(wid, pw.root, pw.recursive));
                    }
                });
            }
            for (Todo w : todo) {
                long id = w.id();
                Map<String, Sig> now = snapshot(w.root(), w.recursive());
                List<Event> evs = new ArrayList<>();
                synchronized (LOCK) {
                    PollWatch pw = watches.get(id);
                    if (pw == null) {
                        continue;
                    }
                    if (now == null) {
                        evs.add(new Event(id, 1, null));
                        pw.gone = true;
                    } else {
                        Map<String, Sig> old = pw.snap;
                        for (Map.Entry<String, Sig> e : now.entrySet()) {
                            String rel = e.getKey();
                            Sig s = e.getValue();
                            Sig o = old.get(rel);
                            if (o == null || o.ino() != s.ino() || o.type() != s.type()) {
                                evs.add(new Event(id, 1, rel.isEmpty() ? null : rel));
                            } else if (!o.equals(s) && s.type() != 0040000) {
                                evs.add(new Event(id, 0, rel.isEmpty() ? null : rel));
                            }
                        }
                        for (String rel : old.keySet()) {
                            if (!now.containsKey(rel) && !rel.isEmpty()) {
                                evs.add(new Event(id, 1, rel));
                            }
                        }
                        pw.snap = now;
                    }
                    queue.addAll(evs);
                }
                if (!evs.isEmpty()) {
                    EventLoop.wake();
                }
            }
        }
    }
}
