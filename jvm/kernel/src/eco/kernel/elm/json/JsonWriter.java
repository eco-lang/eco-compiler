package eco.kernel.elm.json;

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

    /** {@code JsonWrite::write}: the text of {@code value} with {@code indent} (clamped to 0..10). */
    public static String write(Object value, long indent) {
        int ind = (int) Math.max(0, Math.min(10, indent));
        StringBuilder out = new StringBuilder();
        ArrayList<Frame> stack = new ArrayList<>();
        Object cur = value;
        while (true) {
            switch (JsonValue.classify(cur)) {
                case NULL, BUILDER, OTHER -> out.append("null");
                case VIEW -> {
                    // A Json.Auto view, written through the mapping (JsonWrite.cpp:269-273).
                    JsonValue.AutoSupport auto = JsonValue.autoSupport();
                    if (auto != null) {
                        auto.writeView(cur, ind, stack.size(), out);
                    } else {
                        out.append("null");
                    }
                }
                case BOOL -> out.append(cur == Boolean.TRUE ? "true" : "false");
                case INT -> out.append(JsonValue.intOf(cur));
                case FLOAT -> writeFloat(JsonValue.floatOf(cur), out);
                case STRING -> writeString(Rt.str(cur), out);
                case ARRAY -> {
                    Object[] e = JsonValue.elements(cur);
                    if (e.length == 0) {
                        out.append("[]");
                    } else {
                        out.append('[');
                        stack.add(new Frame(null, e));
                    }
                }
                case OBJECT -> {
                    Object[] v = JsonValue.values(cur);
                    if (v.length == 0) {
                        out.append("{}");
                    } else {
                        out.append('{');
                        stack.add(new Frame(JsonValue.keys(cur), v));
                    }
                }
            }
            // The next value to write, closing every container that is complete.
            while (true) {
                if (stack.isEmpty()) {
                    return out.toString();
                }
                Frame f = stack.get(stack.size() - 1);
                if (f.i == f.values.length) {
                    boolean obj = f.keys != null;
                    stack.remove(stack.size() - 1);
                    if (ind > 0) {
                        newline(out, ind, stack.size());
                    }
                    out.append(obj ? '}' : ']');
                    continue;
                }
                if (f.i > 0) {
                    out.append(',');
                }
                if (ind > 0) {
                    newline(out, ind, stack.size());
                }
                if (f.keys != null) {
                    writeString(Rt.str(f.keys[f.i]), out);
                    out.append(ind > 0 ? ": " : ":");
                }
                cur = f.values[f.i];
                f.i++;
                break;
            }
        }
    }

    private static void newline(StringBuilder out, int indent, int depth) {
        out.append('\n');
        out.repeat(' ', indent * depth);
    }

    /** {@code writeFloat}: a finite Float as JavaScript prints it, a non-finite one as {@code null}. */
    static void writeFloat(double d, StringBuilder out) {
        if (Double.isNaN(d) || Double.isInfinite(d)) {
            out.append("null");
            return;
        }
        out.append(JsNumber.toString(d));
    }

    /** {@code writeString}: the quoted, escaped JSON string of {@code s} (the {@code Escaper}). */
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
                            escapeUnit(u, out);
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
                    escapeUnit(u, out);
                }
            } else if (Character.isLowSurrogate(u)) {
                escapeUnit(u, out);
            } else {
                out.append(u);
            }
        }
        out.append('"');
    }

    private static void escapeUnit(int u, StringBuilder out) {
        out.append("\\u");
        for (int sh = 12; sh >= 0; sh -= 4) {
            out.append(HEX[(u >> sh) & 0xF]);
        }
    }
}
