package eco.kernel.platform;

/**
 * The effect-manager table, for kernel packages (design_docs/jvm-backend/kernels-and-platform.md §2 "Effect
 * managers"). A package registers its manager once, before the program's {@code Platform.worker}
 * runs, typically from the registration kernel the compiler's {@code @__eco_register_ports}
 * preamble calls (eco/system's {@code Eco_System_registerManager_<Home>}), or, for an elm/* package
 * manager natively registered by {@code eco_register_all_effect_managers}
 * (elm-kernel-cpp/src/EffectManagerRegistry.cpp:13-22), through {@link #registerBuiltin}.
 */
public final class Managers {
    private Managers() {}

    /**
     * Registers {@code m} as the manager of {@code home} (PlatformRuntime::registerManager,
     * PlatformRuntime.cpp:219): a later registration of the same home replaces the manager but keeps
     * its place in the dispatch order. Eco thread.
     */
    public static void register(String home, Manager m) {
        Effects.registerManager(home, m);
    }

    /** Whether a manager is registered for {@code home}. */
    public static boolean isRegistered(String home) {
        return Effects.hasManager(home);
    }

    /**
     * Declares a built-in manager: one the native runtime registers before {@code main} for every
     * program (Time, Http, Task in that order, EffectManagerRegistry.cpp:13-22). {@code factory} runs
     * at program start, in native order, so the dispatch order of a program with several managers is
     * the native one whatever order the classes load in. {@code home} is one of
     * {@link Effects#BUILTIN_ORDER}. Any thread; normally a static initialiser.
     */
    public static void registerBuiltin(String home, java.util.function.Supplier<Manager> factory) {
        Effects.declareBuiltin(home, factory);
    }
}
