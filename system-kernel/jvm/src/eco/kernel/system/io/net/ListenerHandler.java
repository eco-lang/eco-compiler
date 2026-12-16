package eco.kernel.system.io.net;

import eco.kernel.system.io.Errno;
import java.io.IOException;
import java.nio.channels.ServerSocketChannel;
import java.nio.channels.SocketChannel;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.function.Function;

/**
 * A listening stream socket (TCP or Unix) on the reactor that accepts only as many connections as it has been asked
 * for (a port of {@code ListenerHandler}, system-kernel/src/eco-system/Socket/Listener.cpp; contract in
 * Listener.hpp:1-40).
 *
 * <p>Credit is the number of connections still wanted ({@link #addCredit}); {@link #setUnlimited} wants every one.
 * A credit is reserved by an accept and given back if the handshake fails. At most {@link #MAX_HANDSHAKES} are in
 * their handshake at once. A connection whose handshake succeeds is posted as an {@link SocketEvent.Kind#ACCEPTED}
 * event, or, in callback mode ({@link #setCallbackMode}), given a protocol on the reactor thread and kept there.
 * Closing aborts the handshaking connections, closes the channel, unlinks an owned Unix path, and only then posts
 * {@link SocketEvent.Kind#LISTENER_CLOSED} (not in callback mode). Reactor thread, except the constructor and
 * {@link #setCallbackMode} (before {@link #start}).
 */
public final class ListenerHandler extends NetReactor.Handler {
    /** Connections in their handshake at once, per listener. */
    public static final int MAX_HANDSHAKES = 64;
    /** How long a handshake through a transport factory may take. */
    public static final long HANDSHAKE_TIMEOUT_MS = 120000;
    /** The pause in accepting after a failed accept. */
    public static final long BACKOFF_MS = 100;

    private ServerSocketChannel ch;
    private final long listenerId;
    private final boolean isUnix;
    private final boolean isV6;
    private final String unixPath;
    private boolean ownsPath;
    private final Transport.Factory factory;

    private long credit;
    private boolean unlimited;
    private boolean backoff;
    private boolean closed;
    private Function<Conn, ConnProtocol> protocolFactory;
    private long maxConnections = -1;
    private long open;

    private record Handshake(Conn conn, boolean reserved) {}

    private final List<Handshake> handshaking = new ArrayList<>();

    /**
     * A listener over the bound, listening {@code ch}, which it owns, known to the tables as {@code listenerId};
     * {@code unixPath} is its path ("" for TCP), unlinked on close when {@code ownsPath}; {@code factory} (null for
     * plain) builds each accepted connection's transport.
     */
    public ListenerHandler(ServerSocketChannel ch, long listenerId, boolean isUnix, boolean isV6, String unixPath,
            boolean ownsPath, Transport.Factory factory) {
        this.ch = ch;
        this.listenerId = listenerId;
        this.isUnix = isUnix;
        this.isV6 = isV6;
        this.unixPath = unixPath;
        this.ownsPath = ownsPath;
        this.factory = factory;
    }

    private static NetReactor reactor() {
        return NetReactor.instance();
    }

    /** Registers with the reactor and watches for what demand allows. */
    public void start() {
        if (closed || isRegistered()) {
            return;
        }
        if (!reactor().add(this, ch)) {
            return;
        }
        updateInterest();
    }

    /**
     * Callback mode (the HTTP server's): every handshaken connection gets {@code factory}'s protocol and stays on the
     * reactor; while {@code maxConnections} is not negative, accepts only while fewer accepted connections are open.
     * Before {@link #start}.
     */
    public void setCallbackMode(Function<Conn, ConnProtocol> factory, long maxConnections) {
        protocolFactory = factory;
        this.maxConnections = maxConnections;
    }

    private boolean canAccept() {
        if (closed || backoff || handshaking.size() >= MAX_HANDSHAKES) {
            return false;
        }
        if (protocolFactory != null) {
            return maxConnections < 0 || open < maxConnections;
        }
        return unlimited || credit > 0;
    }

    private void connClosed() {
        if (open > 0) {
            open--;
        }
        updateInterest();
    }

    private void updateInterest() {
        if (!isRegistered() || closed) {
            return;
        }
        int e = reactor().setInterest(this, canAccept(), false);
        if (e != 0 && !backoff) {
            backoff = true;
            reactor().setTimer(this, reactor().nowMs() + BACKOFF_MS);
        }
    }

    /** Adds {@code n} (may be negative) to the credit, never below 0. */
    public void addCredit(long n) {
        if (closed) {
            return;
        }
        credit = Math.max(0, credit + n);
        updateInterest();
    }

    /** Accepts every connection while on (a subscribed listener). */
    public void setUnlimited(boolean on) {
        if (closed) {
            return;
        }
        unlimited = on;
        updateInterest();
    }

    private void acceptLoop() {
        while (canAccept()) {
            SocketChannel cch;
            try {
                cch = ch.accept();
            } catch (IOException e) {
                int err = Errno.errnoOf(e);
                if (err == Errno.ECONNABORTED || err == Errno.EINTR || err == 71) {
                    continue;
                }
                backoff = true;
                reactor().setTimer(this, reactor().nowMs() + BACKOFF_MS);
                return;
            }
            if (cch == null) {
                return;
            }
            try {
                cch.configureBlocking(false);
            } catch (IOException e) {
                closeQuietly(cch);
                continue;
            }
            boolean reserved = false;
            if (protocolFactory == null && credit > 0) {
                credit--;
                reserved = true;
            }
            Transport t = factory != null ? factory.make(cch, true) : null;
            Conn c = Conn.makeAccepted(cch, isUnix, isV6, t);
            if (!c.register()) {
                if (reserved) {
                    credit++;
                }
                closeQuietly(cch);
                continue;
            }
            if (isUnix) {
                UnixPeers.accepted(c, unixPath);
            }
            handshaking.add(new Handshake(c, reserved));
            if (protocolFactory != null) {
                open++;
                c.addCloseHook(x -> connClosed());
            }
            long deadline = factory != null ? reactor().nowMs() + HANDSHAKE_TIMEOUT_MS : 0;
            c.beginServer(deadline, this::established);
        }
    }

    private void established(Conn c, boolean ok) {
        int at = -1;
        for (int i = 0; i < handshaking.size(); i++) {
            if (handshaking.get(i).conn() == c) {
                at = i;
                break;
            }
        }
        if (at < 0) {
            c.abort(false);
            return;
        }
        Handshake h = handshaking.remove(at);
        if (closed) {
            c.abort(false);
            return;
        }
        if (!ok) {
            if (h.reserved()) {
                credit++;
            }
            c.abort(false);
            updateInterest();
            return;
        }
        if (protocolFactory != null) {
            ConnProtocol p = protocolFactory.apply(c);
            if (p == null) {
                c.abort(false);
            } else {
                c.setProtocol(p, null);
            }
            updateInterest();
            return;
        }
        SocketEvent ev = new SocketEvent(SocketEvent.Kind.ACCEPTED);
        ev.ownerId = listenerId;
        ev.conn = h.conn();
        c.describe(ev, unixPath);
        SocketEvents.post(ev);
        updateInterest();
    }

    @Override
    public void onReady(boolean readable, boolean writable, boolean error) {
        if (closed) {
            return;
        }
        acceptLoop();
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

    /** Closes the listener and posts LISTENER_CLOSED once the address is free. */
    public void close() {
        closeNow(true);
    }

    @Override
    public void onCloseAll() {
        closeNow(true);
    }

    private void closeNow(boolean post) {
        if (!closed) {
            closed = true;
            List<Handshake> hs = new ArrayList<>(handshaking);
            handshaking.clear();
            for (Handshake h : hs) {
                h.conn().abort(false);
            }
            if (isRegistered()) {
                reactor().remove(this);
            }
            closeQuietly(ch);
            if (ownsPath && !unixPath.isEmpty()) {
                try {
                    Files.deleteIfExists(Path.of(unixPath));
                } catch (IOException | RuntimeException e) {
                    // ignored, as natively
                }
                UnixPeers.listenerClosed(unixPath);
            }
            ownsPath = false;
        }
        if (!post || protocolFactory != null) {
            return;
        }
        SocketEvent ev = new SocketEvent(SocketEvent.Kind.LISTENER_CLOSED);
        ev.ownerId = listenerId;
        reactor().afterDeregister(() -> SocketEvents.post(ev));
    }

    private static void closeQuietly(java.nio.channels.Channel c) {
        try {
            c.close();
        } catch (IOException e) {
            // ignored
        }
    }
}
