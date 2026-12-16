package eco.kernel.system.io.net;

/**
 * A result the reactor hands to the eco thread (SocketEvents.hpp {@code SocketEvent}): plain data and Java objects
 * only, never an Elm value. Which fields mean something depends on {@link #kind}.
 */
public final class SocketEvent {
    /** The kinds of event and who dispatches them (SocketEvents.hpp:30-60). */
    public enum Kind {
        /** A client connect finished: {@link #token}, and {@link #conn} or {@link #failed} with code and message. */
        CONNECTED,
        /** A listener ({@link #ownerId}) accepted {@link #conn}. */
        ACCEPTED,
        /** An operation parked under {@link #token} finished, or {@link #failed}. */
        OP_DONE,
        /** Listener {@link #ownerId} has closed its socket. */
        LISTENER_CLOSED,
        /** UDP socket {@link #ownerId} received {@link #data} from {@link #remote}. */
        DATAGRAM,
        /** UDP socket {@link #ownerId} has closed. */
        UDP_CLOSED
    }

    public Kind kind;
    public long token;
    public long ownerId;
    public Conn conn;
    public boolean failed;
    public String code = "";
    public String message = "";
    public Endpoint local = Endpoint.NONE;
    public Endpoint remote = Endpoint.NONE;
    public Cred cred;
    public TlsInfo tls;
    public boolean isUnix;
    public byte[] data;

    public SocketEvent(Kind kind) {
        this.kind = kind;
    }

    /** An endpoint as the kernels report it, {@code ( kind, text, port )}: kind 0 IP, 1 Unix (SocketEvents.hpp). */
    public record Endpoint(int kind, String text, long port) {
        public static final Endpoint NONE = new Endpoint(0, "", 0);
    }

    /** Unix peer credentials (SO_PEERCRED). */
    public record Cred(long pid, long uid, long gid) {}

    /** What a TLS handshake negotiated: OpenSSL's version and cipher names, the ALPN protocol or "". */
    public record TlsInfo(String protocol, String alpn, String cipher) {}
}
