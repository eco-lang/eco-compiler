package eco.kernel.eco;

import eco.kernel.platform.KSlot;
import eco.kernel.io.Signals;
import eco.kernel.platform.EventLoop;
import eco.kernel.platform.Manager;
import eco.kernel.platform.Router;
import eco.kernel.io.stream.Utf8Text;
import eco.kernel.platform.Task;
import eco.kernel.platform.Tasks;
import eco.runtime.Closure;
import eco.runtime.Custom;
import eco.runtime.EcoMain;
import eco.runtime.Empty;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileDescriptor;
import java.io.FileOutputStream;
import java.io.IOException;
import java.lang.foreign.Arena;
import java.lang.foreign.FunctionDescriptor;
import java.lang.foreign.Linker;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.SymbolLookup;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandle;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;

/**
 * eco/system's {@code Terminal} kernel and effect manager (system-kernel-cpp/src/eco-system/Terminal/
 * Terminal.{hpp,cpp}, TerminalExports.cpp, TerminalManager.cpp): whether a standard stream is a terminal,
 * the terminal's size and colour depth, raw mode on standard input, the window title, and the
 * {@code onResize} subscription (SIGWINCH).
 *
 * <p>The POSIX calls ({@code isatty}, {@code ioctl(TIOCGWINSZ)}, {@code tcgetattr}/{@code tcsetattr}) have
 * no JDK equivalent (E7). When the JVM runs with native access enabled
 * ({@code --enable-native-access=ALL-UNNAMED}, or {@code Enable-Native-Access} in a jar manifest), they are
 * made through the FFM API on Linux (termios layout of Linux glibc: 60 bytes, flags at 0/4/8/12,
 * {@code c_cc} at 17, VTIME 5, VMIN 6). Without it (so that no restricted-method warning reaches stderr) the
 * kernel falls back to: {@code isatty} = the descriptor's /proc/self/fd link names a terminal device
 * (/dev/pts/*, /dev/tty*, /dev/console); the size from {@code stty size} run on that terminal; raw mode
 * through {@code stty} on the inherited standard input ({@code stty -g} saves, the same flag changes as
 * native, {@code stty <saved>} restores). Colour depth reads the environment exactly as natively.
 *
 * <p>Raw mode: the mode at the moment raw mode goes on is saved; it is restored when raw mode goes off, at
 * every process end ({@code EcoMain.addExitHook}), and on SIGINT/SIGTERM unless that signal has another
 * listener (then the signal is the program's), after which the signal takes its previous effect.
 */
public final class Terminal {
    private Terminal() {}

    static {
        Managers.provide("Terminal", TerminalManager::new);
    }

    // =============================================================================================
    // Kernels
    // =============================================================================================

    /** {@code Eco_Kernel_Terminal_getConfiguration : Task Never (Maybe ( Int, Int, Int ))}. */
    public static Object getConfiguration() {
        return Tasks.sync(() -> {
            if (!isatty(1)) {
                return Task.succeed(Empty.INSTANCE);
            }
            int[] size = terminalSize();
            long cols = size == null ? 0 : size[0];
            long rows = size == null ? 0 : size[1];
            Object conf = Shapes.tuple3JJJ(colorDepth(), cols, rows);
            return Task.succeed(Shapes.custom(0, conf));
        });
    }

    /** {@code Eco_Kernel_Terminal_isTerminal fd : Task Never Bool} (fd 0, 1 or 2). */
    public static Object isTerminal(long fd) {
        return Tasks.sync(() -> Task.succeed(isatty((int) fd) ? Boolean.TRUE : Boolean.FALSE));
    }

    /** {@code Eco_Kernel_Terminal_setStdInRawMode on : Task Never ()}. */
    public static Object setStdInRawMode(Object on) {
        return Tasks.sync(() -> {
            setRaw(on == Boolean.TRUE);
            return Task.succeed(Empty.INSTANCE);
        });
    }

    /** {@code Eco_Kernel_Terminal_setTitle title : Task Never ()}: writes OSC 2 to stdout when it is a terminal. */
    public static Object setTitle(Object title) {
        // toStdString's bytes (a lone surrogate as its 3-byte form), straight from the Elm String.
        byte[] t = Utf8Text.encode(title);
        return Tasks.sync(() -> {
            if (isatty(1)) {
                byte[] seq = titleSequence(t);
                java.lang.System.out.flush();
                try {
                    FileOutputStream out = new FileOutputStream(FileDescriptor.out);
                    out.write(seq);
                    out.flush();
                } catch (IOException e) {
                    // abandoned without report, as natively
                }
            }
            return Task.succeed(Empty.INSTANCE);
        });
    }

    // =============================================================================================
    // Plain helpers (Terminal.cpp)
    // =============================================================================================

    /** {@code terminalColorDepth} (Terminal.cpp:64-87). */
    static int colorDepth() {
        String term = java.lang.System.getenv("TERM");
        String termS = term == null ? "" : term;
        String nc = java.lang.System.getenv("NO_COLOR");
        if (nc != null && !nc.isEmpty()) {
            return 1;
        }
        if (termS.equals("dumb")) {
            return 1;
        }
        String fc = java.lang.System.getenv("FORCE_COLOR");
        if (fc != null) {
            switch (fc) {
                case "0" -> {
                    return 1;
                }
                case "1" -> {
                    return 4;
                }
                case "2" -> {
                    return 8;
                }
                case "3" -> {
                    return 24;
                }
                default -> {
                }
            }
        }
        String ct = java.lang.System.getenv("COLORTERM");
        if (ct != null && (ct.equals("truecolor") || ct.equals("24bit"))) {
            return 24;
        }
        return termS.endsWith("256color") ? 8 : 4;
    }

    /** {@code terminalTitleSequence} (Terminal.cpp:89-108) over the title's UTF-8 bytes. */
    static byte[] titleSequence(byte[] title) {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        out.writeBytes(new byte[] {0x1b, ']', '2', ';'});
        int n = title.length;
        for (int i = 0; i < n; i++) {
            int c = title[i] & 0xFF;
            if (c < 0x20 || c == 0x7f) {
                continue;
            }
            if (c == 0xC2 && i + 1 < n) {
                int d = title[i + 1] & 0xFF;
                if (d >= 0x80 && d <= 0x9F) {
                    ++i;
                    continue;
                }
            }
            out.write(c);
        }
        out.write(0x07);
        return out.toByteArray();
    }

    /** {@code terminalSize}: {columns, rows} from stdout, stdin, then stderr, first with columns > 0; or null. */
    static int[] terminalSize() {
        for (int fd : new int[] {1, 0, 2}) {
            int[] s = Native.available() ? Native.winsize(fd) : sttySize(fd);
            if (s != null && s[0] > 0) {
                return s;
            }
        }
        return null;
    }

    /** {@code isatty(fd)}. */
    static boolean isatty(int fd) {
        if (Native.available()) {
            return Native.isatty(fd);
        }
        String link = fdLink(fd);
        return link != null && (link.startsWith("/dev/pts/") || link.startsWith("/dev/tty")
                || link.equals("/dev/console"));
    }

    private static String fdLink(int fd) {
        try {
            return Files.readSymbolicLink(Path.of("/proc/self/fd/" + fd)).toString();
        } catch (IOException | RuntimeException e) {
            return null;
        }
    }

    private static int[] sttySize(int fd) {
        String link = fdLink(fd);
        if (link == null || !isatty(fd)) {
            return null;
        }
        String out = runStty(ProcessBuilder.Redirect.from(new File(link)), "size");
        if (out == null) {
            return null;
        }
        String[] parts = out.trim().split("\\s+");
        try {
            return parts.length == 2 ? new int[] {Integer.parseInt(parts[1]), Integer.parseInt(parts[0])} : null;
        } catch (NumberFormatException e) {
            return null;
        }
    }

    /** Runs stty with {@code in} as its standard input; its stdout, or null on failure. */
    private static String runStty(ProcessBuilder.Redirect in, String... args) {
        List<String> cmd = new ArrayList<>();
        cmd.add("stty");
        cmd.addAll(List.of(args));
        try {
            Process p = new ProcessBuilder(cmd).redirectInput(in).redirectError(ProcessBuilder.Redirect.DISCARD).start();
            byte[] out = p.getInputStream().readAllBytes();
            return p.waitFor() == 0 ? new String(out, StandardCharsets.UTF_8) : null;
        } catch (IOException e) {
            return null;
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
            return null;
        }
    }

    // =============================================================================================
    // Raw mode
    // =============================================================================================

    private static boolean raw;
    private static boolean saved;
    /** The saved mode: termios bytes (FFM) or {@code stty -g} text. */
    private static byte[] originalTermios;
    private static String originalStty;
    private static long sigintListener;
    private static long sigtermListener;

    static void setRaw(boolean on) {
        if (!isatty(0) || on == raw) {
            return;
        }
        if (on) {
            if (Native.available()) {
                byte[] cur = Native.tcgetattr();
                if (cur == null) {
                    return;
                }
                originalTermios = cur;
            } else {
                String g = runStty(ProcessBuilder.Redirect.INHERIT, "-g");
                if (g == null) {
                    return;
                }
                originalStty = g.trim();
            }
            if (!saved) {
                saved = true;
                EcoMain.addExitHook(() -> {
                    if (raw) {
                        restoreOriginal();
                    }
                });
            }
            if (!applyRaw()) {
                return;
            }
            raw = true;
            sigintListener = Signals.addListener("INT", Terminal::rawModeSignal);
            sigtermListener = Signals.addListener("TERM", Terminal::rawModeSignal);
        } else {
            restoreOriginal();
            raw = false;
            Signals.removeListener(sigintListener);
            Signals.removeListener(sigtermListener);
            sigintListener = 0;
            sigtermListener = 0;
        }
    }

    private static void rawModeSignal(String signal) {
        if (Signals.listenerCount(signal) > 1) {
            return;
        }
        restoreOriginal();
        Signals.chainToPrevious(signal);
        if (raw) {
            applyRaw();
        }
    }

    private static boolean applyRaw() {
        if (Native.available()) {
            return Native.tcsetattr(Native.rawFrom(originalTermios));
        }
        return runStty(ProcessBuilder.Redirect.INHERIT, "-brkint", "-icrnl", "-inpck", "-istrip", "-ixon", "onlcr",
                "cs8", "-echo", "-icanon", "-iexten", "-isig", "min", "1", "time", "0") != null;
    }

    private static void restoreOriginal() {
        if (!saved) {
            return;
        }
        if (originalTermios != null && Native.available()) {
            Native.tcsetattr(originalTermios);
        } else if (originalStty != null) {
            runStty(ProcessBuilder.Redirect.INHERIT, originalStty);
        }
    }

    // =============================================================================================
    // libc through FFM (only with native access enabled)
    // =============================================================================================

    static final class Native {
        private Native() {}

        static final int TERMIOS_SIZE = 64;
        static final int TIOCGWINSZ = 0x5413;
        static final int TCSADRAIN = 1;
        static final int BRKINT = 0x2, ICRNL = 0x100, INPCK = 0x10, ISTRIP = 0x20, IXON = 0x400;
        static final int ONLCR = 0x4, CS8 = 0x30;
        static final int ECHO = 0x8, ICANON = 0x2, IEXTEN = 0x8000, ISIG = 0x1;
        static final int VTIME = 5, VMIN = 6, CC_OFFSET = 17;

        private static Boolean available;
        private static MethodHandle isattyH;
        private static MethodHandle ioctlH;
        private static MethodHandle tcgetattrH;
        private static MethodHandle tcsetattrH;

        @SuppressWarnings("restricted")
        static boolean available() {
            if (available == null) {
                boolean ok = false;
                if (Terminal.class.getModule().isNativeAccessEnabled()
                        && java.lang.System.getProperty("os.name", "").startsWith("Linux")) {
                    try {
                        Linker linker = Linker.nativeLinker();
                        SymbolLookup libc = linker.defaultLookup();
                        isattyH = linker.downcallHandle(libc.find("isatty").orElseThrow(),
                                FunctionDescriptor.of(ValueLayout.JAVA_INT, ValueLayout.JAVA_INT));
                        ioctlH = linker.downcallHandle(libc.find("ioctl").orElseThrow(),
                                FunctionDescriptor.of(ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_LONG,
                                        ValueLayout.ADDRESS),
                                Linker.Option.firstVariadicArg(2));
                        tcgetattrH = linker.downcallHandle(libc.find("tcgetattr").orElseThrow(),
                                FunctionDescriptor.of(ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.ADDRESS));
                        tcsetattrH = linker.downcallHandle(libc.find("tcsetattr").orElseThrow(),
                                FunctionDescriptor.of(ValueLayout.JAVA_INT, ValueLayout.JAVA_INT, ValueLayout.JAVA_INT,
                                        ValueLayout.ADDRESS));
                        ok = true;
                    } catch (RuntimeException | LinkageError e) {
                        ok = false;
                    }
                }
                available = ok;
            }
            return available;
        }

        static boolean isatty(int fd) {
            try {
                return (int) isattyH.invokeExact(fd) == 1;
            } catch (Throwable t) {
                return false;
            }
        }

        static int[] winsize(int fd) {
            try (Arena a = Arena.ofConfined()) {
                MemorySegment ws = a.allocate(8);
                int rc = (int) ioctlH.invokeExact(fd, (long) TIOCGWINSZ, ws);
                if (rc != 0) {
                    return null;
                }
                int rows = Short.toUnsignedInt(ws.get(ValueLayout.JAVA_SHORT, 0));
                int cols = Short.toUnsignedInt(ws.get(ValueLayout.JAVA_SHORT, 2));
                return new int[] {cols, rows};
            } catch (Throwable t) {
                return null;
            }
        }

        static byte[] tcgetattr() {
            try (Arena a = Arena.ofConfined()) {
                MemorySegment t = a.allocate(TERMIOS_SIZE);
                int rc = (int) tcgetattrH.invokeExact(0, t);
                return rc == 0 ? t.toArray(ValueLayout.JAVA_BYTE) : null;
            } catch (Throwable t) {
                return null;
            }
        }

        static boolean tcsetattr(byte[] termios) {
            try (Arena a = Arena.ofConfined()) {
                MemorySegment t = a.allocate(TERMIOS_SIZE);
                MemorySegment.copy(termios, 0, t, ValueLayout.JAVA_BYTE, 0, TERMIOS_SIZE);
                int rc = (int) tcsetattrH.invokeExact(0, TCSADRAIN, t);
                return rc == 0;
            } catch (Throwable t) {
                return false;
            }
        }

        /** {@code applyRaw}'s flag changes (Terminal.cpp:132-137) on a copy of {@code original}. */
        static byte[] rawFrom(byte[] original) {
            MemorySegment t = MemorySegment.ofArray(original.clone());
            t.set(ValueLayout.JAVA_INT_UNALIGNED, 0, t.get(ValueLayout.JAVA_INT_UNALIGNED, 0)
                    & ~(BRKINT | ICRNL | INPCK | ISTRIP | IXON));
            t.set(ValueLayout.JAVA_INT_UNALIGNED, 4, t.get(ValueLayout.JAVA_INT_UNALIGNED, 4) | ONLCR);
            t.set(ValueLayout.JAVA_INT_UNALIGNED, 8, t.get(ValueLayout.JAVA_INT_UNALIGNED, 8) | CS8);
            t.set(ValueLayout.JAVA_INT_UNALIGNED, 12, t.get(ValueLayout.JAVA_INT_UNALIGNED, 12)
                    & ~(ECHO | ICANON | IEXTEN | ISIG));
            t.set(ValueLayout.JAVA_BYTE, CC_OFFSET + VMIN, (byte) 1);
            t.set(ValueLayout.JAVA_BYTE, CC_OFFSET + VTIME, (byte) 0);
            return t.toArray(ValueLayout.JAVA_BYTE);
        }
    }

    // =============================================================================================
    // The "Terminal" effect manager (TerminalManager.cpp)
    // =============================================================================================

    /**
     * {@code type MySub msg = OnResize (( Int, Int ) -> msg)}: while there are taggers a SIGWINCH listener
     * runs (no hold); on each signal the size is read and each tagger's message sent to the program, the run
     * queue drained after each. No commands.
     */
    static final class TerminalManager implements Manager {
        private Router router;
        private List<Object> taggers = List.of();
        private long winch;

        @Override
        public Task onEffects(Router r, List<Object> cmds, List<Object> subs, Object state) {
            router = r;
            List<Object> wanted = new ArrayList<>();
            for (Object o : subs) { // in subscription order, as natively (OnEmptyEventLoopTwoSubsTest)
                Custom sub = (Custom) o;
                if (sub.tag() == 0) {
                    wanted.add(sub.get(0));
                }
            }
            taggers = wanted;
            if (!taggers.isEmpty() && winch == 0) {
                winch = Signals.addListener("WINCH", s -> onWinch());
            } else if (taggers.isEmpty() && winch != 0) {
                Signals.removeListener(winch);
                winch = 0;
            }
            return Task.succeed(state);
        }

        private void onWinch() {
            int[] size = terminalSize();
            if (size == null || router == null || taggers.isEmpty()) {
                return;
            }
            Router r = router;
            for (Object tagger : List.copyOf(taggers)) {
                r.sendToApp(new KSlot().set(Shapes.tuple2JJ(size[0], size[1])).mapBy(tagger));
                EventLoop.drain();
            }
        }

        @Override
        public boolean hasSubMap() {
            return true;
        }

        @Override
        public Object subMap(Object f, Object sub) {
            Custom s = (Custom) sub;
            if (s.tag() != 0) {
                return sub;
            }
            Object tagger = s.get(0);
            return Shapes.custom(0, KSlot.compose(f, tagger));
        }
    }
}
