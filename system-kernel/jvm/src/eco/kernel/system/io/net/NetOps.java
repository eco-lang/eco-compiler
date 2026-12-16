package eco.kernel.system.io.net;

import eco.kernel.system.io.Errno;
import java.io.IOException;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.StandardProtocolFamily;
import java.net.StandardSocketOptions;
import java.net.UnixDomainSocketAddress;
import java.net.UnknownHostException;
import java.nio.channels.DatagramChannel;
import java.nio.channels.ServerSocketChannel;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.attribute.PosixFilePermission;
import java.util.ArrayList;
import java.util.EnumSet;
import java.util.List;
import java.util.Set;

/**
 * The blocking halves of lookup, listen and bind (Socket.cpp:60-330, Udp.cpp:250-330): plain data in and out, run on
 * service threads, never touching Elm values. Each returns a result record holding either the opened channel or the
 * FErr ({@code code}, {@code message}); a result nobody takes must be {@link ListenResult#discard}ed.
 */
public final class NetOps {
    private NetOps() {}

    // --- lookup -----------------------------------------------------------------------------------------------

    /** The outcome of a lookup: the addresses, or the FErr when {@code code} is not empty. */
    public record LookupResult(List<String> addresses, String code, String message) {}

    /**
     * {@code lookupWork}: the addresses of {@code name} as text, in the resolver's order, duplicates removed; an empty
     * name or no address is ENOTFOUND ("getaddrinfo ENOTFOUND <name>"). The JDK hides the resolver's error kinds, so
     * every resolver failure is ENOTFOUND (natively EAI_AGAIN and others are told apart).
     */
    public static LookupResult lookup(String name) {
        if (name.isEmpty()) {
            return new LookupResult(List.of(), "ENOTFOUND", "getaddrinfo ENOTFOUND " + name);
        }
        InetAddress[] all;
        try {
            all = InetAddress.getAllByName(name);
        } catch (UnknownHostException | SecurityException e) {
            return new LookupResult(List.of(), "ENOTFOUND", "getaddrinfo ENOTFOUND " + name);
        }
        List<String> out = new ArrayList<>();
        for (InetAddress a : all) {
            String text = NetAddr.format(a, false);
            if (!out.contains(text)) {
                out.add(text);
            }
        }
        if (out.isEmpty()) {
            return new LookupResult(List.of(), "ENOTFOUND", "getaddrinfo ENOTFOUND " + name);
        }
        return new LookupResult(out, "", "");
    }

    // --- listen -----------------------------------------------------------------------------------------------

    /** The outcome of a listen ({@code ListenResult}): the listening channel, or the FErr. */
    public static final class ListenResult {
        public ServerSocketChannel channel;
        public boolean isUnix;
        public boolean isV6;
        /** The Unix path this listen created, unlinked by {@link #discard}; "" for none. */
        public String createdPath = "";
        public SocketEvent.Endpoint bound = SocketEvent.Endpoint.NONE;
        public String code = "", message = "";

        /** Closes the channel and removes the created path (a result nobody takes). */
        public void discard() {
            if (channel != null) {
                try {
                    channel.close();
                } catch (IOException e) {
                    // ignored
                }
                channel = null;
            }
            if (!createdPath.isEmpty()) {
                try {
                    Files.deleteIfExists(Path.of(createdPath));
                } catch (IOException | RuntimeException e) {
                    // ignored
                }
                UnixPeers.listenerClosed(createdPath);
                createdPath = "";
            }
        }

        boolean failed() {
            return !code.isEmpty();
        }
    }

    private static ListenResult listenFailure(ListenResult r, int err, String what) {
        r.discard();
        r.code = Errno.name(err);
        r.message = "listen " + r.code + (what.isEmpty() ? "" : " " + what);
        return r;
    }

    /**
     * {@code tcpListenOn}: a TCP listener on {@code address}:{@code port}, SO_REUSEADDR, backlog clamped to 1..65535;
     * {@code bound} as the socket reports it. The JDK has no IPV6_V6ONLY: an IPv6 listener is always dual-stack,
     * whatever {@code ipv6Only} (documented JVM behaviour).
     */
    public static ListenResult tcpListen(String address, long port, long backlog, boolean ipv6Only) {
        String what = address + ":" + port;
        ListenResult r = new ListenResult();
        NetAddr.Inet in = NetAddr.parse(address, port);
        if (in == null) {
            return listenFailure(r, Errno.EINVAL, what);
        }
        r.isV6 = in.v6();
        try {
            r.channel = ServerSocketChannel.open(in.v6() ? StandardProtocolFamily.INET6 : StandardProtocolFamily.INET);
            r.channel.setOption(StandardSocketOptions.SO_REUSEADDR, true);
        } catch (IOException | RuntimeException e) {
            return listenFailure(r, Errno.errnoOf(e), what);
        }
        int bl = (int) Math.max(1, Math.min(65535, backlog));
        try {
            r.channel.bind(in.socketAddress(), bl);
        } catch (IOException | RuntimeException e) {
            return listenFailure(r, Errno.errnoOf(e, Errno.EADDRINUSE), what);
        }
        try {
            InetSocketAddress b = (InetSocketAddress) r.channel.getLocalAddress();
            r.bound = new SocketEvent.Endpoint(0, NetAddr.format(b.getAddress(), r.isV6), b.getPort());
        } catch (IOException | RuntimeException e) {
            r.bound = new SocketEvent.Endpoint(0, address, port);
        }
        return r;
    }

    /**
     * {@code unixListenOn}: a Unix listener at {@code path}. Something already there is EADDRINUSE unless
     * {@code removeExisting} and it is a socket, which is removed; the file mode is set to {@code mode & 07777} when
     * not negative (the JDK binds and listens in one call, so the mode is set just after, not before, listen); the
     * backlog is 511.
     */
    public static ListenResult unixListen(String path, boolean removeExisting, long mode) {
        ListenResult r = new ListenResult();
        r.isUnix = true;
        int e = NetAddr.checkUnixPath(path);
        if (e != 0) {
            return listenFailure(r, e, path);
        }
        Path p = Path.of(path);
        if (Files.exists(p, LinkOption.NOFOLLOW_LINKS)) {
            if (!removeExisting || !isSocket(p)) {
                return listenFailure(r, Errno.EADDRINUSE, path);
            }
            try {
                Files.deleteIfExists(p);
            } catch (IOException ex) {
                return listenFailure(r, Errno.errnoOf(ex), path);
            }
        }
        try {
            r.channel = ServerSocketChannel.open(StandardProtocolFamily.UNIX);
        } catch (IOException | RuntimeException ex) {
            return listenFailure(r, Errno.errnoOf(ex), path);
        }
        try {
            r.channel.bind(UnixDomainSocketAddress.of(path), 511);
        } catch (IOException | RuntimeException ex) {
            return listenFailure(r, Errno.errnoOf(ex, Errno.EADDRINUSE), path);
        }
        r.createdPath = path;
        UnixPeers.listenerBound(path);
        if (mode >= 0) {
            try {
                Files.setPosixFilePermissions(p, permissions(mode & 07777));
            } catch (IOException | RuntimeException ex) {
                return listenFailure(r, Errno.errnoOf(ex), path);
            }
        }
        r.bound = new SocketEvent.Endpoint(1, path, 0);
        return r;
    }

    private static boolean isSocket(Path p) {
        try {
            Object mode = Files.getAttribute(p, "unix:mode", LinkOption.NOFOLLOW_LINKS);
            return mode instanceof Integer m && (m & 0170000) == 0140000;
        } catch (IOException | RuntimeException e) {
            return false;
        }
    }

    private static Set<PosixFilePermission> permissions(long mode) {
        Set<PosixFilePermission> s = EnumSet.noneOf(PosixFilePermission.class);
        PosixFilePermission[] order = {
            PosixFilePermission.OTHERS_EXECUTE, PosixFilePermission.OTHERS_WRITE, PosixFilePermission.OTHERS_READ,
            PosixFilePermission.GROUP_EXECUTE, PosixFilePermission.GROUP_WRITE, PosixFilePermission.GROUP_READ,
            PosixFilePermission.OWNER_EXECUTE, PosixFilePermission.OWNER_WRITE, PosixFilePermission.OWNER_READ,
        };
        for (int i = 0; i < 9; i++) {
            if ((mode & (1L << i)) != 0) {
                s.add(order[i]);
            }
        }
        return s;
    }

    // --- UDP bind -----------------------------------------------------------------------------------------------

    /** The outcome of a UDP bind ({@code UdpBindResult}). */
    public static final class BindResult {
        public DatagramChannel channel;
        public boolean isV6;
        public SocketEvent.Endpoint bound = SocketEvent.Endpoint.NONE;
        public String code = "", message = "";

        /** Closes the channel of a result nobody takes. */
        public void discard() {
            if (channel != null) {
                try {
                    channel.close();
                } catch (IOException e) {
                    // ignored
                }
                channel = null;
            }
        }
    }

    private static BindResult bindFailure(BindResult r, int err, String what) {
        r.discard();
        r.code = Errno.name(err);
        r.message = "bind " + r.code + " " + what;
        return r;
    }

    /**
     * {@code udpBindOn}: a UDP socket bound to {@code address}:{@code port}; SO_REUSEADDR when asked, SO_BROADCAST
     * when asked (its failure fails the bind), send and receive buffers raised to 64 KiB. IPV6_V6ONLY cannot be set
     * on the JVM (see {@link #tcpListen}).
     */
    public static BindResult udpBind(String address, long port, boolean reuseAddress, boolean broadcast,
            boolean ipv6Only) {
        String what = address + ":" + port;
        BindResult r = new BindResult();
        NetAddr.Inet in = NetAddr.parse(address, port);
        if (in == null) {
            return bindFailure(r, Errno.EINVAL, what);
        }
        r.isV6 = in.v6();
        try {
            r.channel = DatagramChannel.open(in.v6() ? StandardProtocolFamily.INET6 : StandardProtocolFamily.INET);
            if (reuseAddress) {
                r.channel.setOption(StandardSocketOptions.SO_REUSEADDR, true);
            }
        } catch (IOException | RuntimeException e) {
            return bindFailure(r, Errno.errnoOf(e), what);
        }
        if (broadcast) {
            try {
                r.channel.setOption(StandardSocketOptions.SO_BROADCAST, true);
            } catch (IOException | RuntimeException e) {
                return bindFailure(r, Errno.errnoOf(e), what);
            }
        }
        for (java.net.SocketOption<Integer> opt : List.of(StandardSocketOptions.SO_SNDBUF,
                StandardSocketOptions.SO_RCVBUF)) {
            try {
                if (r.channel.getOption(opt) < UdpHandler.MAX_DATAGRAM) {
                    r.channel.setOption(opt, UdpHandler.MAX_DATAGRAM);
                }
            } catch (IOException | RuntimeException e) {
                // ignored, as natively
            }
        }
        try {
            r.channel.bind(in.socketAddress());
        } catch (IOException | RuntimeException e) {
            return bindFailure(r, Errno.errnoOf(e, Errno.EADDRINUSE), what);
        }
        try {
            InetSocketAddress b = (InetSocketAddress) r.channel.getLocalAddress();
            r.bound = new SocketEvent.Endpoint(0, NetAddr.format(b.getAddress(), r.isV6), b.getPort());
        } catch (IOException | RuntimeException e) {
            r.bound = new SocketEvent.Endpoint(0, address, port);
        }
        return r;
    }
}
