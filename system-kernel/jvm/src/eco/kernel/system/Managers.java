package eco.kernel.system;

import eco.runtime.platform.Manager;
import eco.runtime.DebugOutput;
import eco.runtime.EcoMain;
import eco.runtime.Empty;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;
import java.util.function.Supplier;

/**
 * The eco/system effect-manager hooks: the lowering binds {@code Eco_System_registerManager_<Home>} (the
 * home with {@code .} as {@code _}, Compiler.GenerateMlir.Functions.ecoSystemRegisterManagerSymbol) to
 * {@code registerManager_<Home>()}, which the program's {@code @__eco_register_ports} calls once per
 * eco/system {@code effect module} it reaches, before {@code Platform.worker}.
 *
 * <p>Natively every one of the eight managers is C++, registered with {@code PlatformRuntime} under the
 * module's name (no Elm {@code onEffects} is compiled): System (System/SystemManager.cpp), Terminal
 * (Terminal/TerminalManager.cpp), FileSystem (FileSystem/FileSystemManager.cpp), ChildProcess
 * (ChildProcess/ChildProcessManager.cpp), Socket (Socket/SocketManager.cpp), Socket.Udp
 * (Socket/UdpManager.cpp), Http.Server (HttpServer/HttpServerManager.cpp), WebSocket (WebSocket/WsManager.cpp),
 * all under system-kernel/src/eco-system/.
 *
 * <p><b>Extension point.</b> Each home has a fixed owner class, the kernel class of its package
 * ({@link #OWNERS}). {@code registerManager_<Home>} loads and initialises the owner, whose static
 * initialiser must call {@link #provide}{@code (home, factory)} with the native home string; the factory's
 * manager is then registered with {@code eco.runtime.platform.Managers.register(home, ...)}, which keeps the
 * native dispatch order. A missing owner class, or one that provided nothing, ends the program with
 * {@code eco: eco/system manager '<Home>' is not implemented on the JVM yet (...)} on stderr and status 3,
 * the JVM's status for a runtime defect.
 */
public final class Managers {
    private Managers() {}

    /** Home string -> binary name of the class whose static initialiser provides its manager. */
    static final Map<String, String> OWNERS = Map.of(
            "System", "eco.kernel.system.System",
            "Terminal", "eco.kernel.system.Terminal",
            "FileSystem", "eco.kernel.system.FileSystem",
            "ChildProcess", "eco.kernel.system.ChildProcess",
            "Socket", "eco.kernel.system.Socket",
            "Socket.Udp", "eco.kernel.system.Socket",
            "Http.Server", "eco.kernel.system.HttpServer",
            "WebSocket", "eco.kernel.system.WebSocket");

    private static final Map<String, Supplier<? extends Manager>> FACTORIES = new ConcurrentHashMap<>();

    /**
     * Declares the manager of {@code home} (a native home string, e.g. {@code "Socket.Udp"}); called from the
     * owner class's static initialiser. A later call replaces the factory. Any thread.
     */
    public static void provide(String home, Supplier<? extends Manager> factory) {
        FACTORIES.put(home, factory);
    }

    /** Registers the manager of {@code home} (eco thread), or ends the program if none is available. */
    static Object register(String home) {
        return register(home, OWNERS.get(home));
    }

    /**
     * {@link #register(String)} with {@code owner} (a binary class name, or null) in place of the home's entry
     * in {@link #OWNERS}; package-private so the self-test eco.kernel.system.ManagersTest can reach the
     * missing-owner path now that every home's owner class exists.
     */
    static Object register(String home, String owner) {
        String problem = null;
        if (owner != null) {
            try {
                Class.forName(owner, true, Managers.class.getClassLoader());
            } catch (ClassNotFoundException e) {
                problem = "class " + owner + " is missing";
            }
        }
        Supplier<? extends Manager> f = FACTORIES.get(home);
        if (f == null) {
            if (problem == null) {
                problem = owner == null ? "no owner class" : owner + " provides no manager for it";
            }
            java.lang.System.out.flush();
            DebugOutput.write("eco: eco/system manager '" + home + "' is not implemented on the JVM yet (" + problem
                    + ")\n");
            throw EcoMain.terminate(EcoMain.EXIT_INTERNAL);
        }
        eco.runtime.platform.Managers.register(home, f.get());
        return Empty.INSTANCE;
    }

    /** {@code Eco_System_registerManager_System}. */
    public static Object registerManager_System() {
        return register("System");
    }

    /** {@code Eco_System_registerManager_Terminal}. */
    public static Object registerManager_Terminal() {
        return register("Terminal");
    }

    /** {@code Eco_System_registerManager_FileSystem}. */
    public static Object registerManager_FileSystem() {
        return register("FileSystem");
    }

    /** {@code Eco_System_registerManager_ChildProcess}. */
    public static Object registerManager_ChildProcess() {
        return register("ChildProcess");
    }

    /** {@code Eco_System_registerManager_Socket}. */
    public static Object registerManager_Socket() {
        return register("Socket");
    }

    /** {@code Eco_System_registerManager_Socket_Udp}. */
    public static Object registerManager_Socket_Udp() {
        return register("Socket.Udp");
    }

    /** {@code Eco_System_registerManager_Http_Server}. */
    public static Object registerManager_Http_Server() {
        return register("Http.Server");
    }

    /** {@code Eco_System_registerManager_WebSocket}. */
    public static Object registerManager_WebSocket() {
        return register("WebSocket");
    }
}
