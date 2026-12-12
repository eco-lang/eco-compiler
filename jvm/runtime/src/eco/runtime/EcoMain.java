package eco.runtime;

import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodType;
import java.util.ArrayList;
import java.util.List;
import java.util.function.Consumer;

/**
 * The program entry (sub-plan 03, R3 §3 "Program glue"). The generated {@code main(String[])} calls
 * {@link #run} with a handle to the generated Elm {@code main}. As natively
 * (runtime/src/codegen/eco_entry.cpp:100-170), the program runs on its own thread with a large stack
 * (D6: deep non-tail recursion), its return value is not an exit status, and the process exit code
 * is whatever was recorded with {@link #setExitCode} (0 by default).
 *
 * <p>Exit statuses: the recorded code after a normal end; 1 after {@link Rt#crash} (and
 * {@code Debug.todo}, sub-plan 06); {@link #EXIT_STACK_OVERFLOW} when the Elm thread's stack
 * overflows; {@link #EXIT_INTERNAL} for any other uncaught Java exception (a runtime defect), with
 * its stack trace on stderr.
 */
public final class EcoMain {
    private EcoMain() {}

    /** The exit status after a stack overflow. */
    public static final int EXIT_STACK_OVERFLOW = 2;
    /** The exit status after an uncaught Java exception other than a stack overflow. */
    public static final int EXIT_INTERNAL = 3;
    /** The default stack of the Elm thread, in MiB (system property {@code eco.stack.mb}). */
    public static final long DEFAULT_STACK_MB = 1024;

    private static volatile int exitCode = 0;
    private static volatile String[] programArgs = new String[0];
    private static final List<Runnable> startupHooks = new ArrayList<>();
    private static volatile Consumer<Object> programHandler = v -> {};
    private static volatile Thread ecoThread;

    /** The thread running the Elm program (the eco thread, E4), or null before {@link #run} started it. */
    public static Thread ecoThread() {
        return ecoThread;
    }

    /** Records the exit code the process ends with ({@code eco_set_exit_code}). */
    public static void setExitCode(int code) {
        exitCode = code;
    }

    /** Returns the recorded exit code ({@code eco_get_exit_code}). */
    public static int exitCode() {
        return exitCode;
    }

    /** Returns the command-line arguments {@link #run} was given. */
    public static String[] args() {
        return programArgs.clone();
    }

    /**
     * Adds {@code hook} to run on the Elm thread before {@code main}, in the order added (the JVM
     * place of {@code eco_register_all_effect_managers}, used by sub-plan 06).
     */
    public static synchronized void addStartupHook(Runnable hook) {
        startupHooks.add(hook);
    }

    /**
     * Sets what is done with the value {@code main} returns, on the Elm thread after it returns
     * (default: nothing, as for an {@code Html.text} main). Sub-plan 06 sets it if a worker needs it.
     */
    public static void setProgramHandler(Consumer<Object> handler) {
        programHandler = handler;
    }

    /** The stack size of the Elm thread in bytes: {@code eco.stack.mb} MiB, default {@link #DEFAULT_STACK_MB}. */
    static long stackBytes() {
        long mb = DEFAULT_STACK_MB;
        String p = System.getProperty("eco.stack.mb");
        if (p != null) {
            try {
                mb = Long.parseLong(p.trim());
            } catch (NumberFormatException e) {
                System.err.println("eco: ignoring -Deco.stack.mb=" + p + " (not a number)");
            }
        }
        return Math.max(1, mb) << 20;
    }

    /**
     * Runs {@code programMain} (the generated Elm {@code main}, type {@code ()Object}) on a thread with
     * a large stack, then flushes stdout and stderr and exits the process with the recorded exit code.
     * Never returns normally.
     */
    public static void run(MethodHandle programMain, String[] args) {
        programArgs = args.clone();
        MethodHandle main = programMain.asType(MethodType.methodType(Object.class));
        Throwable[] failure = new Throwable[1];
        Runnable body = () -> {
            try {
                List<Runnable> hooks;
                synchronized (EcoMain.class) {
                    hooks = new ArrayList<>(startupHooks);
                }
                for (Runnable h : hooks) {
                    h.run();
                }
                Object value = (Object) main.invokeExact();
                programHandler.accept(value);
            } catch (Throwable t) {
                failure[0] = t;
            }
        };
        long stack = stackBytes();
        Thread t = new Thread(null, body, "eco-main", stack);
        ecoThread = t;
        t.start();
        boolean interrupted = false;
        while (true) {
            try {
                t.join();
                break;
            } catch (InterruptedException e) {
                interrupted = true;
            }
        }
        if (interrupted) {
            Thread.currentThread().interrupt();
        }
        Throwable f = failure[0];
        if (f instanceof StackOverflowError) {
            flushStdout();
            DebugOutput.write("Elm runtime error: stack overflow: the program recursed deeper than the "
                    + (stack >> 20) + " MiB stack of its thread allows (run java with -Deco.stack.mb=<MiB> "
                    + "to give it more)\n");
            throw terminate(EXIT_STACK_OVERFLOW);
        }
        if (f != null) {
            flushStdout();
            java.io.StringWriter sw = new java.io.StringWriter();
            f.printStackTrace(new java.io.PrintWriter(sw));
            DebugOutput.write("Elm runtime error: internal error in the JVM runtime: " + sw);
            throw terminate(EXIT_INTERNAL);
        }
        throw terminate(exitCode);
    }

    private static final List<Runnable> exitHooks = new ArrayList<>();

    /**
     * Adds {@code hook} to run when the process ends through {@link #terminate} (every end: a normal
     * end, {@link #exit}, a crash), latest added first, as C {@code atexit} handlers run under the
     * native {@code std::exit}. For kernels that must restore something outside the program (a
     * terminal mode, a temporary file). A hook must not run Elm code; one that throws is skipped.
     * Any thread.
     */
    public static synchronized void addExitHook(Runnable hook) {
        exitHooks.add(hook);
    }

    /**
     * Ends the process now with {@code code}, whatever is still pending (holds, timers, service work):
     * the exit kernels' behaviour ({@code System.exit}, system-kernel-cpp/src/eco-system/System/
     * System.cpp:284-296: record the code, {@code fflush(nullptr)}, {@code std::exit}). Never returns.
     */
    public static Error exit(int code) {
        setExitCode(code);
        throw terminate(code);
    }

    /** Flushes {@code System.out}. */
    static void flushStdout() {
        System.out.flush();
    }

    /**
     * Flushes stdout then stderr, runs the exit hooks ({@link #addExitHook}), flushes again and ends
     * the process with {@code code}, as {@code eco_terminate_process} does (RuntimeExports.cpp:3202:
     * {@code cout}, {@code cerr}, {@code fflush(nullptr)}, {@code std::exit}). Never returns; the result type
     * lets a caller write {@code throw terminate(code)}.
     */
    public static Error terminate(int code) {
        System.out.flush();
        System.err.flush();
        List<Runnable> hooks;
        synchronized (EcoMain.class) {
            hooks = new ArrayList<>(exitHooks);
            exitHooks.clear();
        }
        for (int i = hooks.size() - 1; i >= 0; i--) {
            try {
                hooks.get(i).run();
            } catch (RuntimeException e) {
                // atexit has no way to report either; the exit goes on.
            }
        }
        System.out.flush();
        System.err.flush();
        Runtime.getRuntime().halt(code);
        return new AssertionError("unreachable: Runtime.halt returned");
    }
}
