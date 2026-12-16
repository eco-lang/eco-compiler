package eco.kernel.system.io.ws;

/**
 * One end of a connection ({@code SockEndpoint}, system-kernel/src/eco-system/Socket/SocketEvents.hpp:43-47):
 * kind 0 is an Internet address ({@code text} the address, {@code port} the port), kind 1 a Unix path.
 */
public record WsEndpoint(int kind, String text, long port) {
    /** The endpoint of an unknown or unnamed address. */
    public static final WsEndpoint NONE = new WsEndpoint(0, "", 0);
}
