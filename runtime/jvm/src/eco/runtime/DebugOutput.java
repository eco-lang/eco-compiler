package eco.runtime;

import java.io.PrintStream;
import java.nio.charset.StandardCharsets;

/**
 * Where {@code Debug.log} ({@code eco.dbg}) output goes: the calling thread's capture buffer if one is
 * set, otherwise stderr, as natively (runtime/src/allocator/RuntimeExports.cpp:103-130,
 * {@code output_text}). Text is written as UTF-8 bytes whatever the JVM's {@code stderr.encoding},
 * and stderr is flushed after every write, as C's unbuffered stderr is, so output printed before a
 * crash is never lost.
 */
public final class DebugOutput {
    private DebugOutput() {}

    private static final ThreadLocal<StringBuilder> CAPTURE = new ThreadLocal<>();

    /**
     * Writes {@code text} to the destination. A lone surrogate in {@code text} is written as U+FFFD,
     * as {@code output_utf8} writes one (the printer already does that for value text).
     */
    public static void write(CharSequence text) {
        StringBuilder cap = CAPTURE.get();
        if (cap != null) {
            cap.append(sanitize(text));
            return;
        }
        PrintStream err = System.err;
        err.writeBytes(sanitize(text).getBytes(StandardCharsets.UTF_8));
        err.flush();
    }

    /** Runs {@code r} with this thread's output captured, and returns what it wrote. */
    public static String capture(Runnable r) {
        StringBuilder prev = CAPTURE.get();
        StringBuilder buf = new StringBuilder();
        CAPTURE.set(buf);
        try {
            r.run();
        } finally {
            if (prev == null) {
                CAPTURE.remove();
            } else {
                CAPTURE.set(prev);
            }
        }
        return buf.toString();
    }

    /**
     * Starts capturing this thread's output into a fresh buffer, replacing any capture in progress; {@link
     * #endCapture} ends it. For a kernel whose capture spans several Tasks (eco/test's worker: from
     * {@code begin} to {@code finish}), where {@link #capture} cannot wrap the code.
     */
    public static void beginCapture() {
        CAPTURE.set(new StringBuilder());
    }

    /** Ends this thread's capture and returns what it holds ({@code ""} when none was in progress). */
    public static String endCapture() {
        StringBuilder cap = CAPTURE.get();
        CAPTURE.remove();
        return cap == null ? "" : cap.toString();
    }

    /** Returns {@code s} with every lone surrogate replaced by U+FFFD. */
    public static String sanitize(CharSequence s) {
        int n = s.length();
        StringBuilder out = null;
        for (int i = 0; i < n; i++) {
            char c = s.charAt(i);
            boolean lone;
            if (Character.isHighSurrogate(c)) {
                if (i + 1 < n && Character.isLowSurrogate(s.charAt(i + 1))) {
                    if (out != null) {
                        out.append(c).append(s.charAt(i + 1));
                    }
                    i++;
                    continue;
                }
                lone = true;
            } else {
                lone = Character.isLowSurrogate(c);
            }
            if (lone && out == null) {
                out = new StringBuilder(n);
                out.append(s, 0, i);
            }
            if (out != null) {
                out.append(lone ? '�' : c);
            }
        }
        return out == null ? s.toString() : out.toString();
    }
}
