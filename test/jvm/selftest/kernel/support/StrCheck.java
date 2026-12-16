package kernel.support;

import eco.runtime.Cons;
import eco.runtime.Custom;
import eco.runtime.ElmChar;
import eco.runtime.Empty;
import eco.runtime.Shapes;
import eco.runtime.Tuple2;
import java.util.ArrayList;
import java.util.List;
import java.util.Objects;

/**
 * Check counter and value helpers for the String and Char kernel self-tests (test/jvm/selftest/README.md):
 * fail by exit status. Values are rendered by {@link #show} so a check can compare one string.
 */
public final class StrCheck {
    private final String name;
    private int checks;
    private int failures;

    private StrCheck(String name) {
        this.name = name;
    }

    public static StrCheck start(String name) {
        return new StrCheck(name);
    }

    /** Checks that {@code got} equals {@code want} ({@code Objects.equals}). */
    public void eq(String what, Object want, Object got) {
        checks++;
        if (!Objects.equals(text(want), text(got))) {
            failures++;
            System.out.println("FAIL " + what + "\n  want: " + show(want) + "\n  got:  " + show(got));
        }
    }

    /** Checks that the rendering of the Elm value {@code got} ({@link #show}) is {@code want}. */
    public void shows(String what, String want, Object got) {
        checks++;
        String s = show(got);
        if (!want.equals(s)) {
            failures++;
            System.out.println("FAIL " + what + "\n  want: " + want + "\n  got:  " + s);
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

    /** Prints the summary and exits non-zero if any check failed. */
    public void done() {
        System.out.println(name + ": " + checks + " checks, " + failures + " failures");
        if (failures > 0) {
            System.exit(1);
        }
    }

    // --- Values ---------------------------------------------------------------------------------

    /** The Elm String value of {@code s} ({@code EStrs.fromJava}): Empty for {@code ""}, else an EStr. */
    public static Object s(String s) {
        return eco.runtime.EStrs.fromJava(s);
    }


    /** The text of the code points {@code cps}, a surrogate value written as its own unit. */
    public static String codes(int... cps) {
        StringBuilder sb = new StringBuilder();
        for (int cp : cps) {
            if (cp < 0x10000) {
                sb.append((char) cp);
            } else {
                sb.appendCodePoint(cp);
            }
        }
        return sb.toString();
    }

    /** The Elm list of {@code items}. */
    public static Object list(Object... items) {
        Object r = Empty.INSTANCE;
        for (int i = items.length - 1; i >= 0; i--) {
            r = Shapes.cons(items[i], r);
        }
        return r;
    }

    /** The elements of the Elm list {@code l}. */
    public static List<Object> elems(Object l) {
        List<Object> out = new ArrayList<>();
        for (Object p = l; p instanceof Cons c; p = c.tail()) {
            out.add(c.head());
        }
        return out;
    }

    /** The UTF-16 units of {@code s} as hex, space separated ("" for Empty). */
    public static String units(Object v) {
        String s = v == Empty.INSTANCE ? "" : (String) text(v);
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < s.length(); i++) {
            if (i > 0) {
                sb.append(' ');
            }
            sb.append(Integer.toHexString(s.charAt(i)).toUpperCase(java.util.Locale.ROOT));
        }
        return sb.toString();
    }

    /**
     * A rendering of an Elm value close to Debug.toString: Strings quoted (Empty in a String position
     * cannot be told from {@code []}/{@code Nothing}, so it renders as {@code <empty>}), Chars as
     * {@code 'c'} or {@code U+XXXX}, lists in brackets, {@code Just x}, tuples. A zero-length
     * {@code java.lang.String} renders as {@code BAD""} so a D4 violation shows.
     */
    public static String show(Object o) {
        Object v = text(o);
        if (v == Empty.INSTANCE) {
            return "<empty>";
        }
        if (v instanceof String s) {
            if (s.isEmpty()) {
                return "BAD\"\"";
            }
            StringBuilder sb = new StringBuilder("\"");
            for (char c : s.toCharArray()) {
                if (c == '\n') {
                    sb.append("\\n");
                } else if (c < 0x20 || c >= 0x7f) {
                    sb.append(String.format("\\u%04X", (int) c));
                } else {
                    sb.append(c);
                }
            }
            return sb.append('"').toString();
        }
        if (v instanceof ElmChar c) {
            return c.code >= 0x20 && c.code < 0x7f ? "'" + (char) c.code + "'" : String.format("U+%04X", c.code);
        }
        if (v instanceof Cons) {
            StringBuilder sb = new StringBuilder("[");
            boolean first = true;
            for (Object e : elems(v)) {
                if (!first) {
                    sb.append(',');
                }
                first = false;
                sb.append(show(e));
            }
            return sb.append(']').toString();
        }
        if (v instanceof Custom c && c.tag() == 0 && c.arity() == 1) {
            return "Just " + show(c.get(0));
        }
        if (v instanceof Tuple2 t) {
            return "(" + show(t.get(0)) + "," + show(t.get(1)) + ")";
        }
        return String.valueOf(v);
    }
}
