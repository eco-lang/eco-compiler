package eco.kernel.system.io.net;

/**
 * What runs over an open {@link Conn} and decides what its bytes mean ({@code ConnProtocol},
 * system-kernel/src/eco-system/Socket/Conn.hpp:150-200). The {@link FaceProtocol} is every connection's first
 * protocol; an HTTP server or a WebSocket takes a connection over with {@link Conn#setProtocol}.
 *
 * <p>Every method is called on the reactor thread, never touches Elm values, and may call any {@link Conn} method:
 * IO it asks for ({@code write}, {@code shutdownWrite}, {@code updateInterest}, {@code closeGraceful}) runs after the
 * callback returns, so a callback never runs inside a second read of the same connection; {@code abort},
 * {@code cancelWrites} and {@code setProtocol} take effect at once.
 */
public interface ConnProtocol {
    /**
     * The connection is open: called when a client connection reporting through a {@link SocketEvent} completes its
     * handshake, and by {@link Conn#setProtocol} on an open connection, before any leftover bytes.
     */
    default void onOpen(Conn c) {}

    /**
     * Plaintext read from the transport, only while {@link #wantsRead} is true (or a hand-off's leftover bytes).
     * {@code buf} is valid only until the call returns: copy what is kept.
     */
    void onData(Conn c, byte[] buf, int off, int len);

    /** The peer's end of input; at most once, and no data follows. */
    void onEof(Conn c);

    /**
     * A failure with errno {@code err}: {@code code} is {@code "read <CODE>"} for a failed read (reading is over) or
     * {@code "write <CODE>"} for a failed write or flush (writing is over; the queued writes were already failed).
     */
    void onError(Conn c, int err, String code);

    /** {@link Conn#outbound} fell below {@link Conn#LOW_WATERMARK} after reaching it. */
    default void onWritable(Conn c) {}

    /** The deadline set with {@link Conn#setDeadline} for {@code timerId} has passed (open connections only). */
    default void onTimer(Conn c, int timerId) {}

    /** The connection is being torn down now ({@link Conn#abort}): fail everything pending; no IO from here. */
    void onCloseAll(Conn c);

    /** Whether the protocol wants data now: the connection reads only while this is true. */
    boolean wantsRead();
}
