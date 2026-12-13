package runtime.support;

import java.util.Objects;

/** A minimal check counter for the runtime self-tests (jvm/test/README.md): fail by exit status. */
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

    /** Prints the summary and exits non-zero if any check failed. */
    public void done() {
        System.out.println(name + ": " + checks + " checks, " + failures + " failures");
        if (failures > 0) {
            System.exit(1);
        }
    }
}
