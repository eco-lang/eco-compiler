package eco.kernel.system;

import eco.kernel.system.io.net.SocketKernels;

/**
 * {@code Eco.Kernel.Tls}: TLS client connections, TLS listeners and the details of a handshake, the kernels of
 * {@code Socket.Tls} (system-kernel/src/eco-system/Tls/TlsExports.cpp), over JSSE. Eco thread.
 */
public final class Tls {
    private Tls() {}

    /** {@code connect : ( String, Int, Int ) -> ( Bool, Int ) -> ( String, ( Int, String ), List String ) -> Task FErr ConnT}. */
    public static Object connect(Object target, Object settings, Object tls) {
        return SocketKernels.tlsConnect(target, settings, tls);
    }

    /** {@code listen : ( String, Int ) -> ( Int, Bool ) -> ( String, String, List String ) -> Task FErr ListenT}. */
    public static Object listen(Object target, Object settings, Object tls) {
        return SocketKernels.tlsListen(target, settings, tls);
    }

    /** {@code info : Int -> Task FErr ( String, Maybe String, String )}. */
    public static Object info(long connId) {
        return SocketKernels.tlsInfo(connId);
    }
}
