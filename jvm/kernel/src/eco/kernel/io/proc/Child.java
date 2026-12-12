package eco.kernel.io.proc;

import eco.kernel.io.Errno;
import eco.kernel.io.Posix;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.ArrayList;
import java.util.List;
import java.util.function.IntConsumer;

/**
 * A started child process and the parent's ends of its pipes (runtime/src/platform/Spawn.hpp
 * {@code SpawnedChild}), made by {@link #spawn}, which ports {@code spawnChild} (Spawn.cpp:477-678):
 * never {@code fork} (SYS_007).
 *
 * <p>Two ways to start a child. With {@link Posix} available (Linux, native access granted) it is the
 * native one exactly: {@code posix_spawn}/{@code posix_spawnp} with the descriptors duplicated into place,
 * {@code addchdir_np} for the working directory, SIGPIPE/SIGINT/SIGTERM/SIGWINCH at their default
 * disposition, an empty signal mask, {@code POSIX_SPAWN_SETSID} for a new session; the exit is waited for
 * with {@code waitid(WNOWAIT)} on a platform thread and reaped on the eco thread (WaitService.cpp), so the
 * raw wait status, and with it a death by signal, is the native one. Otherwise it is {@link ProcessBuilder}
 * (E8, documented fallback): no new session for a Detached child, and the JDK reports a death by signal
 * {@code n} as exit status {@code 128+n} (see {@link #startWait}); everything else is the same.
 */
public final class Child {
    /** How the child's descriptors 0-2 are connected (Spawn.hpp {@code StdioMode}). */
    public enum Stdio { INHERIT, PIPES, NULL, RUN_PIPES }

    /** 0, or the errno of a start that failed (no child then exists). */
    public int err;
    public long pid = -1;
    /** Posix: the parent's pipe ends, -1 when not a pipe. */
    int inFd = -1, outFd = -1, errFd = -1;
    /** ProcessBuilder fallback: the JDK process. */
    Process process;
    /** Set once the child's status was reaped (Posix): no signal may be sent after it. */
    volatile boolean reaped;

    /** Whether this child was started through {@link Posix}. */
    public boolean posix() {
        return process == null;
    }

    /**
     * Starts {@code spec} with its stdio connected as {@code mode}, in a new session when
     * {@code newSession}. On failure {@link #err} is set and nothing is left open. Eco thread.
     */
    public static Child spawn(SpawnSpec spec, Stdio mode, boolean newSession) {
        return Posix.available() ? spawnPosix(spec, mode, newSession) : spawnJdk(spec, mode);
    }

    private static Child spawnPosix(SpawnSpec spec, Stdio mode, boolean newSession) {
        Child c = new Child();
        int[] in = {-1, -1}, out = {-1, -1}, er = {-1, -1};
        int devNull = -1;
        List<Integer> toClose = new ArrayList<>();
        try {
            if (mode == Stdio.PIPES) {
                in = Posix.pipe();
            }
            if (mode == Stdio.PIPES || mode == Stdio.RUN_PIPES) {
                out = Posix.pipe();
                er = Posix.pipe();
            }
            if (mode == Stdio.NULL || mode == Stdio.RUN_PIPES) {
                devNull = Posix.open("/dev/null", Posix.O_RDWR | Posix.O_CLOEXEC);
                if (devNull < 0) {
                    c.err = -devNull;
                    devNull = -1;
                    return c;
                }
            }
        } catch (IOException e) {
            c.err = Errno.errnoOf(e);
            closeAll(in, out, er, devNull);
            return c;
        }
        int[] stdio = switch (mode) {
            case INHERIT -> new int[] {-1, -1, -1};
            case PIPES -> new int[] {in[0], out[1], er[1]};
            case NULL -> new int[] {devNull, devNull, devNull};
            case RUN_PIPES -> new int[] {devNull, out[1], er[1]};
        };
        List<String> argv = spec.argv();
        List<String> envp = spec.buildEnv(Posix.environ());
        long r = Posix.spawn(spec.shellFile(), spec.searchPath(), argv, envp, stdio,
                spec.inheritCwd ? null : spec.cwd, newSession);
        if (r < 0) {
            c.err = (int) -r;
            closeAll(in, out, er, devNull);
            return c;
        }
        // The child's ends belong to the child now.
        toClose.add(in[0]);
        toClose.add(out[1]);
        toClose.add(er[1]);
        toClose.add(devNull);
        for (int fd : toClose) {
            Posix.close(fd);
        }
        c.pid = r;
        c.inFd = in[1];
        c.outFd = out[0];
        c.errFd = er[0];
        return c;
    }

    private static void closeAll(int[] in, int[] out, int[] er, int devNull) {
        for (int fd : new int[] {in[0], in[1], out[0], out[1], er[0], er[1], devNull}) {
            Posix.close(fd);
        }
    }

    private static Child spawnJdk(SpawnSpec spec, Stdio mode) {
        Child c = new Child();
        ProcessBuilder pb = new ProcessBuilder(spec.argv());
        if (!spec.inheritCwd) {
            pb.directory(new File(spec.cwd));
        }
        if (spec.envMode != SpawnSpec.ENV_INHERIT) {
            java.util.Map<String, String> env = pb.environment();
            if (spec.envMode == SpawnSpec.ENV_REPLACE) {
                env.clear();
            }
            for (String[] kv : spec.env) {
                env.put(kv[0], kv[1]);
            }
        }
        File devNull = new File("/dev/null");
        switch (mode) {
            case INHERIT -> pb.inheritIO();
            case PIPES -> { }
            case NULL -> pb.redirectInput(devNull).redirectOutput(devNull).redirectError(devNull);
            case RUN_PIPES -> pb.redirectInput(devNull);
        }
        try {
            c.process = pb.start();
            c.pid = c.process.pid();
        } catch (IOException e) {
            c.err = jdkErrno(e);
        }
        return c;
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

    /** The child's stdout as a Java stream (External/run): owns the descriptor; null when not a pipe. */
    public InputStream stdout() throws IOException {
        return posix() ? reopenIn(outFd) : process.getInputStream();
    }

    /** The child's stderr as a Java stream; null when not a pipe. */
    public InputStream stderr() throws IOException {
        return posix() ? reopenIn(errFd) : process.getErrorStream();
    }

    /** The child's stdin as a Java stream; null when not a pipe. */
    public OutputStream stdin() throws IOException {
        if (!posix()) {
            return process.getOutputStream();
        }
        if (inFd < 0) {
            return null;
        }
        OutputStream s = new FileOutputStream("/proc/self/fd/" + inFd);
        Posix.close(inFd);
        inFd = -1;
        return s;
    }

    /**
     * A Java stream over pipe end {@code fd}: {@code /proc/self/fd/<fd>} opened anew (a second open
     * description of the same pipe), after which {@code fd} is closed; the stream then owns the pipe.
     * Opening a FIFO for reading does not block while a writer exists, and the child holds the writer.
     */
    private InputStream reopenIn(int fd) throws IOException {
        if (fd < 0) {
            return null;
        }
        InputStream s = new FileInputStream("/proc/self/fd/" + fd);
        Posix.close(fd);
        if (fd == outFd) {
            outFd = -1;
        } else if (fd == errFd) {
            errFd = -1;
        }
        return s;
    }

    /** Closes every pipe end still held here (an abandoned start). */
    public void closePipes() {
        if (posix()) {
            Posix.close(inFd);
            Posix.close(outFd);
            Posix.close(errFd);
            inFd = outFd = errFd = -1;
        } else if (process != null) {
            try {
                process.getOutputStream().close();
                process.getInputStream().close();
                process.getErrorStream().close();
            } catch (IOException ignored) {
                // closing
            }
        }
    }

    /** Sends {@code sig} (SIGTERM or SIGKILL) to the child alone, unless it was already reaped. */
    public void signal(int sig) {
        if (posix()) {
            if (pid > 0 && !reaped) {
                Posix.kill(pid, sig);
            }
        } else if (process != null) {
            if (sig == Posix.SIGKILL) {
                process.destroyForcibly();
            } else {
                process.destroy();
            }
        }
    }

    /**
     * Starts waiting for the child's end on a daemon thread; {@code onEnded} gets, on that thread, the raw
     * wait status (POSIX encoding) or {@code Integer.MIN_VALUE} for a failed wait. Posix: the status is read
     * with {@code waitid(WNOWAIT)} and the child is reaped by {@link #reap} on the eco thread. Fallback: the
     * JDK's exit value {@code v} becomes "exited with v"; the JDK gives {@code 128+n} for a death by signal
     * {@code n}, so such a death reads as an exit with that status.
     */
    public void startWait(IntConsumer onEnded) {
        Thread t = new Thread(() -> {
            if (posix()) {
                int e = Posix.waitidNoWait(pid);
                onEnded.accept(e == 0 ? 0 : Integer.MIN_VALUE);
            } else {
                int v;
                for (;;) {
                    try {
                        v = process.waitFor();
                        break;
                    } catch (InterruptedException ie) {
                        // keep waiting: the wait is the child's, not the thread's
                    }
                }
                onEnded.accept(Posix.exitStatus(v));
            }
        }, "eco-child-wait");
        t.setDaemon(true);
        t.start();
    }

    /**
     * Posix: reaps the child after {@link #startWait} reported its end ({@code tryPopReady},
     * WaitService.cpp:103-128); returns the raw status, or {@code Integer.MIN_VALUE} when it was reaped
     * elsewhere. Eco thread.
     */
    public int reap() {
        long[] r = Posix.waitpid(pid, false);
        reaped = true;
        return r[0] == pid ? (int) r[1] : Integer.MIN_VALUE;
    }

    /** Kills (SIGKILL) and reaps an abandoned child ({@code abandonJob}). */
    public void abandon() {
        signal(Posix.SIGKILL);
        if (posix() && !reaped) {
            Posix.waitpid(pid, true);
            reaped = true;
        }
    }
}
