package eco.runtime;

import java.io.FileOutputStream;
import java.io.IOException;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.HashSet;
import java.util.IdentityHashMap;
import java.util.Map;
import java.util.Set;

/**
 * The String check mode (phase 5, sub-plan 02 step B; T-STR): with
 * {@code -Deco.strings.check=true} (or {@code throw}) a {@code java.lang.String} met where an Elm
 * value is consumed or stored ends the program with a {@link Violation}; with {@code =log} each
 * distinct (text, site) is recorded once and the program goes on. Every Elm String is an
 * {@link EStr}, {@link ERope} or {@link Empty#INSTANCE} after the flip, so a {@code java.lang.String}
 * is a producer that was missed (or, until {@code eco-jvmc} emits literal fields, a literal).
 *
 * <p>Records go to the file named by {@code -Deco.strings.check.file} (appended), else to stderr,
 * one line each: {@code eco.strings.check: <JSON string of the text> <tab> <frames>} (in log mode
 * once per String object and per distinct text and frames), the frames
 * being the first {@code eco.*} stack frames below the check, {@code |}-separated. A file keeps the
 * program's own output untouched (the E2E runner reads it; test/scripts/run-jvm-e2e.js
 * {@code --strings-check}). The mode is read once into a {@code static final}: when it is off the
 * checks fold away.
 */
public final class StrCheck {
    private StrCheck() {}

    /** 0 off, 1 throw, 2 log. */
    public static final int MODE = mode(System.getProperty("eco.strings.check"));

    /** At most this many records per process in log mode. */
    private static final int MAX_RECORDS = 2000;

    private static final Set<String> SEEN = new HashSet<>();
    /**
     * The String objects already recorded in log mode (by identity, at most {@link #MAX_IDS}): a
     * literal is one object per {@code ldc} site, so it is looked at (stack walk included) once.
     */
    private static final Map<Object, Boolean> IDS = new IdentityHashMap<>();
    private static final int MAX_IDS = 1 << 16;
    private static OutputStream sink;

    static int mode(String p) {
        if (p == null || p.isEmpty() || p.equals("false") || p.equals("off")) {
            return 0;
        }
        return p.equals("log") ? 2 : 1;
    }

    /** The failure of the throw mode: an Error, so no kernel's RuntimeException handler hides it. */
    public static final class Violation extends Error {
        private static final long serialVersionUID = 1L;

        Violation(String message) {
            super(message);
        }
    }

    /** Checks the Elm value {@code x}; returns it. */
    public static Object v(Object x) {
        if (MODE != 0 && x instanceof String) {
            report(x);
        }
        return x;
    }

    /** Checks every element of {@code xs} (a slot array about to be stored). */
    public static void slots(Object[] xs) {
        if (MODE != 0) {
            for (Object x : xs) {
                if (x instanceof String) {
                    report(x);
                }
            }
        }
    }

    /**
     * The failure for {@code x} met where an Elm String value is required but it is none (phase 5
     * H8 step 4: Java-String acceptance is gone): for a {@code java.lang.String} the record of the
     * check mode is written first (in throw mode that throws), and the result is a
     * {@link Violation}; for anything else a {@code ClassCastException}. The caller throws it, so a
     * stray value always fails loudly, check mode or not. Out of line: only failing paths call it.
     */
    public static RuntimeException strayCast(Object x) {
        return new ClassCastException((x == null ? "null" : x.getClass().getName()) + " is not an Elm String");
    }

    /** {@link #strayCast}'s counterpart for a {@code java.lang.String}: records it, returns the Error. */
    public static Error stray(Object x) {
        if (!(x instanceof String text)) {
            throw strayCast(x);
        }
        report(x);
        return new Violation("java.lang.String used as an Elm value: " + json(text));
    }

    /** Records (or, in throw mode, fails on) the {@code java.lang.String} {@code x}. */

    public static void report(Object x) {
        if (MODE == 0) {
            return;
        }
        String text = (String) x;
        if (MODE == 2) {
            synchronized (StrCheck.class) {
                if (IDS.containsKey(x) || SEEN.size() >= MAX_RECORDS) {
                    return;
                }
                if (IDS.size() < MAX_IDS) {
                    IDS.put(x, Boolean.TRUE);
                }
            }
        }
        String frames = frames();
        String line = "eco.strings.check: " + json(text) + "\t" + frames + "\n";
        synchronized (StrCheck.class) {
            if (MODE == 2) {
                if (SEEN.size() >= MAX_RECORDS || !SEEN.add(text + "\t" + frames)) {
                    return;
                }
            }
            write(line);
        }
        if (MODE == 1) {
            throw new Violation("java.lang.String used as an Elm value: " + json(text) + " at " + frames);
        }
    }

    private static void write(String line) {
        byte[] b = line.getBytes(StandardCharsets.UTF_8);
        try {
            if (sink == null) {
                String f = System.getProperty("eco.strings.check.file");
                sink = f != null && !f.isEmpty() ? new FileOutputStream(f, true) : System.err;
            }
            sink.write(b);
            sink.flush();
        } catch (IOException e) {
            System.err.print(line);
        }
    }

    /** Up to 10 {@code eco.*} frames below this class, {@code Class.method:line} joined by {@code |}. */
    private static String frames() {
        StringBuilder sb = new StringBuilder();
        int n = 0;
        for (StackTraceElement e : new Throwable().getStackTrace()) {
            String c = e.getClassName();
            if (c.equals(StrCheck.class.getName()) || !c.startsWith("eco.")) {
                continue;
            }
            if (n > 0) {
                sb.append('|');
            }
            sb.append(c).append('.').append(e.getMethodName()).append(':').append(e.getLineNumber());
            if (++n == 10) {
                break;
            }
        }
        return sb.toString();
    }

    /** {@code s} as a JSON string literal, every unit outside printable ASCII as a backslash-u escape. */
    static String json(String s) {
        StringBuilder sb = new StringBuilder(s.length() + 2).append('"');
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            if (c == '"' || c == '\\') {
                sb.append('\\').append(c);
            } else if (c >= 0x20 && c < 0x7f) {
                sb.append(c);
            } else {
                sb.append(String.format("\\u%04x", (int) c));
            }
        }
        return sb.append('"').toString();
    }
}
