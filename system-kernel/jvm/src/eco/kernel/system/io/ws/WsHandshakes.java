package eco.kernel.system.io.ws;

import eco.runtime.platform.EventLoop;
import java.util.List;

/**
 * The entry points through which the HTTP server hands an upgrade request to the WebSocket kernels
 * (system-kernel/src/eco-system/HttpServer/HttpUpgrade.cpp, {@code wsTablesAddServerHandshake},
 * {@code wsTablesAddServerH2Handshake}). Each registers a server handshake in the WebSocket tables, in the id
 * space of {@code dial} and {@code readUpgrade}, so that {@code WebSocket.open}, {@code reject} and
 * {@code abandon} answer it. Eco thread only.
 */
public final class WsHandshakes {
    private WsHandshakes() {}

    /**
     * Registers an HTTP/1.1 upgrade: {@code conn} has stopped being parsed as HTTP, {@code leftover} holds the bytes
     * read past the request head, and {@code peerHold} (the request's delivery hold) now belongs to the handshake:
     * it is released when the handshake is answered or dropped, or when the connection goes while it waits (the
     * WebSocket side watches the connection). With {@code conn} null the connection is already gone: a later
     * {@code open} fails ECONNRESET "socket closed". Returns the handshake id.
     */
    public static long addServerHandshake(WsTransport conn, byte[] leftover, EventLoop.Hold peerHold) {
        return WsTables.addServerHandshake(conn, leftover, peerHold);
    }

    /** Registers an HTTP/2 extended CONNECT awaiting its answer; {@code peerHold} as above. Returns the id. */
    public static long addServerH2Handshake(H2PendingUpgrade up, EventLoop.Hold peerHold) {
        return WsTables.addServerH2Handshake(up, peerHold);
    }

    /**
     * The Elm value {@code ( hsId, ( method, target, version ), ( headers, isH2, remote ) )} that
     * {@code Http.Server.upgradeRequest}'s Task succeeds with ({@code upgradeResult}, HttpUpgrade.cpp:150-166):
     * headers as {@code List ( String, List String )}, one element per {@code {name, value}} pair, and remote as
     * {@code ( Int, String, Int )}. Java strings are used as given. Not wrapped in a Task.
     */
    public static Object upgradeResult(long hsId, String method, String target, String version, List<String[]> headers,
            boolean isH2, WsEndpoint remote) {
        return WsTables.upgradeResult(hsId, method, target, version, headers, isH2, remote);
    }
}
