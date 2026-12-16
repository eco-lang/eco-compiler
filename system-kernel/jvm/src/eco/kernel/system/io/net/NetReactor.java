package eco.kernel.system.io.net;

import java.io.IOException;
import java.nio.channels.CancelledKeyException;
import java.nio.channels.ClosedChannelException;
import java.nio.channels.SelectableChannel;
import java.nio.channels.SelectionKey;
import java.nio.channels.Selector;
import java.nio.channels.ServerSocketChannel;
import java.nio.channels.SocketChannel;
import java.util.ArrayList;
import java.util.Iterator;
import java.util.List;
import java.util.concurrent.ConcurrentLinkedQueue;

/**
 * The socket reactor: one daemon thread that owns every socket, listener and UDP socket of the program and drives
 * them from readiness and timer events (the JVM form of {@code IoReactor},
 * system-kernel/src/eco-system/Core/IoReactor.hpp:3-40, system-libraries.md "IoReactor").
 *
 * <p>A {@link Handler} is registered with one {@link SelectableChannel} ({@link #add}); its interest starts empty and
 * is set with {@link #setInterest} only while someone waits (SYS_004), so input nobody asked for stays in the
 * kernel's buffer. Readiness is level-triggered, as the native epoll backend: a channel that stays ready is reported
 * again on the next pass. Each handler has one timer ({@link #setTimer}). Every iteration waits on the selector (up to
 * the earliest timer), then fires due timers, then readiness events, then the commands {@link #submit}ted from other
 * threads (IoReactor.cpp's per-iteration order). Every member except {@link #submit}, {@link #ok}, {@link #nowMs} and
 * {@link #instance} must be called on the reactor thread.
 *
 * <p>Interest is given as "read" and "write" and mapped to the channel's operations: a listening channel reads by
 * accepting, and a stream channel whose connect is in progress writes by finishing the connect (native: EPOLLOUT on a
 * connecting fd). Errors and hang-ups are not reported apart: the next IO call reports them.
 *
 * <p>Test hook: {@code ECO_IOR_FAIL_INIT_FOR_TEST} set to anything but empty or {@code 0} makes the reactor fail to
 * start, as the native test build does (IoReactor.cpp:505-522), so every socket kernel fails ENOSYS.
 */
public final class NetReactor {
    /** The FErr code of a socket kernel run without a reactor (IoReactor.hpp:90). */
    public static final String UNAVAILABLE_CODE = "ENOSYS";
    /** Its message tail (IoReactor.hpp:91). */
    public static final String UNAVAILABLE_MESSAGE = "socket IO unavailable: the event loop could not be created";

    /** The reactor side of one registered channel. Its callbacks run on the reactor thread. */
    public abstract static class Handler {
        SelectionKey key;
        long timerAt;
        boolean registered;

        /** Whether the handler is registered with the reactor (native {@code key() != 0}). */
        public final boolean isRegistered() {
            return registered;
        }

        /** The channel is ready for what the interest asked; {@code error} is never set on the JVM. */
        public abstract void onReady(boolean readable, boolean writable, boolean error);

        /** The handler's timer has fired. */
        public void onTimer() {}

        /** The reactor is closing every handler ({@link #closeAll}): release everything now. */
        public void onCloseAll() {}
    }

    private static volatile NetReactor instance;

    private final Selector selector;
    private final ConcurrentLinkedQueue<Runnable> commands = new ConcurrentLinkedQueue<>();
    private final List<Handler> handlers = new ArrayList<>();
    private final List<Runnable> afterDeregister = new ArrayList<>();
    private final Thread thread;
    private final long origin = java.lang.System.nanoTime();

    private NetReactor(Selector selector) {
        this.selector = selector;
        if (selector == null) {
            thread = null;
            return;
        }
        thread = Thread.ofPlatform().daemon(true).name("eco-net-reactor").unstarted(this::loop);
        thread.start();
    }

    /** The process-wide reactor, started on the first call. Any thread. */
    public static NetReactor instance() {
        NetReactor r = instance;
        if (r != null) {
            return r;
        }
        synchronized (NetReactor.class) {
            if (instance == null) {
                instance = create();
            }
            return instance;
        }
    }

    private static NetReactor create() {
        String v = java.lang.System.getenv("ECO_IOR_FAIL_INIT_FOR_TEST");
        if (v != null && !v.isEmpty() && !v.equals("0")) {
            java.lang.System.out.flush();
            java.lang.System.err.print("[eco-system] IoReactor: cannot create the event loop "
                    + "(ECO_IOR_FAIL_INIT_FOR_TEST); socket IO is unavailable\n");
            java.lang.System.err.flush();
            return new NetReactor(null);
        }
        try {
            return new NetReactor(Selector.open());
        } catch (IOException e) {
            java.lang.System.err.print("[eco-system] IoReactor: cannot create the event loop (" + e.getMessage()
                    + "); socket IO is unavailable\n");
            java.lang.System.err.flush();
            return new NetReactor(null);
        }
    }

    /** Whether the reactor runs (native {@code IoReactor::ok}). Any thread. */
    public boolean ok() {
        return selector != null;
    }

    /** Whether the caller is the reactor thread. */
    public boolean onReactorThread() {
        return Thread.currentThread() == thread;
    }

    /** Monotonic milliseconds since the reactor started. Any thread. */
    public long nowMs() {
        return (java.lang.System.nanoTime() - origin) / 1_000_000L;
    }

    /** Runs {@code r} on the reactor thread at its next pass, in submission order; false without a reactor. */
    public boolean submit(Runnable r) {
        if (selector == null) {
            return false;
        }
        commands.add(r);
        selector.wakeup();
        return true;
    }

    /** Registers {@code h} with {@code ch} (made non-blocking), interest empty; false if the channel is closed. */
    public boolean add(Handler h, SelectableChannel ch) {
        try {
            ch.configureBlocking(false);
            h.key = ch.register(selector, 0, h);
            h.registered = true;
            handlers.add(h);
            return true;
        } catch (IOException | RuntimeException e) {
            return false;
        }
    }

    /** Sets what {@code h} waits for; returns 0 or an errno (EBADF for a closed channel). */
    public int setInterest(Handler h, boolean read, boolean write) {
        SelectionKey k = h.key;
        if (k == null || !h.registered) {
            return 0;
        }
        if (!k.isValid()) {
            return 9; // EBADF
        }
        SelectableChannel ch = k.channel();
        int ops = 0;
        if (ch instanceof ServerSocketChannel) {
            if (read) {
                ops |= SelectionKey.OP_ACCEPT;
            }
        } else if (ch instanceof SocketChannel sc && sc.isConnectionPending()) {
            if (write) {
                ops |= SelectionKey.OP_CONNECT;
            }
        } else {
            if (read) {
                ops |= SelectionKey.OP_READ;
            }
            if (write) {
                ops |= SelectionKey.OP_WRITE;
            }
        }
        try {
            k.interestOps(ops);
            return 0;
        } catch (CancelledKeyException e) {
            return 9;
        }
    }

    /** Sets {@code h}'s timer to monotonic {@code atMs}, or cancels it for 0 or less. */
    public void setTimer(Handler h, long atMs) {
        h.timerAt = atMs > 0 ? atMs : 0;
    }

    /**
     * Runs {@code r} on the reactor thread once the channels closed so far are really closed. The JDK closes a
     * channel that was registered with the selector only when the selector next runs; an event that tells Elm code
     * an address is free (a listener or UDP socket closed) must wait for that, as natively it is posted after
     * {@code close}.
     */
    public void afterDeregister(Runnable r) {
        afterDeregister.add(r);
    }

    /** Unregisters {@code h}; the caller closes the channel afterwards. */
    public void remove(Handler h) {
        if (!h.registered) {
            return;
        }
        h.registered = false;
        h.timerAt = 0;
        if (h.key != null) {
            h.key.cancel();
        }
        handlers.remove(h);
    }

    /**
     * Asks every handler to close ({@link Handler#onCloseAll}), on the reactor thread, and waits up to
     * {@code waitMs} for that to happen (the scheduler stop hook, SocketEvents.cpp {@code socketStopHook}). Any thread.
     */
    public void closeAll(long waitMs) {
        if (selector == null) {
            return;
        }
        java.util.concurrent.CountDownLatch done = new java.util.concurrent.CountDownLatch(1);
        submit(() -> {
            for (Handler h : new ArrayList<>(handlers)) {
                try {
                    h.onCloseAll();
                } catch (RuntimeException e) {
                    // a handler that fails to close must not stop the others
                }
            }
            done.countDown();
        });
        if (onReactorThread()) {
            return;
        }
        try {
            done.await(waitMs, java.util.concurrent.TimeUnit.MILLISECONDS);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }
    }

    private void loop() {
        while (true) {
            try {
                long now = nowMs();
                long next = 0;
                for (Handler h : handlers) {
                    if (h.timerAt > 0 && (next == 0 || h.timerAt < next)) {
                        next = h.timerAt;
                    }
                }
                if (!commands.isEmpty()) {
                    selector.selectNow();
                } else if (next == 0) {
                    selector.select();
                } else if (next <= now) {
                    selector.selectNow();
                } else {
                    selector.select(next - now);
                }
                fireTimers();
                Iterator<SelectionKey> it = selector.selectedKeys().iterator();
                while (it.hasNext()) {
                    SelectionKey k = it.next();
                    it.remove();
                    Handler h = (Handler) k.attachment();
                    if (!k.isValid() || h == null || !h.registered) {
                        continue;
                    }
                    int ready;
                    try {
                        ready = k.readyOps();
                    } catch (CancelledKeyException e) {
                        continue;
                    }
                    boolean r = (ready & (SelectionKey.OP_READ | SelectionKey.OP_ACCEPT)) != 0;
                    boolean w = (ready & (SelectionKey.OP_WRITE | SelectionKey.OP_CONNECT)) != 0;
                    safely(() -> h.onReady(r, w, false));
                }
                Runnable c;
                int n = commands.size();
                for (int i = 0; i < n && (c = commands.poll()) != null; i++) {
                    safely(c);
                }
                if (!afterDeregister.isEmpty()) {
                    selector.selectNow();
                    List<Runnable> todo = new ArrayList<>(afterDeregister);
                    afterDeregister.clear();
                    for (Runnable r : todo) {
                        safely(r);
                    }
                }
            } catch (ClosedChannelException e) {
                // a channel closed under us: the handler finds out on its next call
            } catch (IOException | RuntimeException e) {
                // keep serving: one failure must not stop every socket
            }
        }
    }

    private void fireTimers() {
        long now = nowMs();
        List<Handler> due = null;
        for (Handler h : handlers) {
            if (h.timerAt > 0 && h.timerAt <= now) {
                if (due == null) {
                    due = new ArrayList<>();
                }
                due.add(h);
            }
        }
        if (due == null) {
            return;
        }
        for (Handler h : due) {
            if (h.registered && h.timerAt > 0 && h.timerAt <= now) {
                h.timerAt = 0;
                safely(h::onTimer);
            }
        }
    }

    private static void safely(Runnable r) {
        try {
            r.run();
        } catch (RuntimeException e) {
            java.lang.System.err.print("[eco-system] socket reactor: " + e + "\n");
        }
    }
}
