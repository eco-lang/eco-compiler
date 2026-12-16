package eco.kernel.system.io.stream;

import eco.runtime.platform.EventLoop;
import java.util.concurrent.ConcurrentLinkedQueue;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.function.Consumer;

/**
 * The process-wide channel-results queue and its eco-thread drain (system-kernel/src/eco-system/Core/
 * ChannelDrain.cpp). Any thread posts; the drain, an async source of the event loop, hands each result to the
 * dispatch (the stream table's) and then drains the run queue once if it handed any over.
 */
public final class Channels {
    private Channels() {}

    private static final ConcurrentLinkedQueue<ChannelResult> QUEUE = new ConcurrentLinkedQueue<>();
    private static final AtomicInteger COUNT = new AtomicInteger();
    private static volatile boolean registered;
    private static Consumer<ChannelResult> dispatch;

    /** Registers the drain as an async source, once. Eco thread. */
    static void ensureRegistered() {
        if (registered) {
            return;
        }
        registered = true;
        EventLoop.registerAsyncSource(Channels::drain, () -> COUNT.get() > 0);
    }

    /** Sets the callback the drain hands results to. Eco thread. */
    static void setDispatch(Consumer<ChannelResult> fn) {
        dispatch = fn;
    }

    /** Appends {@code r} to the queue and wakes the event loop. Any thread. */
    public static void post(ChannelResult r) {
        QUEUE.add(r);
        COUNT.incrementAndGet();
        EventLoop.wake();
    }

    /** {@code channelDrain}: dispatches every queued result, then drains the run queue once. Eco thread. */
    static void drain() {
        boolean dispatched = false;
        ChannelResult r;
        while ((r = QUEUE.poll()) != null) {
            COUNT.decrementAndGet();
            Consumer<ChannelResult> fn = dispatch;
            if (fn == null) {
                continue;
            }
            fn.accept(r);
            dispatched = true;
        }
        if (dispatched) {
            EventLoop.drain();
        }
    }

    /** Self-tests: forgets queued results and the registration (after {@code EventLoop.reset}). */
    static void resetForTest() {
        QUEUE.clear();
        COUNT.set(0);
        registered = false;
    }
}
