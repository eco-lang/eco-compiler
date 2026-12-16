package runtime.support;

import java.util.Objects;

/** A minimal check counter for the runtime self-tests (test/jvm/selftest/README.md): fail by exit status. */
public final class T {
    private final String name;
    private int checks;
    private int failures;

    private T(String name) {
        this.name = name;
    }

    public static T start(String name) {
        return new T(name);
    }

    /** Checks that {@code got} equals {@code want} ({@code Objects.equals}). */
    public void eq(String what, Object want, Object got) {
        checks++;
        if (!Objects.equals(text(want), text(got))) {
            failures++;
            System.out.println("FAIL " + what + "\n  want: " + show(want) + "\n  got:  " + show(got));
        }
    }

    /**
     * An EStr/ERope String as its Java text, anything else as itself: checks and renderings see a
     * String value the same in either representation (phase 5, sub-plan 02).
     */
    static Object text(Object o) {
        return o instanceof eco.runtime.EStr || o instanceof eco.runtime.ERope ? eco.runtime.EStrs.toJava(o) : o;
    }

    /** Checks {@code cond}. */
    public void ok(String what, boolean cond) {
        checks++;
        if (!cond) {
            failures++;
            System.out.println("FAIL " + what);
        }
    }

    /** Checks that {@code r} throws an exception of class {@code type}. */
    public void throwsA(String what, Class<? extends Throwable> type, Runnable r) {
        checks++;
        try {
            r.run();
            failures++;
            System.out.println("FAIL " + what + ": no exception");
        } catch (Throwable e) {
            if (!type.isInstance(e)) {
                failures++;
                System.out.println("FAIL " + what + ": threw " + e);
            }
        }
    }

    private static String show(Object v) {
        Object o = text(v);
        if (o instanceof String s) {
            StringBuilder sb = new StringBuilder("\"");
            for (char c : s.toCharArray()) {
                if (c == '\n') {
                    sb.append("\\n");
                } else if (c < 0x20 || c >= 0x7f) {
                    sb.append(String.format("\\u%04x", (int) c));
                } else {
                    sb.append(c);
                }
            }
            return sb.append('"').toString();
        }
        return String.valueOf(o);
    }

    /** A self-test body run on a worker thread; it may throw anything. */
    @FunctionalInterface
    public interface Body {
        void run() throws Throwable;
    }

    /**
     * Runs {@code body} on a new thread with a {@code stackBytes} stack and waits for it. An exception or
     * error escaping the body is printed and the process exits 1: {@code join} alone would let a self-test
     * whose worker died exit 0 without checking anything (phase-5 report section 8.1).
     */
    public static void onThread(String threadName, long stackBytes, Body body) throws InterruptedException {
        Throwable[] failure = new Throwable[1];
        Thread th = new Thread(null, () -> {
            try {
                body.run();
            } catch (Throwable e) {
                failure[0] = e;
            }
        }, threadName, stackBytes);
        th.start();
        th.join();
        if (failure[0] != null) {
            System.out.println("FAIL uncaught on thread " + threadName + ": " + failure[0]);
            failure[0].printStackTrace(System.out);
            System.exit(1);
        }
    }

    /** Prints the summary and exits non-zero if any check failed. */
    public void done() {
        System.out.println(name + ": " + checks + " checks, " + failures + " failures");
        if (failures > 0) {
            System.exit(1);
        }
    }
}
