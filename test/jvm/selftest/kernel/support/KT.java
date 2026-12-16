package kernel.support;

import eco.runtime.Closure;
import eco.runtime.Cons;
import eco.runtime.ElmChar;
import eco.runtime.Empty;
import eco.runtime.JsArrays;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import java.util.Objects;

/**
 * Check counter and value shorthands for the List/JsArray/Utils/Debug/Basics kernel self-tests
 * (test/jvm/selftest/README.md): fail by exit status. Values follow D4 (Int Long, Float Double, Char ElmChar,
 * Bool Boolean, "" and [] Empty); {@link #show} renders them for messages and comparisons.
 */
public final class KT {
    private final String name;
    private int checks;
    private int failures;

    private KT(String name) {
        this.name = name;
    }

    public static KT start(String name) {
        return new KT(name);
    }

    /** Checks that {@code show(got)} is {@code want}. */
    public void shows(String what, String want, Object got) {
        checks++;
        String g = show(got);
        if (!want.equals(g)) {
            failures++;
            System.out.println("FAIL " + what + "\n  want: " + want + "\n  got:  " + g);
        }
    }

    /** Checks {@code Objects.equals(want, got)}. */
    public void eq(String what, Object want, Object got) {
        checks++;
        if (!Objects.equals(text(want), text(got))) {
            failures++;
            System.out.println("FAIL " + what + "\n  want: " + want + "\n  got:  " + got);
        }
    }

    /**
     * An EStr/ERope String as its Java text, anything else as itself: checks and renderings see a
     * String value the same in either representation (phase 5, sub-plan 02).
     */
    static Object text(Object o) {
        return o instanceof eco.runtime.EStr || o instanceof eco.runtime.ERope ? eco.runtime.EStrs.toJava(o) : o;
    }

    /** Checks that {@code got} is the same reference as {@code want}. */
    public void same(String what, Object want, Object got) {
        checks++;
        if (want != got) {
            failures++;
            System.out.println("FAIL " + what + ": not the same object (" + show(want) + " vs " + show(got) + ")");
        }
    }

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

    /** Prints the summary and exits non-zero if any check failed. */
    public void done() {
        System.out.println(name + ": " + checks + " checks, " + failures + " failures");
        if (failures > 0) {
            System.exit(1);
        }
    }

    // --- Values ------------------------------------------------------------------------------------

    public static final Object NIL = Empty.INSTANCE;

    public static Object i(long v) {
        return Long.valueOf(v);
    }

    public static Object f(double v) {
        return Double.valueOf(v);
    }

    public static Object c(int code) {
        return ElmChar.of(code);
    }

    public static Object s(String v) {
        return Rt.fromJavaString(v);
    }

    public static Object list(Object... xs) {
        Object l = Empty.INSTANCE;
        for (int k = xs.length - 1; k >= 0; k--) {
            l = Shapes.cons(xs[k], l);
        }
        return l;
    }

    public static Object ints(long... xs) {
        Object l = Empty.INSTANCE;
        for (int k = xs.length - 1; k >= 0; k--) {
            l = Shapes.cons(Long.valueOf(xs[k]), l);
        }
        return l;
    }

    /** [from .. to] as Ints. */
    public static Object range(long from, long to) {
        Object l = Empty.INSTANCE;
        for (long k = to; k >= from; k--) {
            l = Shapes.cons(Long.valueOf(k), l);
        }
        return l;
    }

    /** The JsArray of {@code xs} in its canonical class (Ints give a {@code long[]}, JsArrays). */
    public static Object arr(Object... xs) {
        return JsArrays.fromBoxed(xs);
    }

    public static Object fn1(Closure.Fn1 f) {
        return Closure.ofFn1(f);
    }

    public static Object fn2(Closure.Fn2 f) {
        return Closure.ofFn2(f);
    }

    public static Object fn3(Closure.Fn3 f) {
        return Closure.ofFn3(f);
    }

    public static long l(Object v) {
        return (Long) v;
    }

    /**
     * A compact rendering: Ints as digits, Floats with a trailing {@code f}, Chars quoted, Strings
     * double-quoted, Empty as {@code <>}, lists {@code [a,b]}, JsArrays {@code #[a,b]}, tuples
     * {@code (a,b)}, Bools {@code True}/{@code False}, Order {@code LT}/{@code EQ}/{@code GT}.
     */
    public static String show(Object v) {
        StringBuilder sb = new StringBuilder();
        show(v, sb);
        return sb.toString();
    }

    private static void show(Object o, StringBuilder sb) {
        Object v = text(o);
        if (v == Empty.INSTANCE) {
            sb.append("<>");
        } else if (v == Rt.LT) {
            sb.append("LT");
        } else if (v == Rt.EQ) {
            sb.append("EQ");
        } else if (v == Rt.GT) {
            sb.append("GT");
        } else if (v instanceof Boolean b) {
            sb.append(b ? "True" : "False");
        } else if (v instanceof Long n) {
            sb.append(n);
        } else if (v instanceof Double d) {
            sb.append(d).append('f');
        } else if (v instanceof ElmChar ch) {
            sb.append('\'').append(ch).append('\'');
        } else if (v instanceof String s) {
            sb.append('"').append(s).append('"');
        } else if (v instanceof Cons) {
            sb.append('[');
            boolean first = true;
            for (Object p = v; p instanceof Cons c; p = c.tail()) {
                if (!first) {
                    sb.append(',');
                }
                first = false;
                show(c.head(), sb);
            }
            sb.append(']');
        } else if (JsArrays.isArray(v)) {
            sb.append("#[");
            for (int k = 0, n = JsArrays.length(v); k < n; k++) {
                if (k > 0) {
                    sb.append(',');
                }
                show(JsArrays.get(v, k), sb);
            }
            sb.append(']');
        } else if (v instanceof eco.runtime.Tuple2 t) {
            sb.append('(');
            show(t.get(0), sb);
            sb.append(',');
            show(t.get(1), sb);
            sb.append(')');
        } else if (v instanceof eco.runtime.Tuple3 t) {
            sb.append('(');
            show(t.get(0), sb);
            sb.append(',');
            show(t.get(1), sb);
            sb.append(',');
            show(t.get(2), sb);
            sb.append(')');
        } else {
            sb.append(v);
        }
    }
}
