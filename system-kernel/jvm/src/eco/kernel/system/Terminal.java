package eco.kernel.system;

import eco.runtime.platform.KSlot;
import eco.kernel.system.io.Signals;
import eco.runtime.platform.EventLoop;
import eco.runtime.platform.Manager;
import eco.runtime.platform.Router;
import eco.kernel.system.io.stream.Utf8Text;
import eco.runtime.platform.Task;
import eco.runtime.platform.Tasks;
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
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;

/**
 * eco/system's {@code Terminal} kernel and effect manager (system-kernel/src/eco-system/Terminal/
 * Terminal.{hpp,cpp}, TerminalExports.cpp, TerminalManager.cpp): whether a standard stream is a terminal,
 * the terminal's size and colour depth, raw mode on standard input, the window title, and the
 * {@code onResize} subscription (SIGWINCH).
 *
 * <p>JVM difference (E8): the POSIX calls ({@code isatty}, {@code ioctl(TIOCGWINSZ)},
 * {@code tcgetattr}/{@code tcsetattr}) have no JDK equivalent, and the kernels make no native calls (E7,
 * JVM_IO_003), so: {@code isatty} is whether the descriptor's /proc/self/fd link names a terminal device
 * (/dev/pts/*, /dev/tty*, /dev/console) where /proc/self/fd exists (Linux), and elsewhere
 * {@link java.io.Console#isTerminal}, which answers for stdin and stdout together (and is used for stderr
 * too); the size comes from the external {@code stty size} run on that terminal; raw mode goes through
 * {@code stty} on the inherited standard input ({@code stty -g} saves, the same flag changes as native,
 * {@code stty <saved>} restores). Without {@code stty} (Windows) a terminal has no size and raw mode stays
 * off. Colour depth reads the environment exactly as natively.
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
            int[] s = sttySize(fd);
            if (s != null && s[0] > 0) {
                return s;
            }
        }
        return null;
    }

    /** Whether /proc/self/fd lists this process's descriptors (Linux). */
    private static final boolean PROC_FD = Files.isDirectory(Path.of("/proc/self/fd"));

    /** {@code isatty(fd)}; JVM difference: see the class comment. */
    static boolean isatty(int fd) {
        if (PROC_FD) {
            String link = fdLink(fd);
            return link != null && (link.startsWith("/dev/pts/") || link.startsWith("/dev/tty")
                    || link.equals("/dev/console"));
        }
        java.io.Console c = java.lang.System.console();
        return c != null && c.isTerminal();
    }

    private static String fdLink(int fd) {
        try {
            return Files.readSymbolicLink(Path.of("/proc/self/fd/" + fd)).toString();
        } catch (IOException | RuntimeException e) {
            return null;
        }
    }

    /**
     * {@code ioctl(fd, TIOCGWINSZ)} through {@code stty size} with the terminal as its stdin: the device fd
     * names, or, without /proc/self/fd, the inherited stdin, which is a terminal whenever {@link #isatty} is
     * true there.
     */
    private static int[] sttySize(int fd) {
        if (!isatty(fd)) {
            return null;
        }
        ProcessBuilder.Redirect in = ProcessBuilder.Redirect.INHERIT;
        if (PROC_FD) {
            String link = fdLink(fd);
            if (link == null) {
                return null;
            }
            in = ProcessBuilder.Redirect.from(new File(link));
        }
        String out = runStty(in, "size");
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

    /**
     * Runs the external {@code stty} with {@code in} as its standard input; its stdout, or null on failure
     * (also when there is no {@code stty}, as on Windows).
     */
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
    /** The saved mode, as {@code stty -g} text. */
    private static String originalStty;
    private static long sigintListener;
    private static long sigtermListener;

    static void setRaw(boolean on) {
        if (!isatty(0) || on == raw) {
            return;
        }
        if (on) {
            String g = runStty(ProcessBuilder.Redirect.INHERIT, "-g");
            if (g == null) {
                return;
            }
            originalStty = g.trim();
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

    /** {@code applyRaw}'s flag changes (Terminal.cpp:132-137) as {@code stty} settings. */
    private static boolean applyRaw() {
        return runStty(ProcessBuilder.Redirect.INHERIT, "-brkint", "-icrnl", "-inpck", "-istrip", "-ixon", "onlcr",
                "cs8", "-echo", "-icanon", "-iexten", "-isig", "min", "1", "time", "0") != null;
    }

    private static void restoreOriginal() {
        if (!saved) {
            return;
        }
        if (originalStty != null) {
            runStty(ProcessBuilder.Redirect.INHERIT, originalStty);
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
