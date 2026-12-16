package eco.kernel.system;

import eco.runtime.platform.KSlot;
import eco.kernel.system.io.Signals;
import eco.runtime.platform.EventLoop;
import eco.runtime.platform.Manager;
import eco.runtime.platform.Router;
import eco.runtime.platform.Task;
import eco.runtime.platform.Tasks;
import eco.runtime.Closure;
import eco.runtime.Cons;
import eco.runtime.Custom;
import eco.runtime.EcoMain;
import eco.runtime.Empty;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import java.util.Map;

/**
 * eco/system's {@code System} kernel and effect manager (system-kernel/src/eco-system/System/System.cpp,
 * SystemExports.cpp, SystemManager.cpp). NB: inside package {@code eco.kernel.eco} this class shadows
 * {@code java.lang.System}, which must be written in full there.
 *
 * <p><b>The startup environment</b> ({@code environmentNow}, {@code environment}) is
 * {@code ( ( platform, arch, applicationPath ), ( argv, startMillis ), ( stdinId, stdoutId, stderrId ) )}:
 * <ul>
 *   <li>{@code platform}, {@code arch}: Node's {@code process.platform} / {@code process.arch} spellings
 *       (System.cpp:48-95), from {@code os.name} / {@code os.arch}, or {@code "unknown"};
 *   <li>{@code applicationPath}: natively the executable (/proc/self/exe). On the JVM it is the program's jar,
 *       absolute: the system property {@code eco.application.path} when set; else the jar named by
 *       {@code java -jar}, or the jar holding the main class named on the command line (the first word of
 *       {@code sun.java.command}); else the {@code java} executable (ProcessHandle). So
 *       {@code <dir of applicationPath>/../share/...} lookups work for a bundled jar, and reading it reads the
 *       program;
 *   <li>{@code argv}: natively the whole C argv, program first. On the JVM: {@code applicationPath}
 *       followed by the program's arguments ({@code EcoMain.args()}); the {@code java} launcher's own words
 *       (options, class path, main class) are not the program's;
 *   <li>{@code startMillis}: the wall clock when the value is built;
 *   <li>the stdio stream-pair ids: {@code eco.kernel.system.io.stream.Streams.stdioIds()} (WP J), 0 while that class
 *       is absent (natively 0 means "could not be made").
 * </ul>
 * {@code getEnvironmentVariables} lists the environment in the order the process holds it
 * (/proc/self/environ, each entry split at its first {@code =}, none-{@code =} entries with the empty value),
 * falling back to {@code java.lang.System.getenv()} where that file is unreadable.
 *
 * <p>{@code exitWithCode} records the code and ends the process at once ({@code EcoMain.exit}: stdout and
 * stderr flushed, exit hooks run, pending work abandoned); {@code setExitCode} only records it.
 */
public final class System {
    private System() {}

    static {
        Managers.provide("System", SystemManager::new);
    }

    // =============================================================================================
    // Kernels
    // =============================================================================================

    /** {@code Eco_Kernel_System_environmentNow : Json.Value -> Environment tuple}; the argument is ignored. */
    public static Object environmentNow(Object json) {
        return environmentValue();
    }

    /** {@code Eco_Kernel_System_environment : Task Never Environment tuple}, built each time it runs. */
    public static Object environment() {
        return Tasks.sync(() -> Task.succeed(environmentValue()));
    }

    /** {@code Eco_Kernel_System_getEnvironmentVariables : Task Never (List ( String, String ))}. */
    public static Object getEnvironmentVariables() {
        return Tasks.sync(() -> {
            List<String[]> vars = environmentVariables();
            Object list = Empty.INSTANCE;
            for (int i = vars.size() - 1; i >= 0; i--) {
                String[] kv = vars.get(i);
                list = Shapes.cons(Rt.tuple2(Rt.fromJavaString(kv[0]), Rt.fromJavaString(kv[1])), list);
            }
            return Task.succeed(list);
        });
    }

    /** {@code Eco_Kernel_System_exitWithCode : Int -> Task Never ()}: ends the process when run. */
    public static Object exitWithCode(long code) {
        return Tasks.sync(() -> {
            throw EcoMain.exit((int) code);
        });
    }

    /** {@code Eco_Kernel_System_setExitCode : Int -> Task Never ()}. */
    public static Object setExitCode(long code) {
        return Tasks.sync(() -> {
            EcoMain.setExitCode((int) code);
            return Task.succeed(Empty.INSTANCE);
        });
    }

    /** {@code Eco_Kernel_System_rearmEmptyEventLoop : Task Never ()}. */
    public static Object rearmEmptyEventLoop() {
        return Tasks.sync(() -> {
            emptyLoopArmed = true;
            return Task.succeed(Empty.INSTANCE);
        });
    }

    // =============================================================================================
    // The environment
    // =============================================================================================

    static Object environmentValue() {
        String app = applicationPath();
        Object argv = Empty.INSTANCE;
        String[] args = EcoMain.args();
        for (int i = args.length - 1; i >= 0; i--) {
            argv = Shapes.cons(Rt.fromJavaString(args[i]), argv);
        }
        argv = Shapes.cons(Rt.fromJavaString(app), argv);
        long[] ids = stdioIds();
        Object names = Rt.tuple3(Rt.fromJavaString(platformName()), Rt.fromJavaString(archName()),
                Rt.fromJavaString(app));
        Object argsTime = Shapes.tuple2OJ(argv, java.lang.System.currentTimeMillis());
        Object stdio = Shapes.tuple3JJJ(ids[0], ids[1], ids[2]);
        return Rt.tuple3(names, argsTime, stdio);
    }

    /** Node's {@code process.platform} for {@code os.name}. */
    static String platformName() {
        String os = java.lang.System.getProperty("os.name", "").toLowerCase(Locale.ROOT);
        if (os.startsWith("windows")) {
            return "win32";
        }
        if (os.startsWith("mac") || os.startsWith("darwin")) {
            return "darwin";
        }
        if (os.startsWith("linux")) {
            return "linux";
        }
        if (os.startsWith("freebsd")) {
            return "freebsd";
        }
        if (os.startsWith("openbsd")) {
            return "openbsd";
        }
        if (os.startsWith("sunos") || os.startsWith("solaris")) {
            return "sunos";
        }
        if (os.startsWith("aix")) {
            return "aix";
        }
        return "unknown";
    }

    /** Node's {@code process.arch} for {@code os.arch}. */
    static String archName() {
        String a = java.lang.System.getProperty("os.arch", "").toLowerCase(Locale.ROOT);
        return switch (a) {
            case "amd64", "x86_64" -> "x64";
            case "aarch64", "arm64" -> "arm64";
            case "x86", "i386", "i486", "i586", "i686" -> "ia32";
            case "arm" -> "arm";
            case "ppc64", "ppc64le" -> "ppc64";
            case "ppc" -> "ppc";
            case "s390x" -> "s390x";
            case "s390" -> "s390";
            case "mipsel" -> "mipsel";
            case "mips" -> "mips";
            case "riscv64" -> "riscv64";
            default -> "unknown";
        };
    }

    private static String appPathCache;

    /** The program's path, as the class comment says. */
    static String applicationPath() {
        String c = appPathCache;
        if (c == null) {
            c = computeApplicationPath();
            appPathCache = c;
        }
        return c;
    }

    private static String computeApplicationPath() {
        String prop = java.lang.System.getProperty("eco.application.path");
        if (prop != null && !prop.isEmpty()) {
            return Path.of(prop).toAbsolutePath().normalize().toString();
        }
        String cmd = java.lang.System.getProperty("sun.java.command", "");
        String first = cmd.isEmpty() ? "" : cmd.split(" ", 2)[0];
        if (!first.isEmpty()) {
            try {
                Path p = Path.of(first);
                if (first.endsWith(".jar") && Files.isRegularFile(p)) {
                    return p.toAbsolutePath().normalize().toString();
                }
            } catch (RuntimeException e) {
                // not a path
            }
            try {
                Class<?> main = Class.forName(first, false, ClassLoader.getSystemClassLoader());
                var src = main.getProtectionDomain().getCodeSource();
                if (src != null) {
                    Path p = Path.of(src.getLocation().toURI());
                    if (Files.isRegularFile(p)) {
                        return p.toAbsolutePath().normalize().toString();
                    }
                }
            } catch (ReflectiveOperationException | LinkageError | java.net.URISyntaxException
                    | RuntimeException e) {
                // not a class on the class path
            }
        }
        return ProcessHandle.current().info().command().orElse("");
    }

    /** The process's environment in its own order (class comment). */
    static List<String[]> environmentVariables() {
        List<String[]> out = new ArrayList<>();
        try {
            byte[] all = Files.readAllBytes(Path.of("/proc/self/environ"));
            int start = 0;
            while (start < all.length) {
                int end = start;
                while (end < all.length && all[end] != 0) {
                    end++;
                }
                String entry = new String(all, start, end - start, StandardCharsets.UTF_8);
                int eq = entry.indexOf('=');
                out.add(eq < 0 ? new String[] {entry, ""} : new String[] {entry.substring(0, eq), entry.substring(eq + 1)});
                start = end + 1;
            }
            return out;
        } catch (java.io.IOException | RuntimeException e) {
            out.clear();
        }
        for (Map.Entry<String, String> e : java.lang.System.getenv().entrySet()) {
            out.add(new String[] {e.getKey(), e.getValue()});
        }
        return out;
    }

    private static MethodHandle stdioIdsHandle;
    private static boolean stdioIdsLooked;

    /**
     * The ids of the stdin, stdout and stderr stream pairs: {@code eco.kernel.system.io.stream.Streams.stdioIds()}
     * (work package J, which makes them once and pins them), or {0, 0, 0} while that class is absent.
     */
    private static long[] stdioIds() {
        if (!stdioIdsLooked) {
            stdioIdsLooked = true;
            try {
                Class<?> c = Class.forName("eco.kernel.system.io.stream.Streams");
                stdioIdsHandle = MethodHandles.publicLookup().findStatic(c, "stdioIds", MethodType.methodType(long[].class));
            } catch (ReflectiveOperationException | LinkageError e) {
                stdioIdsHandle = null;
            }
        }
        if (stdioIdsHandle == null) {
            return new long[3];
        }
        try {
            return (long[]) stdioIdsHandle.invokeExact();
        } catch (RuntimeException | Error e) {
            throw e;
        } catch (Throwable t) {
            throw new IllegalStateException(t);
        }
    }

    // =============================================================================================
    // The "System" effect manager (SystemManager.cpp)
    // =============================================================================================

    /** The one arming flag of {@code onEmptyEventLoop} (SystemManager.cpp: starts set, cleared by a delivery). */
    static boolean emptyLoopArmed = true;

    /** MySub constructor tags: OnEmptyEventLoop 0, OnSignalInterrupt 1, OnSignalTerminate 2. */
    static final int SUB_EMPTY = 0, SUB_INT = 1, SUB_TERM = 2, SUB_COUNT = 3;

    /**
     * {@code type MyCmd msg = Execute (Task Never ())}: each command's task is spawned as a process of its own,
     * the batch last first as natively, then the run queue drained. {@code MySub}: the msgs of each kind are
     * kept; SIGINT / SIGTERM listeners exist exactly while their kind has subscriptions; the quiescence
     * listener is added at the first {@code OnEmptyEventLoop} and never removed, and fires once per arming.
     */
    static final class SystemManager implements Manager {
        private Router router;
        private List<List<Object>> msgs = List.of(List.of(), List.of(), List.of());
        private long sigint;
        private long sigterm;
        private boolean quiescenceRegistered;

        @Override
        public Task onEffects(Router r, List<Object> cmds, List<Object> subs, Object state) {
            router = r;
            List<List<Object>> wanted = List.of(new ArrayList<>(), new ArrayList<>(), new ArrayList<>());
            for (Object o : subs) { // in subscription order, as natively (OnEmptyEventLoopTwoSubsTest)
                Custom sub = (Custom) o;
                if (sub.tag() >= 0 && sub.tag() < SUB_COUNT) {
                    wanted.get(sub.tag()).add(sub);   // the sub: its msg is read in its kind on delivery
                }
            }
            msgs = wanted;
            sigint = reconcile("INT", !msgs.get(SUB_INT).isEmpty(), sigint, SUB_INT);
            sigterm = reconcile("TERM", !msgs.get(SUB_TERM).isEmpty(), sigterm, SUB_TERM);
            if (!msgs.get(SUB_EMPTY).isEmpty() && !quiescenceRegistered) {
                quiescenceRegistered = true;
                EventLoop.addQuiescenceListener(this::onQuiescent);
            }
            boolean spawned = false;
            for (int i = cmds.size() - 1; i >= 0; i--) {
                Custom cmd = (Custom) cmds.get(i);
                EventLoop.rawSpawn((Task) cmd.get(0));
                spawned = true;
            }
            if (spawned) {
                EventLoop.drain();
            }
            return Task.succeed(state);
        }

        private long reconcile(String signal, boolean want, long listener, int which) {
            if (want && listener == 0) {
                return Signals.addListener(signal, name -> deliver(which));
            }
            if (!want && listener != 0) {
                Signals.removeListener(listener);
                return 0;
            }
            return listener;
        }

        private boolean onQuiescent() {
            if (!emptyLoopArmed || msgs.get(SUB_EMPTY).isEmpty()) {
                return false;
            }
            emptyLoopArmed = false;
            deliver(SUB_EMPTY);
            return true;
        }

        /** Sends each msg of kind {@code which}, as on entry, to the program, draining after each. */
        private void deliver(int which) {
            if (router == null) {
                return;
            }
            Router r = router;
            for (Object sub : List.copyOf(msgs.get(which))) {
                r.sendToApp(new KSlot().setFrom((Custom) sub, 0));
                EventLoop.drain();
            }
        }

        @Override
        public boolean hasCmdMap() {
            return true;
        }

        @Override
        public Object cmdMap(Object tagger, Object cmd) {
            return cmd;
        }

        @Override
        public boolean hasSubMap() {
            return true;
        }

        @Override
        public Object subMap(Object tagger, Object sub) {
            Custom s = (Custom) sub;
            // The message in its own kind through the tagger, and the result kept in its kind.
            KSlot m = new KSlot().setFrom(s, 0).mapBy(tagger);
            return switch (m.kind) {
                case Shapes.KIND_INT -> Shapes.customJ(s.tag(), m.j());
                case Shapes.KIND_FLOAT -> Shapes.customD(s.tag(), m.d());
                case Shapes.KIND_CHAR -> Shapes.customC(s.tag(), m.c());
                default -> Shapes.custom(s.tag(), m.ref);
            };
        }
    }
}
