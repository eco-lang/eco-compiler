package eco.kernel.system;

import eco.kernel.system.io.net.SocketKernels;
import eco.kernel.system.io.net.SocketManager;

/**
 * {@code Eco.Kernel.Socket}: stream sockets (TCP, Unix), name lookup and UDP, the kernels of {@code Socket},
 * {@code Socket.Tcp}, {@code Socket.Unix} and {@code Socket.Udp} (system-kernel/src/eco-system/Socket/
 * SocketExports.cpp, UdpExports.cpp). Each returns a Task; the work is in {@link SocketKernels} and the package
 * {@code eco.kernel.system.io.net}. Its static initialiser provides the managers of the homes "Socket" and "Socket.Udp"
 * (SocketManager.cpp, UdpManager.cpp). Eco thread.
 */
public final class Socket {
    private Socket() {}

    static {
        Managers.provide("Socket", SocketManager::newStreamManager);
        Managers.provide("Socket.Udp", SocketManager::newUdpManager);
    }

    /** {@code lookup : String -> Task FErr (List String)}. */
    public static Object lookup(Object name) {
        return SocketKernels.lookup(name);
    }

    /** {@code tcpConnect : ( String, Int, Int ) -> ( Bool, Int ) -> Task FErr ConnT}. */
    public static Object tcpConnect(Object target, Object settings) {
        return SocketKernels.tcpConnect(target, settings);
    }

    /** {@code unixConnect : String -> Task FErr ConnT}. */
    public static Object unixConnect(Object path) {
        return SocketKernels.unixConnect(path);
    }

    /** {@code tcpListen : ( String, Int ) -> ( Int, Bool ) -> Task FErr ListenT}. */
    public static Object tcpListen(Object target, Object settings) {
        return SocketKernels.tcpListen(target, settings);
    }

    /** {@code unixListen : String -> ( Bool, Int ) -> Task FErr ListenT}. */
    public static Object unixListen(Object path, Object settings) {
        return SocketKernels.unixListen(path, settings);
    }

    /** {@code accept : Int -> Task FErr ConnT}. */
    public static Object accept(long listenerId) {
        return SocketKernels.accept(listenerId);
    }

    /** {@code closeListener : Int -> Task FErr ()}. */
    public static Object closeListener(long listenerId) {
        return SocketKernels.closeListener(listenerId);
    }

    /** {@code close : Int -> Task Never ()}. */
    public static Object close(long connId) {
        return SocketKernels.close(connId);
    }

    /** {@code reset : Int -> Task Never ()}. */
    public static Object reset(long connId) {
        return SocketKernels.reset(connId);
    }

    /** {@code setNoDelay : Bool -> Int -> Task FErr ()}. */
    public static Object setNoDelay(Object noDelay, long connId) {
        return SocketKernels.setNoDelay(noDelay, connId);
    }

    /** {@code setKeepAlive : Int -> Int -> Task FErr ()}. */
    public static Object setKeepAlive(long seconds, long connId) {
        return SocketKernels.setKeepAlive(seconds, connId);
    }

    /** {@code peerCredentials : Int -> Task FErr ( Int, Int, Int )}. */
    public static Object peerCredentials(long connId) {
        return SocketKernels.peerCredentials(connId);
    }

    /** {@code udpBind : ( String, Int ) -> ( Bool, Bool, Bool ) -> Task FErr UdpT}. */
    public static Object udpBind(Object target, Object settings) {
        return SocketKernels.udpBind(target, settings);
    }

    /** {@code udpSend : ( String, Int ) -> Bytes -> Int -> Task FErr ()}. */
    public static Object udpSend(Object to, Object data, long socketId) {
        return SocketKernels.udpSend(to, data, socketId);
    }

    /** {@code udpReceive : Int -> Task FErr DgramT}. */
    public static Object udpReceive(long socketId) {
        return SocketKernels.udpReceive(socketId);
    }

    /** {@code udpClose : Int -> Task Never ()}. */
    public static Object udpClose(long socketId) {
        return SocketKernels.udpClose(socketId);
    }

    /** {@code udpMembership : Bool -> String -> String -> Int -> Task FErr ()}. */
    public static Object udpMembership(Object join, Object group, Object iface, long socketId) {
        return SocketKernels.udpMembership(join, group, iface, socketId);
    }
}
