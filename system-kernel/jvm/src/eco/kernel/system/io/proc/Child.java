package eco.kernel.system.io.proc;

import eco.kernel.system.io.Errno;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.function.LongConsumer;

/**
 * A started child process and the parent's ends of its pipes (runtime/src/platform/Spawn.hpp
 * {@code SpawnedChild}), made by {@link #spawn}, which ports {@code spawnChild} (Spawn.cpp:201-370 on
 * Windows, 477-678 on POSIX): never {@code fork} (SYS_007).
 *
 * <p>The child is started with {@link ProcessBuilder}, the only way the JDK offers (E7: plain Java and the
 * JDK, no native calls, JVM_IO_003). What it cannot do the same way is written down here and in the
 * documented-differences table of design_docs/theory/backend/jvm-backend.md (E8, JVM_E8_001):
 * <ul>
 * <li>JVM difference: no new session. A Detached child ({@code newSession}) stays in the parent's session
 *     and process group ({@code POSIX_SPAWN_SETSID}, Spawn.cpp:655-662, has no JDK equivalent), so a
 *     terminal's Ctrl-C also reaches it.</li>
 * <li>JVM difference: signal dispositions. Native resets SIGPIPE, SIGINT, SIGTERM and SIGWINCH to their
 *     default and empties the mask (Spawn.cpp:637-652). The JDK's launcher also empties the mask, and exec
 *     resets a caught signal, but a signal the JVM itself inherited as ignored (as under {@code nohup})
 *     stays ignored in the child. SIGPIPE is not affected: the JVM catches it.</li>
 * <li>JVM difference: the wait status. The JDK reports a death by signal {@code n} as exit value
 *     {@code 128+n} (see {@link #startWait}), which reads as an exit with that status.</li>
 * <li>JVM difference: the environment's order. The JDK builds the child's environment from a hash map, so
 *     its order is the JDK's, not {@code environ}'s with the new pairs appended ({@code buildEnv},
 *     Spawn.cpp:428-452); the names and values are the same.</li>
 * </ul>
 */
public final class Child {
    /** How the child's descriptors 0-2 are connected (Spawn.hpp {@code StdioMode}). */
    public enum Stdio { INHERIT, PIPES, NULL, RUN_PIPES }

    /** The two signals the kernels send ({@link #signal}), by their POSIX numbers. */
    public static final int SIGKILL = 9, SIGTERM = 15;

    /** Whether this is Windows, where {@code spawnChild} takes its Win32 branch. */
    static final boolean WINDOWS = System.getProperty("os.name", "").toLowerCase(Locale.ROOT).startsWith("windows");
    /** The null device: what {@code open("/dev/null")} opens natively ({@code NUL} on Windows). */
    private static final File NULL_FILE = new File(WINDOWS ? "NUL" : "/dev/null");

    /** The null device as a file to redirect from ({@code /dev/null}; {@code NUL} on Windows). */
    public static File nullDevice() {
        return NULL_FILE;
    }

    /** 0, or the errno of a start that failed (no child then exists). */
    public int err;
    public long pid = -1;
    /** The JDK process; null when the start failed. */
    private Process process;

    /**
     * Starts {@code spec} with its stdio connected as {@code mode}. {@code newSession} (a Detached child)
     * cannot be honoured: see the class comment. On failure {@link #err} is set and nothing is left open.
     * Eco thread.
     */
    public static Child spawn(SpawnSpec spec, Stdio mode, boolean newSession) {
        Child c = new Child();
        ProcessBuilder pb = new ProcessBuilder(WINDOWS ? spec.argvWindows() : spec.argv());
        if (!spec.inheritCwd) {
            pb.directory(new File(spec.cwd));
        }
        if (spec.envMode != SpawnSpec.ENV_INHERIT) {
            List<String> kvs = spec.buildEnv(parentEnv());
            Map<String, String> env = pb.environment();
            env.clear();
            for (String kv : kvs) {
                // A C string ends at its first NUL (Spawn.cpp cstrs), and the child's getenv reads the name
                // of a "K=V" entry up to its first '='.
                int nul = kv.indexOf('\0');
                String s = nul < 0 ? kv : kv.substring(0, nul);
                int eq = s.indexOf('=');
                try {
                    env.put(eq < 0 ? s : s.substring(0, eq), eq < 0 ? "" : s.substring(eq + 1));
                } catch (IllegalArgumentException e) {
                    // JVM difference (Windows): a name the JDK refuses there is left out.
                }
            }
        }
        switch (mode) {
            case INHERIT -> pb.inheritIO();
            case PIPES -> { }
            case NULL -> pb.redirectInput(ProcessBuilder.Redirect.from(NULL_FILE))
                    .redirectOutput(ProcessBuilder.Redirect.DISCARD)
                    .redirectError(ProcessBuilder.Redirect.DISCARD);
            case RUN_PIPES -> pb.redirectInput(ProcessBuilder.Redirect.from(NULL_FILE));
        }
        try {
            c.process = pb.start();
            c.pid = c.process.pid();
        } catch (IOException e) {
            c.err = jdkErrno(e);
        }
        return c;
    }

    /**
     * The process environment as {@code K=V} strings, the parent list {@code buildEnv} starts from. Its order
     * does not matter, since the JDK reorders the child's environment anyway (class comment).
     */
    private static List<String> parentEnv() {
        List<String> out = new ArrayList<>();
        System.getenv().forEach((k, v) -> out.add(k + "=" + v));
        return out;
    }

    /** The errno of a failed {@code ProcessBuilder.start}: its "error=N" detail, else by text. */
    private static int jdkErrno(IOException e) {
        for (Throwable t = e; t != null; t = t.getCause()) {
            String m = t.getMessage();
            if (m != null) {
                java.util.regex.Matcher mt = java.util.regex.Pattern.compile("error(?:=|: )(\\d+)").matcher(m);
                if (mt.find()) {
                    return Integer.parseInt(mt.group(1));
                }
            }
        }
        return Errno.errnoOf(e, Errno.ENOENT);
    }

    /**
     * The child's stdout (an empty stream when it is not a pipe). JVM difference (jvm-backend.md, "Child
     * pipes after its exit"): the JDK drains and closes the child's pipes at its exit unless a read is in
     * progress, so output written later by a grandchild may be lost; the same holds for stderr and stdin.
     */
    public InputStream stdout() {
        return process.getInputStream();
    }

    /** The child's stderr (an empty stream when it is not a pipe). */
    public InputStream stderr() {
        return process.getErrorStream();
    }

    /** The child's stdin (a stream that discards when it is not a pipe). */
    public OutputStream stdin() {
        return process.getOutputStream();
    }

    /** Closes every pipe end still held here (an abandoned start). */
    public void closePipes() {
        if (process == null) {
            return;
        }
        try {
            process.getOutputStream().close();
            process.getInputStream().close();
            process.getErrorStream().close();
        } catch (IOException ignored) {
            // closing
        }
    }

    /**
     * Sends {@code sig} ({@link #SIGTERM} or {@link #SIGKILL}) to the child alone, as {@code kill} does
     * (Spawn.cpp killChild): {@link ProcessHandle#destroy} sends SIGTERM and
     * {@link ProcessHandle#destroyForcibly} SIGKILL on POSIX; both are {@code TerminateProcess} on Windows.
     * Through the handle, not {@link Process#destroy}, which also closes the parent's pipe ends: natively
     * the output the child writes after the signal is still read. Nothing is sent once the JDK has seen the
     * exit ({@code isAlive}), and the handle checks the process's start time, so no signal reaches a reused
     * pid (WaitService's rule: no signal after the reap).
     */
    public void signal(int sig) {
        if (process == null || !process.isAlive()) {
            return;
        }
        ProcessHandle h = process.toHandle();
        if (sig == SIGKILL) {
            h.destroyForcibly();
        } else {
            h.destroy();
        }
    }

    /**
     * Starts waiting for the child's end on a daemon platform thread of its own (WaitService::submit,
     * WaitService.cpp:47-100); {@code onEnded} gets, on that thread, the JDK's exit value: the exit status on
     * POSIX, or {@code 128+n} for a death by signal {@code n} (JVM difference, class comment); the unsigned
     * exit code on Windows (WaitService.cpp:26-28). The JDK reaps the child itself, so the eco thread has
     * no reap to do. {@code waitFor}, not {@code onExit()}: the JDK wakes {@code waitFor} before it drains
     * the child's output pipes, which a grandchild may still hold open.
     */
    public void startWait(LongConsumer onEnded) {
        Thread t = new Thread(() -> {
            int v;
            for (;;) {
                try {
                    v = process.waitFor();
                    break;
                } catch (InterruptedException ie) {
                    // keep waiting: the wait is the child's, not the thread's
                }
            }
            onEnded.accept(WINDOWS ? Integer.toUnsignedLong(v) : v);
        }, "eco-child-wait");
        t.setDaemon(true);
        t.start();
    }

    /** Kills (SIGKILL) an abandoned child ({@code abandonJob}); the JDK reaps it. */
    public void abandon() {
        signal(SIGKILL);
    }
}
