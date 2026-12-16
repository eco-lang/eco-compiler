package eco.runtime.platform;

import eco.runtime.Empty;
import java.util.function.Consumer;

/**
 * The router an effect manager's handlers receive (native: a Custom with constructor
 * {@code CTOR_Router} holding the program's delivery closure and the self-process id,
 * PlatformRuntime::setupEffects, PlatformRuntime.cpp:251-262): where {@code sendToApp} and
 * {@code sendToSelf} go. All methods are eco-thread only.
 */
public final class Router {
    /** Delivers one message to the program: update, subscriptions, then the new effects. */
    final Consumer<KSlot> sendToApp;
    /** The manager's self-process. */
    final ElmProcess self;

    Router(Consumer<KSlot> sendToApp, ElmProcess self) {
        this.sendToApp = sendToApp;
        this.self = self;
    }

    /**
     * Delivers {@code msg} to the program now (PlatformRuntime::sendToApp, PlatformRuntime.cpp:645):
     * runs {@code update}, stores the model, evaluates {@code subscriptions} and dispatches the new
     * effects (queued if a dispatch is already running), all before returning.
     */
    public void sendToApp(Object msg) {
        sendToApp.accept(new KSlot().set(msg));
    }

    /** {@link #sendToApp(Object)} of a message in its own kind (PLAT_MSG_001): an Int, Float or Char stays raw. */
    public void sendToApp(KSlot msg) {
        sendToApp.accept(msg);
    }

    /**
     * Mails {@code msg} to this manager's self-process (PlatformRuntime::sendToSelf,
     * PlatformRuntime.cpp:669): {@link Manager#onSelfMsg} runs when the run queue reaches it, not now.
     */
    public void sendToSelf(Object msg) {
        if (self.isLive()) {
            EventLoop.rawSend(self, msg);
        }
    }

    /** {@code Platform.sendToApp router msg}: a Task that delivers {@code msg} each time it runs and succeeds with (). */
    public Task sendToAppTask(Object msg) {
        return Task.binding(resume -> {
            sendToApp(msg);
            resume.resume(Task.succeed(Empty.INSTANCE));
            return null;
        });
    }

    /** {@code Platform.sendToSelf router msg}: a Task that mails {@code msg} each time it runs and succeeds with (). */
    public Task sendToSelfTask(Object msg) {
        return Task.binding(resume -> {
            sendToSelf(msg);
            resume.resume(Task.succeed(Empty.INSTANCE));
            return null;
        });
    }

    @Override
    public String toString() {
        return "<router>";
    }
}
