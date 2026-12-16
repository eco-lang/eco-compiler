package eco.kernel.system.io.net;

import eco.kernel.system.io.Errno;
import java.io.IOException;
import java.net.Inet4Address;
import java.net.Inet6Address;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.NetworkInterface;
import java.net.SocketAddress;
import java.net.SocketException;
import java.nio.ByteBuffer;
import java.nio.channels.DatagramChannel;
import java.nio.channels.MembershipKey;
import java.util.ArrayDeque;
import java.util.Enumeration;
import java.util.HashMap;
import java.util.Map;

/**
 * The reactor side of one bound UDP socket (a port of {@code UdpHandler}, system-kernel/src/eco-system/Socket/
 * Udp.cpp:40-250): it reads datagrams only while there is demand (credit per parked receive, unlimited while
 * subscribed), sends in order, and changes multicast membership. It reports everything as {@link SocketEvent}s:
 * DATAGRAM per datagram, OP_DONE per send or membership change, one UDP_CLOSED. Reactor thread, except the
 * constructor.
 */
public final class UdpHandler extends NetReactor.Handler {
    /** The receive buffer; a longer datagram is dropped. */
    public static final int MAX_DATAGRAM = 65536;
    /** The pause in reading after an unexpected receive error. */
    public static final long BACKOFF_MS = 100;

    private DatagramChannel ch;
    private final long socketId;
    private final boolean isV6;
    private long credit;
    private boolean unlimited;
    private boolean backoff;
    private boolean closed;

    private record SendReq(long token, InetSocketAddress to, byte[] data, String what) {}

    private final ArrayDeque<SendReq> sendQ = new ArrayDeque<>();
    private final ByteBuffer buf = ByteBuffer.allocate(MAX_DATAGRAM + 1);
    /** Memberships joined, by "group|interface index": the JDK's handle for each. */
    private final Map<String, MembershipKey> memberships = new HashMap<>();

    /** The handler of {@code ch}, bound and owned from now on; {@code isV6} says whether it is an IPv6 socket. */
    public UdpHandler(DatagramChannel ch, long socketId, boolean isV6) {
        this.ch = ch;
        this.socketId = socketId;
        this.isV6 = isV6;
    }

    private static NetReactor reactor() {
        return NetReactor.instance();
    }

    /** Registers with the reactor. */
    public void start() {
        if (closed || isRegistered()) {
            return;
        }
        if (!reactor().add(this, ch)) {
            return;
        }
        updateInterest();
    }

    private boolean canReceive() {
        return !closed && !backoff && (unlimited || credit > 0);
    }

    private void updateInterest() {
        if (!isRegistered() || closed) {
            return;
        }
        int e = reactor().setInterest(this, canReceive(), !sendQ.isEmpty());
        if (e != 0 && !backoff) {
            backoff = true;
            reactor().setTimer(this, reactor().nowMs() + BACKOFF_MS);
        }
    }

    /** Adds {@code n} to the credit, never below 0. */
    public void addCredit(long n) {
        if (closed) {
            return;
        }
        credit = Math.max(0, credit + n);
        updateInterest();
    }

    /** Receives whatever the credit while on. */
    public void setUnlimited(boolean on) {
        if (closed) {
            return;
        }
        unlimited = on;
        updateInterest();
    }

    private void postOpDone(long token, int err, String syscall, String what) {
        SocketEvent ev = new SocketEvent(SocketEvent.Kind.OP_DONE);
        ev.token = token;
        if (err != 0) {
            ev.failed = true;
            ev.code = Errno.name(err);
            ev.message = syscall + " " + ev.code + (what.isEmpty() ? "" : " " + what);
        }
        SocketEvents.post(ev);
    }

    private void receiveLoop() {
        while (canReceive()) {
            buf.clear();
            SocketAddress from;
            try {
                from = ch.receive(buf);
            } catch (IOException e) {
                int err = Errno.errnoOf(e);
                if (err == Errno.EINTR || err == Errno.ECONNREFUSED || err == Errno.ECONNRESET
                        || err == Errno.EHOSTUNREACH || err == Errno.ENETUNREACH) {
                    continue;
                }
                backoff = true;
                reactor().setTimer(this, reactor().nowMs() + BACKOFF_MS);
                return;
            }
            if (from == null) {
                return;
            }
            if (buf.position() > MAX_DATAGRAM) {
                continue; // longer than the buffer: dropped
            }
            SocketEvent ev = new SocketEvent(SocketEvent.Kind.DATAGRAM);
            ev.ownerId = socketId;
            if (from instanceof InetSocketAddress isa && isa.getAddress() != null) {
                ev.remote = new SocketEvent.Endpoint(0, NetAddr.format(isa.getAddress(), isV6), isa.getPort());
            } else {
                ev.remote = new SocketEvent.Endpoint(0, isV6 ? "::" : "0.0.0.0", 0);
            }
            ev.data = java.util.Arrays.copyOf(buf.array(), buf.position());
            if (credit > 0) {
                credit--;
            }
            SocketEvents.post(ev);
        }
    }

    private void serviceSends() {
        while (!sendQ.isEmpty()) {
            SendReq r = sendQ.peekFirst();
            int n;
            try {
                n = ch.send(ByteBuffer.wrap(r.data()), r.to());
            } catch (IOException | RuntimeException e) {
                postOpDone(r.token(), Errno.errnoOf(e), "send", r.what());
                sendQ.pollFirst();
                continue;
            }
            if (n == 0 && r.data().length > 0) {
                return; // the socket's buffer is full: wait for writability
            }
            postOpDone(r.token(), 0, "send", r.what());
            sendQ.pollFirst();
        }
    }

    /** Sends {@code data} as one datagram to {@code address}:{@code port} after the sends queued before it. */
    public void send(long token, String address, long port, byte[] data) {
        String what = address + ":" + port;
        if (closed) {
            postOpDone(token, Errno.ECANCELED, "send", what);
            return;
        }
        NetAddr.Inet in = NetAddr.parse(address, port);
        int e = 0;
        if (in == null) {
            e = Errno.EINVAL;
        } else if (in.v6() && !isV6) {
            e = Errno.EAFNOSUPPORT;
        }
        if (e != 0) {
            postOpDone(token, e, "send", what);
            return;
        }
        boolean idle = sendQ.isEmpty();
        sendQ.add(new SendReq(token, in.socketAddress(), data, what));
        if (idle) {
            serviceSends();
        }
        updateInterest();
    }

    /**
     * Joins or leaves the multicast {@code group} on the interface {@code iface} names (an address of the group's
     * family; for IPv6 only its scope is used), or the system's choice when empty.
     */
    public void membership(long token, boolean join, String group, String iface) {
        String syscall = join ? "addMembership" : "dropMembership";
        if (closed) {
            postOpDone(token, Errno.ECANCELED, syscall, "");
            return;
        }
        postOpDone(token, changeMembership(join, group, iface), syscall, "");
    }

    private int changeMembership(boolean join, String group, String iface) {
        NetAddr.Inet g = NetAddr.parse(group, 0);
        if (g == null) {
            return Errno.EINVAL;
        }
        NetworkInterface ni;
        try {
            if (!g.v6()) {
                if (iface.isEmpty()) {
                    ni = defaultMulticastInterface(false);
                } else {
                    byte[] a = NetAddr.parseIPv4(iface);
                    if (a == null) {
                        return Errno.EINVAL;
                    }
                    ni = NetworkInterface.getByInetAddress(InetAddress.getByAddress(a));
                    if (ni == null) {
                        return Errno.ENODEV;
                    }
                }
            } else {
                int index = ((Inet6Address) g.address()).getScopeId();
                if (!iface.isEmpty()) {
                    NetAddr.Inet i = NetAddr.parse(iface, 0);
                    if (i == null || !i.v6()) {
                        return Errno.EINVAL;
                    }
                    index = ((Inet6Address) i.address()).getScopeId();
                }
                ni = index != 0 ? NetworkInterface.getByIndex(index) : defaultMulticastInterface(true);
                if (ni == null) {
                    return Errno.ENODEV;
                }
            }
        } catch (IOException e) {
            return Errno.errnoOf(e);
        }
        String key = Integer.toString(ni.getIndex()) + "|" + g.address().getHostAddress();
        MembershipKey mk = memberships.get(key);
        if (mk != null && !mk.isValid()) {
            memberships.remove(key);
            mk = null;
        }
        if (join) {
            if (mk != null) {
                return Errno.EADDRINUSE; // IP_ADD_MEMBERSHIP of a group already joined
            }
            try {
                InetAddress groupAddr = g.address();
                if (!isV6 && groupAddr instanceof Inet6Address) {
                    return Errno.EINVAL;
                }
                memberships.put(key, ch.join(groupAddr, ni));
                return 0;
            } catch (IOException | RuntimeException e) {
                return e instanceof IllegalArgumentException ? Errno.EINVAL : Errno.errnoOf(e);
            }
        }
        if (mk == null) {
            return Errno.EADDRNOTAVAIL; // IP_DROP_MEMBERSHIP of a group not joined
        }
        mk.drop();
        memberships.remove(key);
        return 0;
    }

    /**
     * The interface the system picks for a membership without one (INADDR_ANY / index 0): the first interface that is
     * up, supports multicast, is not a loopback and has an address of the family; else the loopback.
     */
    private static NetworkInterface defaultMulticastInterface(boolean v6) throws SocketException {
        NetworkInterface loopback = null;
        Enumeration<NetworkInterface> all = NetworkInterface.getNetworkInterfaces();
        while (all != null && all.hasMoreElements()) {
            NetworkInterface ni = all.nextElement();
            if (!ni.isUp()) {
                continue;
            }
            boolean hasFamily = false;
            for (Enumeration<InetAddress> as = ni.getInetAddresses(); as.hasMoreElements();) {
                InetAddress a = as.nextElement();
                if (v6 ? a instanceof Inet6Address : a instanceof Inet4Address) {
                    hasFamily = true;
                }
            }
            if (!hasFamily) {
                continue;
            }
            if (ni.isLoopback()) {
                loopback = ni;
                continue;
            }
            if (ni.supportsMulticast()) {
                return ni;
            }
        }
        return loopback;
    }

    /** Fails the queued sends, closes the socket and posts UDP_CLOSED once the port is free. */
    public void close() {
        if (closed) {
            return;
        }
        closed = true;
        ArrayDeque<SendReq> q = new ArrayDeque<>(sendQ);
        sendQ.clear();
        for (SendReq r : q) {
            postOpDone(r.token(), Errno.ECANCELED, "send", r.what());
        }
        if (isRegistered()) {
            reactor().remove(this);
        }
        try {
            ch.close();
        } catch (IOException e) {
            // ignored
        }
        SocketEvent ev = new SocketEvent(SocketEvent.Kind.UDP_CLOSED);
        ev.ownerId = socketId;
        reactor().afterDeregister(() -> SocketEvents.post(ev));
    }

    @Override
    public void onReady(boolean readable, boolean writable, boolean error) {
        if (closed) {
            return;
        }
        if (writable || error) {
            serviceSends();
        }
        if (readable || error) {
            receiveLoop();
        }
        updateInterest();
    }

    @Override
    public void onTimer() {
        if (closed) {
            return;
        }
        backoff = false;
        updateInterest();
    }

    @Override
    public void onCloseAll() {
        close();
    }
}
