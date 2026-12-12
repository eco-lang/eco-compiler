package eco.kernel.platform;

import java.util.function.Consumer;

/**
 * The router an effect manager's handlers receive (native: a Custom with constructor
 * {@code CTOR_Router} holding the program's delivery closure and the self-process id,
 * PlatformRuntime::setupEffects): where {@code sendToApp} and {@code sendToSelf} go.
 */
public final class Router {
    /** Delivers one message to the program: update, subscriptions, then the new effects. */
    final Consumer<Object> sendToApp;
    /** The manager's self-process. */
    final ElmProcess self;

    Router(Consumer<Object> sendToApp, ElmProcess self) {
        this.sendToApp = sendToApp;
        this.self = self;
    }

    @Override
    public String toString() {
        return "<router>";
    }
}
