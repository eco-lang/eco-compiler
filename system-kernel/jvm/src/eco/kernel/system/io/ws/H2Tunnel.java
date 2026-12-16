package eco.kernel.system.io.ws;

/**
 * The HTTP/2 stream an {@link H2StreamPort} runs on, as the port sees it ({@code H2Tunnel},
 * system-kernel/src/eco-system/WebSocket/H2StreamPort.hpp): implemented by whatever owns the stream (the HTTP
 * server for an accepted extended CONNECT, {@link Http2Client} for a dial). Called from any thread; the owner
 * serialises onto its own thread. No call is made on it once the port has been told {@code streamReset}.
 */
public interface H2Tunnel {
    /** Queues {@code bytes} as DATA after earlier ones; false (nothing queued) when the stream or our side ended. */
    boolean tunnelWrite(byte[] bytes);

    /** Bytes queued by {@link #tunnelWrite} and not yet framed. */
    long tunnelQueued();

    /** The codec took {@code n} more received bytes: credit the stream's flow-control window by {@code n}. */
    void tunnelConsume(long n);

    /** Ends our side (END_STREAM) after the queued bytes. */
    void tunnelEnd();

    /** Resets the stream with RST_STREAM and the HTTP/2 error code {@code code}. */
    void tunnelReset(int code);
}
