package eco.kernel.system.io.ws;

import java.util.List;

/**
 * How the WebSocket kernels reach the sockets layer: client connects (with the TLS client settings) for
 * {@code dial}, and the take-over of an accepted {@code Socket.Connection} for {@code readUpgrade}. The kernel class
 * ({@code eco.kernel.system.WebSocket}) installs the sockets layer's implementations; the defaults are this package's
 * own JDK-socket ones ({@link WsTls}) and "no such connection", which the self-tests use.
 */
public final class WsNet {
    private WsNet() {}

    /** A connect result receiver. Any thread. */
    public interface ConnectCallback {
        void ok(WsTransport t);

        void fail(String code, String message);
    }

    /** Starts client connects. */
    public interface Connector {
        /**
         * Builds the TLS client settings ({@code buildTlsClientConfig}); blocking, called on a service thread.
         * Throws a {@link WsTls.Failure} with the TLS error's code and message.
         */
        Object tlsClient(long mode, String pem, String serverName, List<String> alpn) throws WsTls.Failure;

        /** Connects (and runs TLS when {@code tls} is not null); returns the cancel action. Any thread. */
        Runnable connect(String address, long port, long timeoutMs, Object tls, ConnectCallback cb);
    }

    /** The result of a take-over. */
    public sealed interface TakeOver permits Gone, Taken, Busy, Ok {}

    public record Gone() implements TakeOver {}

    public record Taken() implements TakeOver {}

    public record Busy() implements TakeOver {}

    public record Ok(WsTransport transport, byte[] bufferedReadAhead) implements TakeOver {}

    /** Takes over an accepted connection by its Socket id (eco thread). */
    public interface TakeOverFn {
        TakeOver takeOver(long connId, String detachReason);
    }

    /** The JDK default: blocking connect on a virtual thread. */
    public static final Connector JDK = new Connector() {
        @Override
        public Object tlsClient(long mode, String pem, String serverName, List<String> alpn) throws WsTls.Failure {
            return WsTls.build(mode, pem, serverName, alpn);
        }

        @Override
        public Runnable connect(String address, long port, long timeoutMs, Object tls, ConnectCallback cb) {
            Thread t = Thread.ofVirtual().name("eco-ws-dial").start(() -> {
                WsTransport tr;
                try {
                    tr = WsTls.connect(address, port, timeoutMs, (WsTls.ClientConfig) tls);
                } catch (WsTls.Failure e) {
                    cb.fail(e.code, e.getMessage());
                    return;
                }
                cb.ok(tr);
            });
            return t::interrupt;
        }
    };

    private static volatile Connector connector = JDK;
    private static volatile TakeOverFn takeOver = (id, reason) -> new Gone();

    public static Connector connector() {
        return connector;
    }

    public static void setConnector(Connector c) {
        connector = c;
    }

    public static TakeOverFn takeOver() {
        return takeOver;
    }

    public static void setTakeOver(TakeOverFn f) {
        takeOver = f;
    }
}
