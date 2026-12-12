package eco.kernel.io;

import java.io.IOException;
import java.lang.foreign.Arena;
import java.lang.foreign.FunctionDescriptor;
import java.lang.foreign.Linker;
import java.lang.foreign.MemoryLayout;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.SymbolLookup;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.VarHandle;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import java.util.Optional;
import java.util.jar.JarFile;

/**
 * The libc calls the eco kernels make through the FFM API (java.lang.foreign), for the POSIX behaviour
 * that tests pin and the JDK does not offer (plans/jvm-phase2-00-master.md E7): starting a child with
 * {@code posix_spawn} so that its wait status, session ({@code POSIX_SPAWN_SETSID}) and signal
 * dispositions are the native ones (runtime/src/platform/Spawn.cpp), waiting for it ({@code waitid}
 * with {@code WNOWAIT}, then {@code waitpid}, as WaitService.cpp), signalling it, the pipes and the
 * {@code poll} loop of a run's output collector (ChildProcess.cpp), and {@code statx} for the stat
 * fields NIO lacks ({@code st_blksize}, {@code st_blocks}). No JNI, no third-party code.
 *
 * <p><b>When it is used.</b> Only on Linux (the constants and struct layouts here are glibc's, x86-64
 * and aarch64 alike), and only when native access was granted to the class path: a JVM started with
 * {@code --enable-native-access=ALL-UNNAMED} (on the command line or in {@code JDK_JAVA_OPTIONS}),
 * or from a jar whose manifest has {@code Enable-Native-Access}. Without that grant the JDK would
 * print a warning on stderr at the first downcall, which a program's output must not contain, so the
 * class then stays off. The system property {@code eco.posix} forces it: {@code on} or {@code off}.
 * When it is off, or the libc lookup fails, {@link #available()} is false and every kernel uses its
 * documented JDK fallback (ProcessBuilder, path-based handle operations): the program still runs.
 *
 * <p>Owned by the FileSystem/ChildProcess port (plans/jvm-phase2-05-eco-kernels.md WP K); other
 * agents ask the owner to add calls. Every method may be called from any thread; blocking calls
 * ({@link #waitidNoWait}, {@link #poll}, {@link #read}) belong on platform threads.
 */
@SuppressWarnings("restricted")
public final class Posix {
    private Posix() {}

    // glibc / Linux constants (x86-64 and aarch64 share them).
    public static final int O_RDONLY = 0, O_WRONLY = 1, O_RDWR = 2, O_CLOEXEC = 0x80000, O_NONBLOCK = 0x800;
    public static final int SIGINT = 2, SIGKILL = 9, SIGPIPE = 13, SIGTERM = 15, SIGWINCH = 28;
    public static final short POLLIN = 0x1, POLLERR = 0x8, POLLHUP = 0x10, POLLNVAL = 0x20;
    static final short POSIX_SPAWN_SETSIGDEF = 0x04, POSIX_SPAWN_SETSIGMASK = 0x08, POSIX_SPAWN_SETSID = 0x80;
    static final int P_PID = 1, WEXITED = 4, WNOWAIT = 0x01000000, WNOHANG = 1;
    static final int AT_FDCWD = -100, AT_SYMLINK_NOFOLLOW = 0x100, STATX_BASIC_STATS = 0x7ff, STATX_BTIME = 0x800;

    private static final boolean AVAILABLE;
    private static final String REASON;
    private static Linker linker;
    private static SymbolLookup libc;
    private static MemoryLayout captureLayout;
    private static VarHandle errnoHandle;
    private static MethodHandle hPipe2, hClose, hRead, hWrite, hPoll, hKill, hWaitid, hWaitpid, hOpen, hStatx;
    private static MethodHandle hFaInit, hFaDestroy, hFaDup2, hFaChdir, hAttrInit, hAttrDestroy, hAttrFlags,
            hAttrSigDefault, hAttrSigMask, hSigEmpty, hSigAdd, hSpawn, hSpawnp;

    static {
        String reason = null;
        if (!System.getProperty("os.name", "").toLowerCase(Locale.ROOT).startsWith("linux")) {
            reason = "not Linux";
        } else if (!nativeAccessGranted()) {
            reason = "native access not granted (run java with --enable-native-access=ALL-UNNAMED)";
        } else {
            try {
                bind();
            } catch (Throwable t) {
                reason = "libc lookup failed: " + t;
            }
        }
        AVAILABLE = reason == null;
        REASON = reason == null ? "" : reason;
    }

    /** Whether the libc calls here can be used (see the class comment). */
    public static boolean available() {
        return AVAILABLE;
    }

    /** Why {@link #available()} is false, or "". */
    public static String unavailableReason() {
        return REASON;
    }

    private static boolean nativeAccessGranted() {
        String force = System.getProperty("eco.posix", "auto");
        if (force.equals("on") || force.equals("1") || force.equals("true")) {
            return true;
        }
        if (force.equals("off") || force.equals("0") || force.equals("false")) {
            return false;
        }
        Optional<String[]> args = ProcessHandle.current().info().arguments();
        if (args.isPresent()) {
            for (String a : args.get()) {
                if (a.startsWith("--enable-native-access")) {
                    return true;
                }
            }
        }
        for (String var : new String[] {"JDK_JAVA_OPTIONS", "JAVA_TOOL_OPTIONS"}) {
            String v = System.getenv(var);
            if (v != null && v.contains("--enable-native-access")) {
                return true;
            }
        }
        try {
            URL loc = Posix.class.getProtectionDomain().getCodeSource().getLocation();
            if (loc != null && loc.getPath().endsWith(".jar")) {
                try (JarFile jf = new JarFile(new java.io.File(loc.toURI()))) {
                    var mf = jf.getManifest();
                    if (mf != null && mf.getMainAttributes().getValue("Enable-Native-Access") != null) {
                        return true;
                    }
                }
            }
        } catch (Exception e) {
            // no grant found
        }
        return false;
    }

    private static MethodHandle fn(String name, boolean errno, ValueLayout ret, ValueLayout... args) {
        MemorySegment addr = libc.find(name).orElseThrow(() -> new UnsatisfiedLinkError(name));
        FunctionDescriptor d = ret == null ? FunctionDescriptor.ofVoid(args) : FunctionDescriptor.of(ret, args);
        return errno ? linker.downcallHandle(addr, d, Linker.Option.captureCallState("errno"))
                : linker.downcallHandle(addr, d);
    }

    private static void bind() {
        linker = Linker.nativeLinker();
        libc = linker.defaultLookup();
        captureLayout = Linker.Option.captureStateLayout();
        errnoHandle = captureLayout.varHandle(MemoryLayout.PathElement.groupElement("errno"));
        ValueLayout I = ValueLayout.JAVA_INT, L = ValueLayout.JAVA_LONG, A = ValueLayout.ADDRESS,
                S = ValueLayout.JAVA_SHORT;
        hPipe2 = fn("pipe2", true, I, A, I);
        hClose = fn("close", true, I, I);
        hRead = fn("read", true, L, I, A, L);
        hWrite = fn("write", true, L, I, A, L);
        hPoll = fn("poll", true, I, A, L, I);
        hKill = fn("kill", true, I, I, I);
        hWaitid = fn("waitid", true, I, I, I, A, I);
        hWaitpid = fn("waitpid", true, I, I, A, I);
        hOpen = fn("open", true, I, A, I, I);
        hStatx = fn("statx", true, I, I, A, I, I, A);
        hFaInit = fn("posix_spawn_file_actions_init", false, I, A);
        hFaDestroy = fn("posix_spawn_file_actions_destroy", false, I, A);
        hFaDup2 = fn("posix_spawn_file_actions_adddup2", false, I, A, I, I);
        hFaChdir = fn("posix_spawn_file_actions_addchdir_np", false, I, A, A);
        hAttrInit = fn("posix_spawnattr_init", false, I, A);
        hAttrDestroy = fn("posix_spawnattr_destroy", false, I, A);
        hAttrFlags = fn("posix_spawnattr_setflags", false, I, A, S);
        hAttrSigDefault = fn("posix_spawnattr_setsigdefault", false, I, A, A);
        hAttrSigMask = fn("posix_spawnattr_setsigmask", false, I, A, A);
        hSigEmpty = fn("sigemptyset", false, I, A);
        hSigAdd = fn("sigaddset", false, I, A, I);
        hSpawn = fn("posix_spawn", false, I, A, A, A, A, A, A);
        hSpawnp = fn("posix_spawnp", false, I, A, A, A, A, A, A);
        // `environ` is read only when a child is spawned; its absence is not fatal (System.getenv is the fallback).
    }

    private static void need() {
        if (!AVAILABLE) {
            throw new IllegalStateException("eco.kernel.io.Posix is not available: " + REASON);
        }
    }

    /** The result of a call that sets errno: {@code value}, and {@code errno} when the call failed. */
    public record Ret(long value, int errno) {
        public boolean failed() {
            return value < 0;
        }
    }

    private static int errnoOf(MemorySegment cap) {
        return (int) errnoHandle.get(cap, 0L);
    }

    // =============================================================================================
    // Plain calls
    // =============================================================================================

    /** {@code pipe2(fds, O_CLOEXEC)}: returns {read, write}, or throws IOException with the errno text. */
    public static int[] pipe() throws IOException {
        need();
        try (Arena a = Arena.ofConfined()) {
            MemorySegment fds = a.allocate(ValueLayout.JAVA_INT, 2);
            MemorySegment cap = a.allocate(captureLayout);
            int rc = (int) hPipe2.invokeExact(cap, fds, O_CLOEXEC);
            if (rc != 0) {
                throw new IOException(Errno.strerror(errnoOf(cap)));
            }
            return new int[] {fds.getAtIndex(ValueLayout.JAVA_INT, 0), fds.getAtIndex(ValueLayout.JAVA_INT, 1)};
        } catch (IOException | RuntimeException | Error e) {
            throw e;
        } catch (Throwable t) {
            throw new IllegalStateException(t);
        }
    }

    /** {@code close(fd)}; -1 is ignored. Returns 0 or the errno. */
    public static int close(int fd) {
        if (fd < 0) {
            return 0;
        }
        need();
        try (Arena a = Arena.ofConfined()) {
            MemorySegment cap = a.allocate(captureLayout);
            int rc = (int) hClose.invokeExact(cap, fd);
            return rc == 0 ? 0 : errnoOf(cap);
        } catch (Throwable t) {
            throw rethrow(t);
        }
    }

    /** {@code open(path, flags, 0666)}: the fd, or -errno. */
    public static int open(String path, int flags) {
        need();
        try (Arena a = Arena.ofConfined()) {
            MemorySegment cap = a.allocate(captureLayout);
            int rc = (int) hOpen.invokeExact(cap, a.allocateFrom(path, StandardCharsets.UTF_8), flags, 0666);
            return rc >= 0 ? rc : -errnoOf(cap);
        } catch (Throwable t) {
            throw rethrow(t);
        }
    }

    /** {@code read(fd, buf, len)} into {@code dst[0..len)}: bytes read, 0 at EOF, or -errno. Blocking. */
    public static long read(int fd, byte[] dst, int len) {
        need();
        try (Arena a = Arena.ofConfined()) {
            MemorySegment buf = a.allocate(Math.max(1, len));
            MemorySegment cap = a.allocate(captureLayout);
            long n = (long) hRead.invokeExact(cap, fd, buf, (long) len);
            if (n < 0) {
                return -errnoOf(cap);
            }
            MemorySegment.copy(buf, ValueLayout.JAVA_BYTE, 0, dst, 0, (int) n);
            return n;
        } catch (Throwable t) {
            throw rethrow(t);
        }
    }

    /** {@code write(fd, src[0..len))}: bytes written or -errno. */
    public static long write(int fd, byte[] src, int off, int len) {
        need();
        try (Arena a = Arena.ofConfined()) {
            MemorySegment buf = a.allocate(Math.max(1, len));
            MemorySegment.copy(src, off, buf, ValueLayout.JAVA_BYTE, 0, len);
            MemorySegment cap = a.allocate(captureLayout);
            long n = (long) hWrite.invokeExact(cap, fd, buf, (long) len);
            return n >= 0 ? n : -errnoOf(cap);
        } catch (Throwable t) {
            throw rethrow(t);
        }
    }

    /**
     * {@code poll} over {@code fds} with {@code events} (one per fd), {@code timeoutMs} (-1 forever).
     * Returns the revents per fd, or null when poll failed with EINTR (the caller retries); throws on
     * any other failure.
     */
    public static short[] poll(int[] fds, short[] events, int timeoutMs) throws IOException {
        need();
        try (Arena a = Arena.ofConfined()) {
            MemorySegment p = a.allocate(8L * fds.length, 4);
            for (int i = 0; i < fds.length; i++) {
                p.set(ValueLayout.JAVA_INT, 8L * i, fds[i]);
                p.set(ValueLayout.JAVA_SHORT, 8L * i + 4, events[i]);
                p.set(ValueLayout.JAVA_SHORT, 8L * i + 6, (short) 0);
            }
            MemorySegment cap = a.allocate(captureLayout);
            int rc = (int) hPoll.invokeExact(cap, p, (long) fds.length, timeoutMs);
            if (rc < 0) {
                int e = errnoOf(cap);
                if (e == Errno.EINTR) {
                    return null;
                }
                throw new IOException(Errno.strerror(e));
            }
            short[] rev = new short[fds.length];
            for (int i = 0; i < fds.length; i++) {
                rev[i] = p.get(ValueLayout.JAVA_SHORT, 8L * i + 6);
            }
            return rev;
        } catch (IOException | RuntimeException | Error e) {
            throw e;
        } catch (Throwable t) {
            throw new IllegalStateException(t);
        }
    }

    /** {@code kill(pid, sig)}: 0 or the errno. */
    public static int kill(long pid, int sig) {
        need();
        try (Arena a = Arena.ofConfined()) {
            MemorySegment cap = a.allocate(captureLayout);
            int rc = (int) hKill.invokeExact(cap, (int) pid, sig);
            return rc == 0 ? 0 : errnoOf(cap);
        } catch (Throwable t) {
            throw rethrow(t);
        }
    }

    /**
     * Blocks until child {@code pid} has ended, leaving it a zombie ({@code waitid(P_PID, pid, WEXITED |
     * WNOWAIT)}, WaitService.cpp:74-89), retrying EINTR. Returns 0, or the errno (ECHILD).
     */
    public static int waitidNoWait(long pid) {
        need();
        try (Arena a = Arena.ofConfined()) {
            MemorySegment info = a.allocate(128, 8);
            MemorySegment cap = a.allocate(captureLayout);
            for (;;) {
                int rc = (int) hWaitid.invokeExact(cap, P_PID, (int) pid, info, WEXITED | WNOWAIT);
                if (rc == 0) {
                    return 0;
                }
                int e = errnoOf(cap);
                if (e != Errno.EINTR) {
                    return e;
                }
            }
        } catch (Throwable t) {
            throw rethrow(t);
        }
    }

    /**
     * Reaps child {@code pid} with {@code waitpid(pid, &status, block ? 0 : WNOHANG)}, retrying EINTR.
     * Returns {@code {r, status}}: r the pid reaped, 0 (still running), or -errno.
     */
    public static long[] waitpid(long pid, boolean block) {
        need();
        try (Arena a = Arena.ofConfined()) {
            MemorySegment st = a.allocate(ValueLayout.JAVA_INT);
            MemorySegment cap = a.allocate(captureLayout);
            for (;;) {
                int r = (int) hWaitpid.invokeExact(cap, (int) pid, st, block ? 0 : WNOHANG);
                if (r >= 0) {
                    return new long[] {r, st.get(ValueLayout.JAVA_INT, 0)};
                }
                int e = errnoOf(cap);
                if (e != Errno.EINTR) {
                    return new long[] {-e, 0};
                }
            }
        } catch (Throwable t) {
            throw rethrow(t);
        }
    }

    /** {@code WIFEXITED(status)}. */
    public static boolean wifexited(int status) {
        return (status & 0x7f) == 0;
    }

    /** {@code WEXITSTATUS(status)}. */
    public static int wexitstatus(int status) {
        return (status >> 8) & 0xff;
    }

    /** {@code WIFSIGNALED(status)}. */
    public static boolean wifsignaled(int status) {
        return ((byte) ((status & 0x7f) + 1) >> 1) > 0;
    }

    /** {@code WTERMSIG(status)}. */
    public static int wtermsig(int status) {
        return status & 0x7f;
    }

    /** A wait status meaning "exited with {@code code}" ({@code W_EXITCODE(code, 0)}). */
    public static int exitStatus(int code) {
        return (code & 0xff) << 8;
    }

    /**
     * The {@code statx} fields NIO does not give: {@code {blksize, blocks}} of {@code path} (following a
     * final symlink when {@code follow}), or null when the call fails (the caller then falls back).
     */
    public static long[] statxBlocks(String path, boolean follow) {
        need();
        try (Arena a = Arena.ofConfined()) {
            MemorySegment buf = a.allocate(256, 8);
            MemorySegment cap = a.allocate(captureLayout);
            int rc = (int) hStatx.invokeExact(cap, AT_FDCWD, a.allocateFrom(path, StandardCharsets.UTF_8),
                    follow ? 0 : AT_SYMLINK_NOFOLLOW, STATX_BASIC_STATS | STATX_BTIME, buf);
            if (rc != 0) {
                return null;
            }
            long blksize = Integer.toUnsignedLong(buf.get(ValueLayout.JAVA_INT, 4));
            long blocks = buf.get(ValueLayout.JAVA_LONG, 48);
            return new long[] {blksize, blocks};
        } catch (Throwable t) {
            throw rethrow(t);
        }
    }

    // =============================================================================================
    // posix_spawn
    // =============================================================================================

    /** The process environment as {@code K=V} strings in {@code environ} order (Spawn.cpp buildEnv). */
    public static List<String> environ() {
        List<String> out = new ArrayList<>();
        if (AVAILABLE) {
            Optional<MemorySegment> sym = libc.find("environ");
            if (sym.isPresent()) {
                MemorySegment var = sym.get().reinterpret(ValueLayout.ADDRESS.byteSize());
                MemorySegment arr = var.get(ValueLayout.ADDRESS, 0);
                if (!arr.equals(MemorySegment.NULL)) {
                    MemorySegment env = arr.reinterpret(Long.MAX_VALUE);
                    for (long i = 0;; i++) {
                        MemorySegment s = env.getAtIndex(ValueLayout.ADDRESS, i);
                        if (s.equals(MemorySegment.NULL)) {
                            break;
                        }
                        out.add(s.reinterpret(Long.MAX_VALUE).getString(0, StandardCharsets.UTF_8));
                    }
                    return out;
                }
            }
        }
        System.getenv().forEach((k, v) -> out.add(k + "=" + v));
        return out;
    }

    /**
     * {@code posix_spawn}/{@code posix_spawnp} (Spawn.cpp:533-678 from the file actions on): starts
     * {@code file} with {@code argv} and {@code envp}, its descriptors 0-2 duplicated from
     * {@code stdio[0..2]} (-1 leaves the parent's), in {@code cwd} when not null
     * ({@code posix_spawn_file_actions_addchdir_np}), with SIGPIPE, SIGINT, SIGTERM and SIGWINCH at their
     * default disposition and an empty signal mask, and in a new session when {@code newSession}. Returns
     * the pid, or -errno.
     */
    public static long spawn(String file, boolean searchPath, List<String> argv, List<String> envp, int[] stdio,
            String cwd, boolean newSession) {
        need();
        try (Arena a = Arena.ofConfined()) {
            MemorySegment fa = a.allocate(1024, 16);
            MemorySegment attr = a.allocate(1024, 16);
            int rc = (int) hFaInit.invokeExact(fa);
            if (rc != 0) {
                return -rc;
            }
            try {
                rc = (int) hAttrInit.invokeExact(attr);
                if (rc != 0) {
                    return -rc;
                }
                try {
                    for (int fd = 0; fd < 3; fd++) {
                        if (stdio[fd] >= 0) {
                            rc = (int) hFaDup2.invokeExact(fa, stdio[fd], fd);
                            if (rc != 0) {
                                return -rc;
                            }
                        }
                    }
                    if (cwd != null) {
                        rc = (int) hFaChdir.invokeExact(fa, a.allocateFrom(cwd, StandardCharsets.UTF_8));
                        if (rc != 0) {
                            return -rc;
                        }
                    }
                    short flags = 0;
                    MemorySegment defaults = a.allocate(128, 8);
                    rc = (int) hSigEmpty.invokeExact(defaults);
                    for (int sig : new int[] {SIGPIPE, SIGINT, SIGTERM, SIGWINCH}) {
                        rc = (int) hSigAdd.invokeExact(defaults, sig);
                    }
                    rc = (int) hAttrSigDefault.invokeExact(attr, defaults);
                    if (rc != 0) {
                        return -rc;
                    }
                    flags |= POSIX_SPAWN_SETSIGDEF;
                    MemorySegment noMask = a.allocate(128, 8);
                    rc = (int) hSigEmpty.invokeExact(noMask);
                    rc = (int) hAttrSigMask.invokeExact(attr, noMask);
                    if (rc != 0) {
                        return -rc;
                    }
                    flags |= POSIX_SPAWN_SETSIGMASK;
                    if (newSession) {
                        flags |= POSIX_SPAWN_SETSID;
                    }
                    rc = (int) hAttrFlags.invokeExact(attr, flags);
                    if (rc != 0) {
                        return -rc;
                    }
                    MemorySegment argvC = cstrs(a, argv);
                    MemorySegment envC = cstrs(a, envp);
                    MemorySegment pid = a.allocate(ValueLayout.JAVA_INT);
                    MemorySegment f = a.allocateFrom(file, StandardCharsets.UTF_8);
                    rc = searchPath ? (int) hSpawnp.invokeExact(pid, f, fa, attr, argvC, envC)
                            : (int) hSpawn.invokeExact(pid, f, fa, attr, argvC, envC);
                    if (rc != 0) {
                        return -rc;
                    }
                    return pid.get(ValueLayout.JAVA_INT, 0);
                } finally {
                    rc = (int) hAttrDestroy.invokeExact(attr);
                }
            } finally {
                rc = (int) hFaDestroy.invokeExact(fa);
            }
        } catch (Throwable t) {
            throw rethrow(t);
        }
    }

    private static MemorySegment cstrs(Arena a, List<String> v) {
        MemorySegment arr = a.allocate(ValueLayout.ADDRESS, v.size() + 1L);
        for (int i = 0; i < v.size(); i++) {
            arr.setAtIndex(ValueLayout.ADDRESS, i, a.allocateFrom(v.get(i), StandardCharsets.UTF_8));
        }
        arr.setAtIndex(ValueLayout.ADDRESS, v.size(), MemorySegment.NULL);
        return arr;
    }

    private static RuntimeException rethrow(Throwable t) {
        if (t instanceof RuntimeException r) {
            return r;
        }
        if (t instanceof Error e) {
            throw e;
        }
        return new IllegalStateException(t);
    }
}
