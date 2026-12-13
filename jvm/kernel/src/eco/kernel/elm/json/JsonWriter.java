package eco.kernel.elm.json;

import eco.runtime.EStr;
import eco.runtime.EStrBuilder;
import eco.runtime.EStrs;
import eco.runtime.Empty;
import eco.runtime.JsNumber;
import eco.runtime.Rt;
import java.util.ArrayList;

/**
 * The JSON text of a Value, as {@code JSON.stringify(value, null, indent)} gives it: a port of
 * elm-kernel-cpp/src/json/JsonWrite.cpp. Iterative, with an explicit stack of open containers.
 *
 * <ul>
 *   <li>{@code indent} is clamped to 0..10; above 0 each element or member goes on its own line, indented
 *       by {@code indent} spaces per level, and a member's colon is followed by a space; empty containers
 *       print as {@code []} and {@code {}}.
 *   <li>An Int prints exactly ({@code std::to_chars}, JsonWrite.cpp:112-117); a Float as JavaScript's
 *       {@code Number#toString} ({@link JsNumber}, {@code StringOps::formatFloatShortest}), and a non-finite
 *       one as {@code null} (JsonWrite.cpp:119-126).
 *   <li>Strings escape the quote, the backslash and backspace, form feed, newline, carriage return and tab
 *       by their two-character escapes, every other unit below 0x20 as a six-character escape with four
 *       lowercase hex digits, and a lone surrogate the same way; a valid surrogate pair and
 *       every other character are written as they are (JsonWrite.cpp:28-110).
 *   <li>A Json.Auto view (eco/experimental) is written through the mapping ({@link JsonValue.AutoSupport}).
 *   <li>Anything that is no Value form (an unfinished builder, a user value) prints as {@code null}.
 * </ul>
 */
public final class JsonWriter {
    private JsonWriter() {}

    private static final char[] HEX = "0123456789abcdef".toCharArray();

    private static final class Frame {
        final Object[] keys; // null for an array
        final Object[] values;
        int i;

        Frame(Object[] keys, Object[] values) {
            this.keys = keys;
            this.values = values;
        }
    }

    /**
     * {@code JsonWrite::write}: the text of {@code value} with {@code indent} (clamped to 0..10), as an
     * Elm String built in an {@link EStrBuilder} (byte form when all ASCII; phase 5, H7).
     */
    public static Object writeValue(Object value, long indent) {
        int ind = (int) Math.max(0, Math.min(10, indent));
        EStrBuilder out = new EStrBuilder(64);
        ArrayList<Frame> stack = new ArrayList<>();
        Object cur = value;
        while (true) {
            switch (JsonValue.classify(cur)) {
                case NULL, BUILDER, OTHER -> out.appendJava("null");
                case VIEW -> {
                    // A Json.Auto view, written through the mapping (JsonWrite.cpp:269-273), whose
                    // writer produces Java text (JsonValue.AutoSupport).
                    JsonValue.AutoSupport auto = JsonValue.autoSupport();
                    if (auto != null) {
                        StringBuilder sb = new StringBuilder();
                        auto.writeView(cur, ind, stack.size(), sb);
                        out.appendJava(sb);
                    } else {
                        out.appendJava("null");
                    }
                }
                case BOOL -> out.appendJava(cur == Boolean.TRUE ? "true" : "false");
                case INT -> out.appendJava(Long.toString(JsonValue.intOf(cur)));
                case FLOAT -> writeFloat(JsonValue.floatOf(cur), out);
                case STRING -> writeString(cur, out);
                case ARRAY -> {
                    Object[] e = JsonValue.elements(cur);
                    if (e.length == 0) {
                        out.appendJava("[]");
                    } else {
                        out.appendUnit('[');
                        stack.add(new Frame(null, e));
                    }
                }
                case OBJECT -> {
                    Object[] v = JsonValue.values(cur);
                    if (v.length == 0) {
                        out.appendJava("{}");
                    } else {
                        out.appendUnit('{');
                        stack.add(new Frame(JsonValue.keys(cur), v));
                    }
                }
            }
            // The next value to write, closing every container that is complete.
            while (true) {
                if (stack.isEmpty()) {
                    return out.build();
                }
                Frame f = stack.get(stack.size() - 1);
                if (f.i == f.values.length) {
                    boolean obj = f.keys != null;
                    stack.remove(stack.size() - 1);
                    if (ind > 0) {
                        newline(out, ind, stack.size());
                    }
                    out.appendUnit(obj ? '}' : ']');
                    continue;
                }
                if (f.i > 0) {
                    out.appendUnit(',');
                }
                if (ind > 0) {
                    newline(out, ind, stack.size());
                }
                if (f.keys != null) {
                    writeString(f.keys[f.i], out);
                    if (ind > 0) {
                        out.appendUnit(':').appendUnit(' ');
                    } else {
                        out.appendUnit(':');
                    }
                }
                cur = f.values[f.i];
                f.i++;
                break;
            }
        }
    }

    /** {@link #writeValue} as Java text (for tests and Java callers). */
    public static String write(Object value, long indent) {
        return EStrs.toJava(writeValue(value, indent));
    }

    private static void newline(EStrBuilder out, int indent, int depth) {
        out.appendUnit('\n');
        for (int k = indent * depth; k > 0; k--) {
            out.appendUnit(' ');
        }
    }

    /** {@code writeFloat}: a finite Float as JavaScript prints it, a non-finite one as {@code null}. */
    static void writeFloat(double d, EStrBuilder out) {
        if (Double.isNaN(d) || Double.isInfinite(d)) {
            out.appendJava("null");
            return;
        }
        out.appendJava(JsNumber.toString(d));
    }

    /**
     * {@code writeString} (the {@code Escaper}, JsonWrite.cpp:28-110) of the Elm String {@code str}
     * (Empty, {@link EStr}, {@link eco.runtime.ERope}, or a Java literal), read run by run: the
     * stretches that need no escape are copied whole.
     */
    public static void writeString(Object str, EStrBuilder out) {
        out.appendUnit('"');
        Object s = Rt.estr(str);
        if (s instanceof EStr e) {
            writeRun(e, out);
        } else if (s != Empty.INSTANCE) {
            writeRun(EStrs.flat(s), out);
        }
        out.appendUnit('"');
    }

    private static void writeRun(EStr e, EStrBuilder out) {
        int n = e.length();
        int from = 0;
        int i = 0;
        while (i < n) {
            int u = e.unitAt(i);
            if (u >= 0x20 && u != '"' && u != '\\' && (u < 0xD800 || u > 0xDFFF)) {
                i++;
                continue;
            }
            if (u >= 0xD800 && u <= 0xDBFF && i + 1 < n) {
                int v = e.unitAt(i + 1);
                if (v >= 0xDC00 && v <= 0xDFFF) {
                    i += 2; // a valid pair is written as it is
                    continue;
                }
            }
            if (i > from) {
                out.append(e, from, i);
            }
            escape(u, out);
            i++;
            from = i;
        }
        if (n > from) {
            out.append(e, from, n);
        }
    }

    /** The escape of the unit {@code u}: a two-character escape, or a six-character one. */
    private static void escape(int u, EStrBuilder out) {
        switch (u) {
            case '"' -> out.appendUnit('\\').appendUnit('"');
            case '\\' -> out.appendUnit('\\').appendUnit('\\');
            case '\b' -> out.appendUnit('\\').appendUnit('b');
            case '\f' -> out.appendUnit('\\').appendUnit('f');
            case '\n' -> out.appendUnit('\\').appendUnit('n');
            case '\r' -> out.appendUnit('\\').appendUnit('r');
            case '\t' -> out.appendUnit('\\').appendUnit('t');
            default -> escapeUnit(u, out); // another control unit, or a lone surrogate
        }
    }

    private static void escapeUnit(int u, EStrBuilder out) {
        out.appendUnit('\\').appendUnit('u');
        for (int sh = 12; sh >= 0; sh -= 4) {
            out.appendUnit(HEX[(u >> sh) & 0xF]);
        }
    }

    /**
     * {@code writeString} into Java text, for Json.Auto's view writer ({@code JsonMapping.writeView},
     * whose output is the {@link JsonValue.AutoSupport} {@code StringBuilder}).
     */
    public static void writeString(String s, StringBuilder out) {
        out.append('"');
        int n = s.length();
        for (int i = 0; i < n; i++) {
            char u = s.charAt(i);
            if (u < 0x80) {
                switch (u) {
                    case '"' -> out.append("\\\"");
                    case '\\' -> out.append("\\\\");
                    case '\b' -> out.append("\\b");
                    case '\f' -> out.append("\\f");
                    case '\n' -> out.append("\\n");
                    case '\r' -> out.append("\\r");
                    case '\t' -> out.append("\\t");
                    default -> {
                        if (u < 0x20) {
                            escapeUnitJava(u, out);
                        } else {
                            out.append(u);
                        }
                    }
                }
            } else if (Character.isHighSurrogate(u)) {
                if (i + 1 < n && Character.isLowSurrogate(s.charAt(i + 1))) {
                    out.append(u).append(s.charAt(i + 1));
                    i++;
                } else {
                    escapeUnitJava(u, out);
                }
            } else if (Character.isLowSurrogate(u)) {
                escapeUnitJava(u, out);
            } else {
                out.append(u);
            }
        }
        out.append('"');
    }

    private static void escapeUnitJava(int u, StringBuilder out) {
        out.append("\\u");
        for (int sh = 12; sh >= 0; sh -= 4) {
            out.append(HEX[(u >> sh) & 0xF]);
        }
    }
}
