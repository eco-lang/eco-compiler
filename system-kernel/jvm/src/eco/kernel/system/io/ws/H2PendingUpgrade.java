package eco.kernel.system.io.ws;

import java.util.List;

/**
 * An HTTP/2 extended CONNECT that a server has received and not yet answered, as the WebSocket kernels see it
 * ({@code H2PendingUpgrade}, system-kernel/src/eco-system/WebSocket/H2StreamPort.hpp:160-185). Implemented by
 * the HTTP server and registered with {@link WsHandshakes#addServerH2Handshake}. Called from the WebSocket thread
 * (any thread, as far as the implementation is concerned); exactly one of accept, reject or abandon answers it.
 */
public interface H2PendingUpgrade {
    /**
     * Writes the connection's local and remote endpoints to {@code localRemoteOut[0]} and {@code [1]}; false when
     * the stream or its connection is gone, or the stream is no longer a pending tunnel. May block briefly.
     */
    boolean describe(WsEndpoint[] localRemoteOut);

    /**
     * Answers the stream with {@code status} and {@code headers} ({@code {name, value}} pairs) without END_STREAM,
     * then binds it with {@link H2StreamPort#bind}; false (nothing sent, the port not bound) when the stream is
     * gone. May block briefly for the answer.
     */
    boolean accept(int status, List<String[]> headers, H2StreamPort port);

    /** Answers with a complete response; {@code done} runs once it is written, or at once when the stream is gone. */
    void reject(int status, List<String[]> headers, byte[] body, Runnable done);

    /** Drops the stream: RST_STREAM(CANCEL) while it still awaits its answer, otherwise nothing. */
    void abandon();
}
