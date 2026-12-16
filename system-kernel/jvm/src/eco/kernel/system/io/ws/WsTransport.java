package eco.kernel.system.io.ws;

import java.util.function.IntConsumer;

/**
 * A byte connection (TCP or TLS) handed over to WebSocket code: the JVM counterpart of the native {@code Conn}
 * as the WebSocket protocols use it. The sockets layer ({@code eco.kernel.system.io.net}) and the HTTP server implement
 * it for their connections; {@link SocketTransport} is this package's own implementation over a
 * {@link java.net.Socket}. Every method may be called from any thread.
 */
public interface WsTransport {
    /** What the transport reports. Calls are serialised (one at a time) and in order, on any thread. */
    interface Receiver {
        /** Inbound bytes (the array is the receiver's). */
        void onData(byte[] b);

        /** The peer's end of input; no data follows. */
        void onEof();

        /** A read ({@code "read <CODE>"}) or write ({@code "write <CODE>"}) failure with its errno. */
        void onError(int errno, String reason);

        /** The transport is gone (closed after a graceful close, or aborted). Called once, last. */
        void onClosed();
    }

    /** Starts delivering inbound bytes to {@code r}. Called once. */
    void attach(Receiver r);

    /** Queues {@code bytes} after earlier writes; {@code done} gets 0 once they are taken, or an errno. */
    void write(byte[] bytes, IntConsumer done);

    /** Bytes queued and not yet written. */
    long outbound();

    /** Stops (true) or resumes (false) the delivery of inbound bytes. */
    void setReadPaused(boolean paused);

    /** Ends the write side after the queued writes, then closes; aborts after {@code drainMs}. */
    void closeGraceful(long drainMs);

    /** Closes at once. */
    void abort();

    WsEndpoint local();

    WsEndpoint remote();

    /** The ALPN protocol the TLS handshake chose, or "" (none, or not TLS). */
    String alpn();

    /** Whether the transport is TLS. */
    default boolean isTls() {
        return false;
    }

    /** TCP_NODELAY, where it applies. */
    default void setNoDelay(boolean on) {}
}
