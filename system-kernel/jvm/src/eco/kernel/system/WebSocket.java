package eco.kernel.system;

import eco.kernel.system.io.net.NetWsTransport;
import eco.kernel.system.io.net.TlsConfig;
import eco.kernel.system.io.ws.WsKernels;
import eco.kernel.system.io.ws.WsManager;
import eco.kernel.system.io.ws.WsNet;
import eco.kernel.system.io.ws.WsTls;
import eco.kernel.system.io.ws.WsTransport;
import java.util.List;

/**
 * The {@code Eco.Kernel.WebSocket} kernels of eco/system (system-kernel/src/eco-system/WebSocket/
 * WebSocketExports.cpp): symbol {@code Eco_Kernel_WebSocket_<name>} binds to {@code <name>} here, descriptors from the
 * MLIR declarations (i64 → long, everything else Object). The bodies are in {@code eco.kernel.system.io.ws}
 * ({@link WsKernels}); this class connects them to the sockets layer ({@code eco.kernel.system.io.net}: dials,
 * {@code Socket.Connection} take-over, the TLS client settings) and provides the "WebSocket" effect manager.
 */
public final class WebSocket {
    private WebSocket() {}

    static {
        WsNet.setConnector(new WsNet.Connector() {
            @Override
            public Object tlsClient(long mode, String pem, String serverName, List<String> alpn) throws WsTls.Failure {
                try {
                    return TlsConfig.client(mode, pem, serverName, alpn);
                } catch (TlsConfig.TlsError e) {
                    throw new WsTls.Failure(e.code, e.getMessage());
                }
            }

            @Override
            public Runnable connect(String address, long port, long timeoutMs, Object tls, WsNet.ConnectCallback cb) {
                NetWsTransport.Dial d = NetWsTransport.connect(address, port, timeoutMs, (TlsConfig.Client) tls,
                        new NetWsTransport.ConnectCallback() {
                            @Override
                            public void ok(WsTransport t) {
                                cb.ok(t);
                            }

                            @Override
                            public void fail(String code, String message) {
                                cb.fail(code, message);
                            }
                        });
                return d::cancel;
            }
        });
        WsNet.setTakeOver((connId, reason) -> {
            NetWsTransport.TakeOver t = NetWsTransport.takeOverForUpgrade(connId, reason);
            if (t instanceof NetWsTransport.Ok ok) {
                return new WsNet.Ok(ok.transport(), ok.bufferedReadAhead());
            }
            if (t instanceof NetWsTransport.Taken) {
                return new WsNet.Taken();
            }
            if (t instanceof NetWsTransport.Busy) {
                return new WsNet.Busy();
            }
            return new WsNet.Gone();
        });
        Managers.provide("WebSocket", WsManager::new);
    }

    /** {@code handshakeKey : Task Never ( String, String )}. */
    public static Object handshakeKey() {
        return WsKernels.handshakeKey();
    }

    /** {@code acceptFor : String -> String}. */
    public static Object acceptFor(Object key) {
        return WsKernels.acceptFor(key);
    }

    /** {@code dial : ( List String, Int, Int ) -> ( ( Bool, String ), ( Int, String ), ( Bool, Bool ) ) -> ...}. */
    public static Object dial(Object target, Object tls, Object request) {
        return WsKernels.dial(target, tls, request);
    }

    /** {@code readUpgrade : Int -> Int -> Task FErr UpgradeArg}. */
    public static Object readUpgrade(long connId, long timeoutMs) {
        return WsKernels.readUpgrade(connId, timeoutMs);
    }

    /** {@code open : Int -> ( Int, List ( String, String ) ) -> params -> fromWire -> toWire -> Task FErr OpenArg}. */
    public static Object open(long id, Object response, Object params, Object fromWire, Object toWire) {
        return WsKernels.open(id, response, params, fromWire, toWire);
    }

    /** {@code reject : Int -> ( Int, List ( String, String ), String ) -> Task Never ()}. */
    public static Object reject(long id, Object response) {
        return WsKernels.reject(id, response);
    }

    /** {@code abandon : Int -> Task Never ()}. */
    public static Object abandon(long id) {
        return WsKernels.abandon(id);
    }

    /** {@code close : Int -> Int -> String -> Task Never ()}. */
    public static Object close(long wsId, long code, Object reason) {
        return WsKernels.close(wsId, code, reason);
    }

    /** {@code closed : Int -> Task Never ( Int, String, Bool )}. */
    public static Object closed(long wsId) {
        return WsKernels.closed(wsId);
    }

    /** {@code ping : Int -> Task FErr Int}. */
    public static Object ping(long wsId) {
        return WsKernels.ping(wsId);
    }

    /** {@code openOutgoing : Int -> Int -> Task FErr Int}. */
    public static Object openOutgoing(long wsId, long kind) {
        return WsKernels.openOutgoing(wsId, kind);
    }
}
