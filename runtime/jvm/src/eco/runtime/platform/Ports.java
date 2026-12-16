package eco.runtime.platform;

import eco.runtime.Closure;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.CopyOnWriteArrayList;

/**
 * Elm ports on the JVM: the registry the compiler's {@code @__eco_register_ports} preamble fills, the
 * effect manager of each port, and the host API ({@link PortHost}). A port of the native
 * runtime/src/platform/PortRuntime.cpp (PORT_*), design_docs/jvm-backend/kernels-and-platform.md §2 "Ports".
 *
 * <p>Each port is its own effect manager, keyed by the bare port name (PortRuntime.cpp:377-405):
 * an outgoing port's commands are its payloads, delivered to its subscribers last first (PORT_005,
 * PortRuntime.cpp:156-172); an incoming port's subscriptions are its taggers, replaced on every
 * dispatch (:183-192). A payload the host sends on an incoming port is queued under a
 * {@link EventLoop.HoldKind#PORT} hold and delivered on the eco thread by an async source, each
 * tagger last first, each message straight to the program ({@code deliverToApp}, :588-657).
 *
 * <p>Values cross as the program's own Java values with the port's type id: there is no codec (the
 * native ports cross typed too, PORT_009). {@link PortJson} converts to and from JSON when a host
 * needs it (the echo host's bounce between ports of different types).
 *
 * <p>Payloads sent on an outgoing port before it has ever had a subscriber are kept and handed, in
 * order, to the first subscriber when it subscribes; once a port has had a subscriber, a payload sent
 * while it has none is dropped (PortRuntime.hpp:22-25).
 */
public final class Ports {
    private Ports() {}

    /** The system property naming the {@link PortHost} class to attach at start-up. */
    public static final String HOST_PROPERTY = "eco.port.host";

    /** {@link #send} results, the {@code eco_port_send_value} codes (eco_port_api.inc:8-14). */
    public static final int SEND_QUEUED = 0;
    public static final int SEND_NOT_A_PORT = 1;
    public static final int SEND_REJECTED = 2;

    /**
     * Receives the payloads of an outgoing port, on the eco thread, during the dispatch of its commands.
     * A payload of type Int, Float or Char goes to {@link #onInt}, {@link #onFloat} or {@link #onChar},
     * raw (PORT_008: a host reads the value in its own kind); their defaults box it for {@link #onValue},
     * the boxed host contract (REP_BOX_001 (2)), so a host that only implements {@code onValue} works as
     * before.
     */
    @FunctionalInterface
    public interface PortListener {
        /** {@code value} is the program's value (an Int, Float or Char boxed per D4), of the port's type {@code typeId}. */
        void onValue(Object value, long typeId);

        /** An Int payload. */
        default void onInt(long value, long typeId) {
            onValue(Long.valueOf(value), typeId);
        }

        /** A Float payload. */
        default void onFloat(double value, long typeId) {
            onValue(Double.valueOf(value), typeId);
        }

        /** A Char payload (its code point). */
        default void onChar(int value, long typeId) {
            onValue(eco.runtime.ElmChar.of(value), typeId);
        }
    }

    /** One registered port. */
    private static final class Port {
        final String name;
        final boolean incoming;
        final long typeId;
        final List<PortListener> listeners = new CopyOnWriteArrayList<>();
        final List<Object> buffered = new ArrayList<>();
        boolean everSubscribed;
        /** Incoming: the current taggers, first to last. */
        List<Object> taggers = List.of();

        Port(String name, boolean incoming, long typeId) {
            this.name = name;
            this.incoming = incoming;
            this.typeId = typeId;
        }
    }

    /** A queued incoming payload, a slot (an Int, Float or Char raw). */
    private record Pending(Port port, KSlot value, EventLoop.Hold hold) {}

    private static final Map<String, Port> ports = new LinkedHashMap<>();
    private static final ArrayDeque<Pending> pending = new ArrayDeque<>();
    private static boolean hooksInstalled;
    private static boolean stopped;
    private static volatile PortHost host;
    private static boolean hostAttached;
    private static final ThreadLocal<String> lastError = ThreadLocal.withInitial(() -> "");

    /** Forgets every port, queued payload and host (self-tests). */
    public static void reset() {
        synchronized (ports) {
            ports.clear();
            pending.clear();
            hooksInstalled = false;
            stopped = false;
        }
        host = null;
        hostAttached = false;
    }

    // --- Registration (eco thread) -----------------------------------------------------------------

    /** {@code Platform.registerIncomingPort name typeId} (PortRuntime::registerIncoming). */
    public static void registerIncoming(String name, long typeId) {
        register(name, true, typeId);
    }

    /** {@code Platform.registerOutgoingPort name typeId} (PortRuntime::registerOutgoing). */
    public static void registerOutgoing(String name, long typeId) {
        register(name, false, typeId);
    }

    private static void register(String name, boolean incoming, long typeId) {
        installHooks();
        // PortRuntime.cpp:383-395: a name already used by a manager, or by another port, ends the program.
        if (Effects.hasManagerOrBuiltinHome(name)) {
            crash("port name '" + name + "' collides with an existing effect manager");
        }
        Port p;
        synchronized (ports) {
            if (ports.containsKey(name)) {
                crash("duplicate port name '" + name + "' (port names must be unique per program)");
            }
            p = new Port(name, incoming, typeId);
            ports.put(name, p);
        }
        Effects.registerManager(name, incoming ? new IncomingManager(p) : new OutgoingManager(p));
    }

    /** {@code portCrash} (PortRuntime.cpp:245-249): the message on stderr, then abort (exit 134, as SIGABRT). */
    private static void crash(String message) {
        System.out.flush();
        System.err.print("eco ports: " + message + "\n");
        System.err.flush();
        throw eco.runtime.EcoMain.terminate(134);
    }

    private static void installHooks() {
        if (hooksInstalled) {
            return;
        }
        hooksInstalled = true;
        EventLoop.registerAsyncSource(Ports::drainPendingSends, Ports::hasPendingSends);
        EventLoop.addStopHook(Ports::dropPendingAtStop);
    }

    // --- Host API ----------------------------------------------------------------------------------

    /** Attaches {@code h} as the host; it is attached ({@link PortHost#attach}) at the next program start. */
    public static void setHost(PortHost h) {
        host = h;
        hostAttached = false;
    }

    /**
     * Attaches the host, once per program, on the eco thread: the one given to {@link #setHost}, or
     * else the class named by {@value #HOST_PROPERTY}, if any. Called by {@code Platform.worker}
     * before {@code init}. A class that cannot be loaded or made is reported on stderr and the
     * program exits with status 127, as the native AOT host does when it cannot start.
     */
    public static void attachHost() {
        if (hostAttached) {
            return;
        }
        PortHost h = host;
        if (h == null) {
            String cls = System.getProperty(HOST_PROPERTY);
            if (cls == null || cls.isEmpty()) {
                return;
            }
            try {
                h = (PortHost) Class.forName(cls).getDeclaredConstructor().newInstance();
            } catch (ReflectiveOperationException | ClassCastException e) {
                System.err.print("eco: cannot attach the port host " + cls + ": " + e + "\n");
                System.err.flush();
                throw eco.runtime.EcoMain.terminate(127);
            }
            host = h;
        }
        hostAttached = true;
        h.attach();
    }

    /** The names of the registered ports, in registration order. Any thread. */
    public static List<String> names() {
        synchronized (ports) {
            return List.copyOf(ports.keySet());
        }
    }

    /** Whether {@code name} is a registered port. Any thread. */
    public static boolean exists(String name) {
        return port(name) != null;
    }

    /** Whether {@code name} is a registered incoming port. Any thread. */
    public static boolean isIncoming(String name) {
        Port p = port(name);
        return p != null && p.incoming;
    }

    /** The payload type id of port {@code name} (an index into {@code TypeTable.current()}), or -1. Any thread. */
    public static long typeId(String name) {
        Port p = port(name);
        return p == null ? -1 : p.typeId;
    }

    private static Port port(String name) {
        synchronized (ports) {
            return ports.get(name);
        }
    }

    /**
     * Subscribes {@code l} to outgoing port {@code name}. The first subscriber of a port first receives,
     * synchronously and in order, the payloads sent before it. Returns false if {@code name} is not a
     * registered outgoing port. Eco thread.
     */
    public static boolean subscribe(String name, PortListener l) {
        Port p = port(name);
        if (p == null || p.incoming) {
            return false;
        }
        List<Object> early;
        synchronized (ports) {
            p.listeners.add(l);
            early = p.everSubscribed ? List.of() : new ArrayList<>(p.buffered);
            p.everSubscribed = true;
            p.buffered.clear();
        }
        for (Object v : early) {
            notify(l, v, p.typeId);
        }
        return true;
    }

    /** Removes a subscription made with {@link #subscribe}; returns whether it was there. Any thread. */
    public static boolean unsubscribe(String name, PortListener l) {
        Port p = port(name);
        return p != null && p.listeners.remove(l);
    }

    /**
     * Sends {@code value}, a value of the port's own type, to incoming port {@code name}: queues it under
     * a PORT hold and wakes the loop, which delivers it on the eco thread (PortRuntime::sendValue).
     * Returns {@link #SEND_QUEUED}, or {@link #SEND_NOT_A_PORT} when {@code name} is not a registered
     * incoming port or the program has stopped. Any thread; from another thread, pass only immutable
     * values.
     */
    public static int send(String name, Object value) {
        Port p = port(name);
        if (p == null || !p.incoming) {
            return SEND_NOT_A_PORT;
        }
        return enqueue(p, new KSlot().set(value));
    }

    /** {@link #send(String, Object, long)} of an Int payload, raw: it reaches the port's taggers unboxed. */
    public static int sendInt(String name, long value, long valueTypeId) {
        return sendSlot(name, new KSlot().setJ(value), valueTypeId);
    }

    /** {@link #send(String, Object, long)} of a Float payload, raw. */
    public static int sendFloat(String name, double value, long valueTypeId) {
        return sendSlot(name, new KSlot().setD(value), valueTypeId);
    }

    /** {@link #send(String, Object, long)} of a Char payload (its code point), raw. */
    public static int sendChar(String name, int value, long valueTypeId) {
        return sendSlot(name, new KSlot().setC(value), valueTypeId);
    }

    /**
     * As {@link #send(String, Object)}, checking that {@code value}'s type is the port's: a value of
     * another type id is refused with {@link #SEND_REJECTED}, the reason in {@link #lastError}
     * (PortRuntime.cpp:788-793).
     */
    public static int send(String name, Object value, long valueTypeId) {
        return sendSlot(name, new KSlot().set(value), valueTypeId);
    }

    private static int sendSlot(String name, KSlot value, long valueTypeId) {
        Port p = port(name);
        if (p == null || !p.incoming) {
            return SEND_NOT_A_PORT;
        }
        if (valueTypeId != p.typeId) {
            lastError.set("Trying to send an unexpected type of value through port `" + p.name
                    + "`:\nExpecting " + PortJson.typeText(p.typeId) + ", not " + PortJson.typeText(valueTypeId));
            return SEND_REJECTED;
        }
        return enqueue(p, value);
    }

    /** The message of the last refusal on the calling thread (PortRuntime::lastError, {@code eco_last_error}). */
    public static String lastError() {
        return lastError.get();
    }

    static void setLastError(String message) {
        lastError.set(message);
    }

    private static int enqueue(Port p, KSlot value) {
        EventLoop.Hold hold = EventLoop.acquireHold(EventLoop.HoldKind.PORT, "port send");
        synchronized (ports) {
            if (stopped) {
                hold.release();
                return SEND_NOT_A_PORT;
            }
            pending.add(new Pending(p, value, hold));
        }
        EventLoop.wake();
        return SEND_QUEUED;
    }

    // --- Delivery (eco thread) ---------------------------------------------------------------------

    private static boolean hasPendingSends() {
        synchronized (ports) {
            return !pending.isEmpty();
        }
    }

    /**
     * {@code PortRuntime::drainPendingSends} (PortRuntime.cpp:540-660): only what is queued when it
     * starts, oldest first; each payload goes through the port's taggers last first, each message to
     * the program; the payload's hold is released after.
     */
    private static void drainPendingSends() {
        int budget;
        synchronized (ports) {
            budget = pending.size();
        }
        while (budget-- > 0) {
            Pending item;
            synchronized (ports) {
                item = pending.poll();
            }
            if (item == null) {
                return;
            }
            try {
                List<Object> taggers = item.port().taggers;
                KSlot msg = new KSlot();
                for (int i = taggers.size() - 1; i >= 0; i--) {
                    // The payload in its kind to the tagger, the message in its kind to update (PLAT_MSG_001).
                    msg.set(item.value()).mapBy(taggers.get(i));
                    Effects.deliverToApp(msg);
                }
            } finally {
                item.hold().release();
            }
        }
    }

    /** {@code dropPendingAtStop}: nothing more is queued; queued payloads are dropped and their holds released. */
    private static void dropPendingAtStop() {
        List<Pending> dropped;
        synchronized (ports) {
            stopped = true;
            dropped = new ArrayList<>(pending);
            pending.clear();
        }
        for (Pending p : dropped) {
            p.hold().release();
        }
    }

    /** {@code deliverOutgoing}: each listener in turn, or kept before the first subscription, or dropped. */
    private static void deliverOutgoing(Port p, Object value) {
        synchronized (ports) {
            if (p.listeners.isEmpty()) {
                if (!p.everSubscribed) {
                    p.buffered.add(value);
                }
                return;
            }
        }
        for (PortListener l : p.listeners) {
            notify(l, value, p.typeId);
        }
    }

    /** Hands a payload to a listener: a slot of a primitive kind through its typed method. */
    private static void notify(PortListener l, Object value, long typeId) {
        if (value instanceof KSlot k) {
            switch (k.kind) {
                case eco.runtime.Shapes.KIND_INT -> l.onInt(k.j(), typeId);
                case eco.runtime.Shapes.KIND_FLOAT -> l.onFloat(k.d(), typeId);
                case eco.runtime.Shapes.KIND_CHAR -> l.onChar(k.c(), typeId);
                default -> l.onValue(k.ref, typeId);
            }
        } else {
            l.onValue(value, typeId);
        }
    }

    // --- The port managers -------------------------------------------------------------------------

    /** An outgoing port's manager: commands are payloads, delivered last first; cmdMap is the identity. */
    private static final class OutgoingManager implements Manager {
        private final Port port;

        OutgoingManager(Port port) {
            this.port = port;
        }

        @Override
        public Task onEffects(Router router, List<Object> cmds, List<Object> subs, Object state) {
            for (int i = cmds.size() - 1; i >= 0; i--) {
                deliverOutgoing(port, cmds.get(i));
            }
            return Task.succeed(state);
        }

        @Override
        public boolean hasCmdMap() {
            return true;
        }

        @Override
        public Object cmdMap(Object tagger, Object cmd) {
            return cmd;
        }
    }

    /** An incoming port's manager: subscriptions are taggers; subMap composes. */
    private static final class IncomingManager implements Manager {
        private final Port port;

        IncomingManager(Port port) {
            this.port = port;
        }

        @Override
        public Task onEffects(Router router, List<Object> cmds, List<Object> subs, Object state) {
            port.taggers = List.copyOf(subs);
            return Task.succeed(state);
        }

        @Override
        public boolean hasSubMap() {
            return true;
        }

        /** {@code incomingPortMapEvaluator}: {@code \v -> f (g v)}. */
        @Override
        public Object subMap(Object f, Object g) {
            return KSlot.compose(f, g);
        }
    }
}
