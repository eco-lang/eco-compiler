package eco.kernel.elm.json;

import eco.runtime.platform.PortJson;
import eco.runtime.EStr;
import eco.runtime.EStrs;
import eco.runtime.Empty;
import eco.runtime.Rt;
import java.math.BigDecimal;
import java.math.MathContext;
import java.math.RoundingMode;
import java.util.ArrayList;

/**
 * How a {@code Json.Value} port payload crosses the platform's port codec ({@link PortJson}, a port of the
 * test JSON driver test/support/EcoJsonDriver.hpp), installed by {@code eco.kernel.elm.Json}'s static
 * initialiser with {@link PortJson#setJsonBridge}.
 *
 * <ul>
 *   <li>{@link #encode} is {@code ecojson::jsonToJson} (EcoJsonDriver.hpp:671-697): compact JSON in the
 *       driver's own conventions, not {@code JSON.stringify}'s: an Int by {@code std::to_string}, a Float
 *       by {@code ecojson::number} (the shortest {@code %.<p>g} that reads back, :297-310, so {@code 1e+20},
 *       {@code 1e-06}), strings by {@code ecojson::quote} (:264-295: only {@code " \ \n \r \t} have short
 *       escapes, every other unit below 0x20 and every lone surrogate is a backslash-u escape with four lowercase hex
 *       digits), arrays and object members in the Value's order. Anything that is no Value form gives
 *       {@code null} (the driver's {@code default} arm).
 *   <li>{@link #decode} builds the Value of the driver's re-printed JSON text as the native builder does
 *       ({@code eco_json_*}, runtime/src/allocator/DynamicBuilder.cpp:345-354 and :890-930): numbers as Int
 *       or Float Values (NaN never occurs), objects in JavaScript's member order with a repeated key in its
 *       first place with its last value. The text is read by {@link JsonParser}, so an integral Float that
 *       the driver printed without a point or exponent (Float {@code 1.0} as {@code 1}) comes back as the
 *       Int Value 1, where the native builder keeps a Float; no Elm function tells the two apart (they
 *       encode, decode and compare alike).
 * </ul>
 */
public final class PortBridge implements PortJson.JsonBridge {
    /** The one bridge. */
    public static final PortBridge INSTANCE = new PortBridge();

    private PortBridge() {}

    @Override
    public String encode(Object value) {
        StringBuilder out = new StringBuilder();
        // Open containers: the remaining members as {keys or null, values, next index}.
        ArrayList<Object[]> stack = new ArrayList<>();
        ArrayList<int[]> at = new ArrayList<>();
        Object cur = value;
        while (true) {
            switch (JsonValue.classify(cur)) {
                case BOOL -> out.append(cur == Boolean.TRUE ? "true" : "false");
                case INT -> out.append(JsonValue.intOf(cur));
                case FLOAT -> out.append(number(JsonValue.floatOf(cur)));
                case STRING -> quote(cur, out);
                case ARRAY -> {
                    out.append('[');
                    stack.add(new Object[] {null, JsonValue.elements(cur)});
                    at.add(new int[] {0});
                }
                case OBJECT -> {
                    out.append('{');
                    stack.add(new Object[] {JsonValue.keys(cur), JsonValue.values(cur)});
                    at.add(new int[] {0});
                }
                default -> out.append("null");
            }
            while (true) {
                if (stack.isEmpty()) {
                    return out.toString();
                }
                Object[] f = stack.get(stack.size() - 1);
                int[] i = at.get(at.size() - 1);
                Object[] keys = (Object[]) f[0];
                Object[] values = (Object[]) f[1];
                if (i[0] == values.length) {
                    stack.remove(stack.size() - 1);
                    at.remove(at.size() - 1);
                    out.append(keys != null ? '}' : ']');
                    continue;
                }
                if (i[0] > 0) {
                    out.append(',');
                }
                if (keys != null) {
                    quote(keys[i[0]], out);
                    out.append(':');
                }
                cur = values[i[0]];
                i[0]++;
                break;
            }
        }
    }

    @Override
    public Object decode(String json) {
        JsonParser.Result r = JsonParser.parse(EStrs.fromJava(json)); // port text, built once
        if (!r.ok()) {
            throw new IllegalArgumentException("Json.Value port payload is not JSON: " + r.error());
        }
        return r.value();
    }

    // --- The driver's text conventions (EcoJsonDriver.hpp) --------------------------------------------

    /**
     * {@code ecojson::quote} (EcoJsonDriver.hpp:264-295) of the Elm String {@code str}, read by unit in
     * place (a rope flattened once); the port text itself is Java text ({@code PortJson.JsonBridge}).
     */
    static void quote(Object str, StringBuilder out) {
        out.append('"');
        Object v = Rt.estr(str);
        EStr s = v == Empty.INSTANCE ? null : EStrs.flat(v);
        int n = s == null ? 0 : s.length();
        for (int i = 0; i < n; i++) {
            char c = (char) s.unitAt(i);
            if (c == '"') {
                out.append("\\\"");
            } else if (c == '\\') {
                out.append("\\\\");
            } else if (c == '\n') {
                out.append("\\n");
            } else if (c == '\r') {
                out.append("\\r");
            } else if (c == '\t') {
                out.append("\\t");
            } else if (c < 0x20) {
                hex4(c, out);
            } else if (Character.isHighSurrogate(c) && i + 1 < n && Character.isLowSurrogate((char) s.unitAt(i + 1))) {
                out.append(c).append((char) s.unitAt(i + 1));
                i++;
            } else if (Character.isSurrogate(c)) {
                hex4(c, out);
            } else {
                out.append(c);
            }
        }
        out.append('"');
    }

    private static void hex4(char c, StringBuilder out) {
        final String hex = "0123456789abcdef";
        out.append("\\u");
        for (int sh = 12; sh >= 0; sh -= 4) {
            out.append(hex.charAt((c >> sh) & 0xF));
        }
    }

    /** {@code ecojson::number} (EcoJsonDriver.hpp:297-310): the shortest {@code %.<p>g}, p = 1..17, that reads back as {@code d}. */
    static String number(double d) {
        if (!Double.isFinite(d)) {
            return "null";
        }
        for (int p = 1; p <= 17; p++) {
            String s = formatG(d, p);
            if (Double.parseDouble(s) == d) {
                return s;
            }
        }
        return formatG(d, 17);
    }

    /** C's {@code %.<p>g} of a finite {@code d}: p significant digits, exponent form below 1e-4 or from 10^p, trailing zeros dropped. */
    static String formatG(double d, int p) {
        if (d == 0) {
            return Double.doubleToRawLongBits(d) != 0 ? "-0" : "0";
        }
        BigDecimal bd = new BigDecimal(d).round(new MathContext(p, RoundingMode.HALF_EVEN));
        int exp = bd.precision() - bd.scale() - 1;
        if (exp < -4 || exp >= p) {
            String m = stripZeros(bd.movePointLeft(exp).abs().toPlainString());
            int e = Math.abs(exp);
            return (bd.signum() < 0 ? "-" : "") + m + "e" + (exp < 0 ? "-" : "+") + (e < 10 ? "0" : "") + e;
        }
        return stripZeros(bd.toPlainString());
    }

    private static String stripZeros(String s) {
        if (s.indexOf('.') < 0) {
            return s;
        }
        int end = s.length();
        while (s.charAt(end - 1) == '0') {
            end--;
        }
        if (s.charAt(end - 1) == '.') {
            end--;
        }
        return s.substring(0, end);
    }
}
