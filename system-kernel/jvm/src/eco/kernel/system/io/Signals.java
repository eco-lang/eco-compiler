package eco.kernel.system.io;

import eco.runtime.platform.EventLoop;
import eco.runtime.EcoMain;
import java.lang.reflect.Method;
import java.lang.reflect.Proxy;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/**
 * The JVM's {@code SignalService} (system-kernel/src/eco-system/Core/SignalService.{hpp,cpp}): kernels
 * listen for process signals (SIGINT, SIGTERM, SIGWINCH, ...) by name ({@code "INT"}, {@code "TERM"},
 * {@code "WINCH"}). While a signal has at least one listener its process-wide handler is replaced; when the
 * last listener goes the previous handler is put back, so the signal has its own effect again. A signal is
 * delivered to its listeners on the eco thread at the event loop's next pass ({@code EventLoop.post}),
 * in the order they were added; a listener holds no hold, so it never keeps the program running.
 *
 * <p>The handlers are installed through {@code sun.misc.Signal} (module jdk.unsupported), reached by
 * reflection so that the build stays free of internal-API warnings (E7). A signal the JVM refuses
 * (SIGQUIT and the ones the VM itself uses) gives no listener: {@link #addListener} returns 0, as native's
 * service refuses in embed mode.
 *
 * <p>{@link #chainToPrevious} gives a signal its previous effect: nothing when the previous disposition was to
 * ignore it, else, for INT, TERM and HUP (the JVM's own handlers end the process), the end of the process
 * with status 128+signo through {@code EcoMain.terminate} (exit hooks run; natively the process dies by the
 * signal, which a shell reports as the same status); other signals' default (WINCH: ignore) does nothing.
 * Eco thread for everything but the handlers.
 */
public final class Signals {
    private Signals() {}

    /** A listener, called on the eco thread with the signal's name. */
    @FunctionalInterface
    public interface Listener {
        void onSignal(String name);
    }

    private record Entry(long id, String signal, Listener listener) {}

    private static final Map<String, List<Entry>> LISTENERS = new HashMap<>();
    private static final Map<String, Object> PREVIOUS = new HashMap<>();
    private static long nextId = 1;

    /** The POSIX number of a signal name, for exit statuses (Linux numbering). */
    public static int number(String name) {
        return switch (name) {
            case "HUP" -> 1;
            case "INT" -> 2;
            case "QUIT" -> 3;
            case "USR1" -> 10;
            case "USR2" -> 12;
            case "PIPE" -> 13;
            case "ALRM" -> 14;
            case "TERM" -> 15;
            case "CHLD" -> 17;
            case "WINCH" -> 28;
            default -> 0;
        };
    }

    /** Adds {@code l} for {@code signal}; returns its id, or 0 when the signal cannot be handled. */
    public static long addListener(String signal, Listener l) {
        List<Entry> list = LISTENERS.get(signal);
        if (list == null || list.isEmpty()) {
            Object prev = install(signal);
            if (prev == null) {
                return 0;
            }
            PREVIOUS.put(signal, prev);
            list = new ArrayList<>();
            LISTENERS.put(signal, list);
        }
        long id = nextId++;
        list.add(new Entry(id, signal, l));
        return id;
    }

    /** Removes the listener {@code id} (0 or an unknown id does nothing). */
    public static void removeListener(long id) {
        if (id == 0) {
            return;
        }
        for (Map.Entry<String, List<Entry>> e : LISTENERS.entrySet()) {
            List<Entry> list = e.getValue();
            if (list.removeIf(x -> x.id() == id) && list.isEmpty()) {
                Object prev = PREVIOUS.remove(e.getKey());
                if (prev != null) {
                    restore(e.getKey(), prev);
                }
                return;
            }
        }
    }

    /** How many listeners {@code signal} has. */
    public static int listenerCount(String signal) {
        List<Entry> list = LISTENERS.get(signal);
        return list == null ? 0 : list.size();
    }

    /** Gives {@code signal} its previous effect (class comment). */
    public static void chainToPrevious(String signal) {
        Object prev = PREVIOUS.get(signal);
        if (prev != null && prev == ignoreHandler()) {
            return;
        }
        if (signal.equals("INT") || signal.equals("TERM") || signal.equals("HUP")) {
            throw EcoMain.terminate(128 + number(signal));
        }
    }

    private static void deliver(String signal) {
        List<Entry> list = LISTENERS.get(signal);
        if (list == null) {
            return;
        }
        for (Entry e : new ArrayList<>(list)) {
            if (listenerCount(signal) > 0) {
                e.listener().onSignal(signal);
            }
        }
    }

    // ---- sun.misc.Signal through reflection --------------------------------------------------------

    private static Class<?> signalClass;
    private static Class<?> handlerClass;

    private static boolean loadApi() {
        if (signalClass != null) {
            return true;
        }
        try {
            signalClass = Class.forName("sun.misc.Signal");
            handlerClass = Class.forName("sun.misc.SignalHandler");
            return true;
        } catch (ClassNotFoundException | LinkageError e) {
            return false;
        }
    }

    private static Object ignoreHandler() {
        try {
            return loadApi() ? handlerClass.getField("SIG_IGN").get(null) : null;
        } catch (ReflectiveOperationException e) {
            return null;
        }
    }

    /** Installs the posting handler for {@code signal}; returns the previous handler, or null if refused. */
    private static Object install(String signal) {
        if (!loadApi()) {
            return null;
        }
        Object handler = Proxy.newProxyInstance(Signals.class.getClassLoader(), new Class<?>[] {handlerClass},
                (proxy, method, args) -> {
                    switch (method.getName()) {
                        case "handle" -> EventLoop.post(() -> deliver(signal));
                        case "hashCode" -> {
                            return java.lang.System.identityHashCode(proxy);
                        }
                        case "equals" -> {
                            return proxy == args[0];
                        }
                        case "toString" -> {
                            return "eco signal handler " + signal;
                        }
                        default -> {
                        }
                    }
                    return null;
                });
        try {
            Object sig = signalClass.getConstructor(String.class).newInstance(signal);
            Method handle = signalClass.getMethod("handle", signalClass, handlerClass);
            return handle.invoke(null, sig, handler);
        } catch (ReflectiveOperationException | RuntimeException e) {
            return null;
        }
    }

    private static void restore(String signal, Object previous) {
        try {
            Object sig = signalClass.getConstructor(String.class).newInstance(signal);
            signalClass.getMethod("handle", signalClass, handlerClass).invoke(null, sig, previous);
        } catch (ReflectiveOperationException | RuntimeException e) {
            // The JVM refused to put the handler back: the signal stays handled with no listener.
        }
    }
}
