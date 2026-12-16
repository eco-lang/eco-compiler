package eco.runtime.platform;

/**
 * The program at the other end of an Elm program's ports, in the same JVM (the JVM form of an
 * embedding host, runtime/include/eco/eco_embed.h, and of the E2E harness hosts
 * test/aot_port_host.cpp and test/ElmE2ETestBase.hpp {@code installPortEchoBounce}).
 *
 * <p>A host is attached by naming its class in the system property {@value Ports#HOST_PROPERTY}
 * (e.g. {@code java -Deco.port.host=hosts.EchoHost -cp ...}); the class needs a public no-argument
 * constructor. {@link Ports#attachHost} instantiates it by reflection and calls {@link #attach} once,
 * on the eco thread, when {@code Platform.worker} starts: after the program's ports are registered
 * and before {@code init} runs, so a host that subscribes there sees the payloads of the init
 * command. A host may also be attached programmatically with {@link Ports#setHost} (self-tests).
 *
 * <p>A host talks to the program only through {@link Ports}: {@link Ports#subscribe} to an outgoing
 * port (its listener runs on the eco thread) and {@link Ports#send} to an incoming one (from any
 * thread). The program does not wait for a host: it exits when it is quiescent (no runnable process,
 * no queued port payload, no hold). A host that will send later, from another thread, must keep it
 * alive with {@link EventLoop#acquireHold} ({@code HoldKind.HOST}) and release the hold when done.
 */
public interface PortHost {
    /** Called once, on the eco thread, before the program's {@code init} runs. */
    void attach();
}
