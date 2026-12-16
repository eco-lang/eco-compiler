package eco.kernel.system.io.net;

import com.sun.security.auth.module.UnixSystem;
import java.io.IOException;
import java.nio.channels.SocketChannel;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.attribute.BasicFileAttributes;
import java.util.List;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;

/**
 * Peer credentials of Unix domain connections ({@code Conn::describe}, Conn.cpp:406-423: {@code SO_PEERCRED}).
 *
 * <p>The JDK's {@code jdk.net.ExtendedSocketOptions.SO_PEERCRED} gives the peer's user and group (by name, mapped
 * back to their ids here through the user and group databases, and the process's own ids through
 * {@code com.sun.security.auth.module.UnixSystem}) but not its process id, and no JDK API exposes a socket's
 * descriptor for a {@code getsockopt} call (E7 forbids internals). The process id is therefore exact only when the
 * peer is this process, which the kernel itself can tell (documented JVM behaviour, E8):
 * <ul>
 *   <li>a client connected to a socket file that one of this process's own listeners is bound to: the listener's
 *       creator is this process;</li>
 *   <li>an accepted connection on a listener of this process, while a connect from this process to that listener is
 *       in flight: the connecting process is this one.</li>
 * </ul>
 * Otherwise the process id is reported as 0, as macOS does when {@code LOCAL_PEERPID} fails. A connection without
 * readable credentials has none ({@code peerCredentials} then fails ENOTSUP, as natively). Any thread.
 */
final class UnixPeers {
    private UnixPeers() {}

    /** File keys of the socket files this process's listeners are bound to, with a count each. */
    private static final Map<Object, Integer> LISTENERS = new ConcurrentHashMap<>();
    /** File keys this process has connects in flight to, with a count each. */
    private static final Map<Object, Integer> SELF_CONNECTS = new ConcurrentHashMap<>();
    private static volatile UnixSystem self;

    private static Object fileKey(String path) {
        try {
            return Files.readAttributes(Path.of(path), BasicFileAttributes.class, LinkOption.NOFOLLOW_LINKS)
                    .fileKey();
        } catch (IOException | RuntimeException e) {
            return null;
        }
    }

    /** A listener of this process is bound at {@code path}. */
    static void listenerBound(String path) {
        Object k = fileKey(path);
        if (k != null) {
            LISTENERS.merge(k, 1, Integer::sum);
        }
    }

    /** A listener bound at {@code path} is closing (called before the file is unlinked, or with it gone). */
    static void listenerClosed(String path) {
        Object k = fileKey(path);
        if (k != null) {
            LISTENERS.computeIfPresent(k, (key, n) -> n > 1 ? n - 1 : null);
        }
    }

    /** This process starts a connect to {@code path}. */
    static void clientConnecting(String path) {
        Object k = fileKey(path);
        if (k != null && LISTENERS.containsKey(k)) {
            SELF_CONNECTS.merge(k, 1, Integer::sum);
        }
    }

    /** A connect to {@code path} failed before reaching the listener. */
    static void clientGaveUp(String path) {
        Object k = fileKey(path);
        if (k != null) {
            SELF_CONNECTS.computeIfPresent(k, (key, n) -> n > 1 ? n - 1 : null);
        }
    }

    /** A listener at {@code listenPath} accepted {@code c} (bookkeeping is done in {@link #credentials}). */
    static void accepted(Conn c, String listenPath) {}

    /** The credentials of {@code ch}'s peer, or null when they cannot be read. */
    static SocketEvent.Cred credentials(SocketChannel ch, boolean isClient, String path) {
        jdk.net.UnixDomainPrincipal p;
        try {
            p = ch.getOption(jdk.net.ExtendedSocketOptions.SO_PEERCRED);
        } catch (IOException | RuntimeException e) {
            return null;
        }
        if (p == null) {
            return null;
        }
        long uid = userId(p.user().getName());
        long gid = groupId(p.group().getName());
        if (uid < 0 || gid < 0) {
            return null;
        }
        long pid = 0;
        Object k = fileKey(path);
        if (k != null) {
            if (isClient) {
                if (LISTENERS.containsKey(k)) {
                    pid = ProcessHandle.current().pid();
                }
            } else {
                boolean[] mine = new boolean[1];
                SELF_CONNECTS.computeIfPresent(k, (key, n) -> {
                    mine[0] = true;
                    return n > 1 ? n - 1 : null;
                });
                if (mine[0]) {
                    pid = ProcessHandle.current().pid();
                }
            }
        }
        return new SocketEvent.Cred(pid, uid, gid);
    }

    private static UnixSystem self() {
        UnixSystem s = self;
        if (s == null) {
            try {
                s = new UnixSystem();
            } catch (RuntimeException | LinkageError e) {
                return null;
            }
            self = s;
        }
        return s;
    }

    private static long userId(String name) {
        UnixSystem s = self();
        if (s != null && name.equals(s.getUsername())) {
            return s.getUid();
        }
        return lookup("/etc/passwd", name);
    }

    private static long groupId(String name) {
        long g = lookup("/etc/group", name);
        if (g >= 0) {
            return g;
        }
        UnixSystem s = self();
        if (s != null && name.equals(Long.toString(s.getGid()))) {
            return s.getGid();
        }
        return -1;
    }

    /** The id of {@code name} in a colon-separated database ({@code name:x:id:...}); a number is its own id. */
    private static long lookup(String file, String name) {
        try {
            List<String> lines = Files.readAllLines(Path.of(file));
            for (String line : lines) {
                String[] f = line.split(":", -1);
                if (f.length > 2 && f[0].equals(name)) {
                    return Long.parseLong(f[2]);
                }
            }
        } catch (IOException | RuntimeException e) {
            // fall through to the numeric form
        }
        try {
            return Long.parseLong(name);
        } catch (NumberFormatException e) {
            return -1;
        }
    }
}
