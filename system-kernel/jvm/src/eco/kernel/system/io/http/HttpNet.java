package eco.kernel.system.io.http;

import eco.kernel.system.io.net.Conn;
import eco.kernel.system.io.net.NetReactor;
import eco.kernel.system.io.net.SocketEvent;

/** Small helpers over the shared sockets layer ({@code eco.kernel.system.io.net}) used by the HTTP protocols. */
final class HttpNet {
    private HttpNet() {}

    /** The reactor's monotonic clock. */
    static long now() {
        return NetReactor.instance().nowMs();
    }

    /** {@code ms} milliseconds from now, or 0 (no deadline) when {@code ms} is 0 or less (Http1.cpp {@code after}). */
    static long after(long ms) {
        return ms > 0 ? now() + ms : 0;
    }

    /** The peer's endpoint ({@code Conn::describe}). */
    static SocketEvent.Endpoint remote(Conn c) {
        SocketEvent ev = new SocketEvent(SocketEvent.Kind.ACCEPTED);
        c.describe(ev, "");
        return ev.remote;
    }

    /** Local and peer endpoints. */
    static SocketEvent.Endpoint[] endpoints(Conn c) {
        SocketEvent ev = new SocketEvent(SocketEvent.Kind.ACCEPTED);
        c.describe(ev, "");
        return new SocketEvent.Endpoint[] {ev.local, ev.remote};
    }

    /** The ALPN protocol the TLS handshake chose, or "" (no TLS or no ALPN). */
    static String alpn(Conn c) {
        SocketEvent.TlsInfo t = c.tlsInfo();
        return t == null || t.alpn() == null ? "" : t.alpn();
    }

    /** Whether the connection is open (handshake done, not closing). */
    static boolean isOpen(Conn c) {
        return c.phase() == Conn.Phase.OPEN && !c.aborted() && !c.closing();
    }
}
