package eco.kernel.system.io.ws;

/**
 * The WebSocket end of one HTTP/2 stream that carries a WebSocket (RFC 8441; {@code H2StreamPort},
 * system-kernel/src/eco-system/WebSocket/H2StreamPort.hpp), as the stream's owner sees it. Made by the
 * WebSocket kernels and handed to {@link H2PendingUpgrade#accept}; the owner binds it and then reports what
 * arrives on the stream. Every method may be called from any thread (the port serialises onto the WebSocket
 * thread), in the order the events happened.
 */
public interface H2StreamPort {
    /** The HTTP/2 error code CANCEL. */
    int CANCEL = 0x8;

    /**
     * Binds the stream: {@code tunnel} (null: the stream is already gone) and {@code buffered}, the DATA received
     * before this call and not yet consumed (credited only as the codec takes it, through the tunnel).
     */
    void bind(H2Tunnel tunnel, byte[] buffered);

    /** DATA received on the stream. */
    void streamData(byte[] bytes);

    /** The peer's END_STREAM. */
    void streamEnd();

    /** The stream has closed, for HTTP/2 error code {@code code} (0: closed normally); no tunnel call follows. */
    void streamReset(int code);

    /** Queued bytes have been framed (the tunnel's queue shrank). */
    void streamWritable();
}
