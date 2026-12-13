package eco.kernel.elm.json;

import eco.runtime.EStr;
import eco.runtime.EStrBuilder;
import eco.runtime.EStrs;
import eco.runtime.Rt;
import java.util.ArrayList;
import java.util.HashMap;

/**
 * JSON text to a {@code Json.Value}, as JavaScript's {@code JSON.parse} reads it: a port of the lexer and
 * parser of elm-kernel-cpp/src/json/JsonLex.hpp (its {@code parseUnits} path: an Elm String is read in
 * place by UTF-16 unit, byte form or char form, so positions are UTF-16 indexes whatever the form; a
 * rope is flattened once, cached in the node) together with the heap sink of JsonExports.cpp:381-466
 * ({@code HeapSink}). No {@code java.lang.String} copy of the document is made (phase 5, H7).
 *
 * <p>A string without escapes is a slice of the document ({@link EStrs#sub}: at most 128 units are
 * copied, so short keys and values never pin the document; a longer run shares it, H4); one with
 * escapes is decoded into an {@link EStrBuilder} (byte form when all ASCII). Native copies every
 * parsed string (JsonExports.cpp:619-626); the form is invisible.
 *
 * <p>Numbers: an integer of up to 18 digits is exact; one of 19 digits is an Int when it fits i64; a
 * decimal with at most 15 significant digits and a power-of-ten exponent within +-22 is exact by one
 * multiply or divide; anything else is read by {@link Double#parseDouble}, which rounds correctly as
 * glibc's {@code strtod} does, on text this lexer has already checked against the JSON grammar (it never
 * sees {@code Infinity}, hex floats or a leading {@code +}). An integer outside i64 becomes a Float, as does
 * {@code -0}; overflow gives the infinities and underflow 0 or a subnormal, as {@code JSON.parse} does.
 *
 * <p>A {@code \\uXXXX} lone surrogate is kept as that one unit, as JavaScript keeps it. Objects take
 * JavaScript's member order ({@link JsonBuild#objectOf}); a repeated key keeps its first position and its
 * last value; {@code __proto__} is an ordinary key. Iterative, with an explicit stack of open containers,
 * so the nesting depth is bounded by memory only (JsonLex.hpp:20-21). Errors are
 * {@code "<message> at position N"} (N in UTF-16 units) or {@code "Unexpected end of JSON input"}.
 */
public final class JsonParser {
    /** The document, or null when it is empty. */
    private final EStr s;
    private int at;
    private final int end;
    private String error;

    /** Open containers: 'a' array, 'o' object (JsonLex.hpp {@code stack_}). */
    private byte[] stack = new byte[16];
    private int depth;

    // The heap sink: every value made so far, and for each open container where its values and keys start.
    private final ArrayList<Object> vals = new ArrayList<>();
    private final ArrayList<Key> memberKeys = new ArrayList<>();
    private int[] openVals = new int[16];
    private int[] openKeys = new int[16];
    private int open;
    /** Object keys interned for the parse: each distinct key text is one Key (HeapSink's intern table). */
    private final HashMap<Object, Key> keyTable = new HashMap<>();
    /** Numbers the objects as they close, for {@link Key#seen} (HeapSink's {@code stamp}). */
    private long stamp;

    /**
     * One distinct key text of the parse: its String (Empty for ""), its array index or
     * {@link JsonBuild#NO_INDEX}, and the {@link #stamp} of the last object that held it
     * (HeapSink's {@code keyStrs}, {@code keyIndex} and {@code keySeen}).
     */
    private static final class Key {
        final Object string;
        final long index;
        long seen;

        Key(Object text) {
            this.string = text;
            this.index = JsonBuild.arrayIndexOf(text);
        }
    }

    private JsonParser(EStr s) {
        this.s = s;
        this.end = s == null ? 0 : s.length();
    }

    /** The unit at {@code i} ({@code 0 <= i < end}). */
    private int u(int i) {
        return s.unitAt(i);
    }

    /** The outcome of a parse: the Value, or the parser's message. */
    public record Result(Object value, String error) {
        public boolean ok() {
            return error == null;
        }
    }

    /** Parses the Elm String {@code text} ({@code parseElmString}, JsonExports.cpp:714-728). */
    public static Result parse(Object text) {
        JsonParser p = new JsonParser(EStrs.flat(Rt.estr(text)));
        if (!p.parseAll()) {
            return new Result(null, p.error);
        }
        return new Result(p.vals.get(0), null);
    }

    private boolean parseAll() {
        skipWs();
        if (!parseDocument()) {
            return false;
        }
        skipWs();
        if (at != end) {
            return fail("Unexpected non-whitespace character after JSON");
        }
        return true;
    }

    private static boolean isWs(int c) {
        return c == ' ' || c == '\t' || c == '\n' || c == '\r';
    }

    private void skipWs() {
        while (at != end && isWs(u(at))) {
            at++;
        }
    }

    private boolean fail(String what) {
        error = what + " at position " + at;
        return false;
    }

    private boolean unexpected() {
        if (at == end) {
            error = "Unexpected end of JSON input";
            return false;
        }
        int c = u(at);
        StringBuilder msg = new StringBuilder("Unexpected token ");
        if (c >= 0x20 && c < 0x7F) {
            msg.append('\'').append((char) c).append('\'');
        } else {
            msg.append("U+");
            final String hex = "0123456789ABCDEF";
            for (int sh = 12; sh >= 0; sh -= 4) {
                msg.append(hex.charAt((c >> sh) & 0xF));
            }
        }
        return fail(msg.toString());
    }

    private void push(byte kind) {
        if (depth == stack.length) {
            stack = java.util.Arrays.copyOf(stack, depth * 2);
        }
        stack[depth++] = kind;
    }

    // --- The document (JsonLex.hpp parseDocument) -----------------------------------------------------

    private boolean parseDocument() {
        boolean needValue = true;
        while (true) {
            if (needValue) {
                if (at == end) {
                    return unexpected();
                }
                int c = u(at);
                if (c == '{') {
                    at++;
                    beginContainer();
                    skipWs();
                    if (at != end && u(at) == '}') {
                        at++;
                        endObject();
                    } else {
                        push((byte) 'o');
                        if (!parseKeyColon()) {
                            return false;
                        }
                        skipWs();
                        continue; // the member's value
                    }
                } else if (c == '[') {
                    at++;
                    beginContainer();
                    skipWs();
                    if (at != end && u(at) == ']') {
                        at++;
                        endArray();
                    } else {
                        push((byte) 'a');
                        continue; // the first element
                    }
                } else if (!parseScalar(c)) {
                    return false;
                }
            }
            // A value is complete: close containers, or move to the next element or member.
            needValue = false;
            while (true) {
                if (depth == 0) {
                    return true;
                }
                skipWs();
                if (at == end) {
                    return unexpected();
                }
                int c = u(at);
                if (stack[depth - 1] == 'a') {
                    if (c == ',') {
                        at++;
                        skipWs();
                        needValue = true;
                        break;
                    }
                    if (c == ']') {
                        at++;
                        depth--;
                        endArray();
                        continue;
                    }
                    return unexpected();
                }
                if (c == ',') {
                    at++;
                    skipWs();
                    if (!parseKeyColon()) {
                        return false;
                    }
                    skipWs();
                    needValue = true;
                    break;
                }
                if (c == '}') {
                    at++;
                    depth--;
                    endObject();
                    continue;
                }
                return unexpected();
            }
        }
    }

    private boolean parseKeyColon() {
        if (at == end || u(at) != '"') {
            return unexpected();
        }
        Object k = lexString();
        if (k == null) {
            return false;
        }
        memberKeys.add(intern(k));
        skipWs();
        if (at == end || u(at) != ':') {
            return unexpected();
        }
        at++;
        return true;
    }

    private boolean literal(String word) {
        int n = word.length();
        if (end - at < n) {
            at = end;
            return unexpected();
        }
        for (int i = 0; i < n; i++) {
            if (u(at + i) != word.charAt(i)) {
                at += i;
                return unexpected();
            }
        }
        at += n;
        return true;
    }

    private boolean parseScalar(int c) {
        switch (c) {
            case '"' -> {
                Object str = lexString();
                if (str == null) {
                    return false;
                }
                vals.add(str);

                return true;
            }
            case 't' -> {
                if (!literal("true")) {
                    return false;
                }
                vals.add(Boolean.TRUE);
                return true;
            }
            case 'f' -> {
                if (!literal("false")) {
                    return false;
                }
                vals.add(Boolean.FALSE);
                return true;
            }
            case 'n' -> {
                if (!literal("null")) {
                    return false;
                }
                vals.add(JsonValue.NULL);
                return true;
            }
            default -> {
                if (c == '-' || (c >= '0' && c <= '9')) {
                    return lexNumber();
                }
                return unexpected();
            }
        }
    }

    // --- The sink (HeapSink, JsonExports.cpp:381-466) -------------------------------------------------

    private void beginContainer() {
        if (open == openVals.length) {
            openVals = java.util.Arrays.copyOf(openVals, open * 2);
            openKeys = java.util.Arrays.copyOf(openKeys, open * 2);
        }
        openVals[open] = vals.size();
        openKeys[open] = memberKeys.size();
        open++;
    }

    private Object[] takeVals(int from) {
        int n = vals.size() - from;
        if (n == 0) {
            return JsonValue.NO_ELEMENTS;
        }
        Object[] out = vals.subList(from, vals.size()).toArray();
        vals.subList(from, vals.size()).clear();
        return out;
    }

    private void endArray() {
        open--;
        Object[] elements = takeVals(openVals[open]);
        vals.add(JsonValue.arrayForm(elements));
    }

    private void endObject() {
        open--;
        Object[] values = takeVals(openVals[open]);
        int k0 = openKeys[open];
        int n = values.length;
        Object[] keys = new Object[n];
        // A key seen twice in this object, or an array-index key, needs JavaScript's member order.
        stamp++;
        boolean reorder = false;
        for (int i = 0; i < n; i++) {
            Key k = memberKeys.get(k0 + i);
            reorder |= k.seen == stamp || k.index != JsonBuild.NO_INDEX;
            k.seen = stamp;
            keys[i] = k.string;
        }
        memberKeys.subList(k0, memberKeys.size()).clear();
        vals.add(reorder ? JsonBuild.objectOf(keys, values, n) : JsonValue.objectForm(keys, values));
    }

    /** The one Key of the key text {@code k} for this parse. */
    private Key intern(Object k) {
        Key key = keyTable.get(k);
        if (key == null) {
            key = new Key(k);
            keyTable.put(k, key);
        }
        return key;
    }

    // --- Strings (JsonLex.hpp lexString, the UTF-16 path) ---------------------------------------------

    private static int hexVal(int c) {
        if (c >= '0' && c <= '9') {
            return c - '0';
        }
        if (c >= 'a' && c <= 'f') {
            return c - 'a' + 10;
        }
        if (c >= 'A' && c <= 'F') {
            return c - 'A' + 10;
        }
        return -1;
    }

    /**
     * Lexes the string at {@code at} (a quote), leaving {@code at} past its closing quote: its String
     * value (Empty for ""), or null on error.
     */
    private Object lexString() {
        at++; // the opening quote
        int start = at;
        // Fast path: no escape and no control character.
        int q = at;
        while (q != end) {
            int c = u(q);
            if (c == '"') {
                at = q + 1;
                return EStrs.sub(s, start, q);
            }
            if (c == '\\' || c < 0x20) {
                break;
            }
            q++;
        }
        at = q;
        return lexStringEscaped(start);
    }

    /**
     * The slow path of {@link #lexString}: {@code at} is at the first escape or control unit of the
     * string whose units start at {@code start}; decodes the rest into a builder.
     */
    private Object lexStringEscaped(int start) {
        EStrBuilder sb = new EStrBuilder(at - start + 16);
        sb.append(s, start, at);
        while (true) {
            if (at == end) {
                error = "Unterminated string in JSON at position " + at;
                return null;
            }
            int c = u(at);
            if (c == '"') {
                at++;
                break;
            }
            if (c < 0x20) {
                fail("Bad control character in string literal");
                return null;
            }
            if (c == '\\') {
                at++;
                if (at == end) {
                    unexpected();
                    return null;
                }
                int e = u(at);
                switch (e) {
                    case '"' -> sb.appendUnit('"');
                    case '\\' -> sb.appendUnit('\\');
                    case '/' -> sb.appendUnit('/');
                    case 'b' -> sb.appendUnit('\b');
                    case 'f' -> sb.appendUnit('\f');
                    case 'n' -> sb.appendUnit('\n');
                    case 'r' -> sb.appendUnit('\r');
                    case 't' -> sb.appendUnit('\t');
                    case 'u' -> {
                        if (end - at < 5) {
                            at = end;
                            fail("Bad Unicode escape in JSON");
                            return null;
                        }
                        int v = 0;
                        for (int k = 1; k <= 4; k++) {
                            int d = hexVal(u(at + k));
                            if (d < 0) {
                                at += k;
                                fail("Bad Unicode escape in JSON");
                                return null;
                            }
                            v = v * 16 + d;
                        }
                        sb.appendUnit(v);
                        at += 4;
                    }
                    default -> {
                        fail("Bad escaped character in JSON");
                        return null;
                    }
                }
                at++;
                continue;
            }
            sb.appendUnit(c);
            at++;
        }
        return sb.build();
    }

    // --- Numbers (JsonLex.hpp lexNumber) -----------------------------------------------------------------

    private static final double[] POW10 = {
        1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9, 1e10, 1e11,
        1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22
    };

    private boolean isDigit() {
        return at != end && u(at) >= '0' && u(at) <= '9';
    }

    private boolean lexNumber() {
        int start = at;
        boolean neg = false;
        if (u(at) == '-') {
            neg = true;
            at++;
        }
        if (at == end) {
            return unexpected();
        }
        // Integer part. `mant` is unsigned: up to 19 digits.
        long mant = 0;
        int digits = 0; // significant digits accumulated in `mant`
        int dropped = 0; // integer digits not accumulated (beyond 19)
        int intDigits = 0;
        int c0 = u(at);
        if (c0 == '0') {
            at++;
            intDigits = 1;
        } else if (c0 >= '1' && c0 <= '9') {
            while (isDigit()) {
                if (digits < 19) {
                    mant = mant * 10 + (u(at) - '0');
                    digits++;
                } else {
                    dropped++;
                }
                intDigits++;
                at++;
            }
        } else {
            return unexpected();
        }
        boolean isFloat = false;
        int fracDigits = 0; // fraction digits accumulated in `mant`
        boolean fracLost = false;
        if (at != end && u(at) == '.') {
            isFloat = true;
            at++;
            if (!isDigit()) {
                return unexpected();
            }
            while (isDigit()) {
                if (digits < 19) {
                    mant = mant * 10 + (u(at) - '0');
                    if (mant != 0) {
                        digits++;
                    }
                    fracDigits++;
                } else {
                    fracLost = true;
                }
                at++;
            }
        }
        int exp = 0;
        boolean expBig = false;
        if (at != end && (u(at) == 'e' || u(at) == 'E')) {
            isFloat = true;
            at++;
            boolean expNeg = false;
            if (at != end && (u(at) == '+' || u(at) == '-')) {
                expNeg = u(at) == '-';
                at++;
            }
            if (!isDigit()) {
                return unexpected();
            }
            while (isDigit()) {
                if (exp < 100000) {
                    exp = exp * 10 + (u(at) - '0');
                } else {
                    expBig = true;
                }
                at++;
            }
            if (expNeg) {
                exp = -exp;
            }
        }
        if (!isFloat) {
            // An integer: exact when it fits i64; -0 is a Float.
            if (dropped == 0 && intDigits <= 19) {
                if (neg) {
                    if (mant == 0) {
                        vals.add(JsonValue.makeFloat(-0.0));
                        return true;
                    }
                    if (Long.compareUnsigned(mant, Long.MIN_VALUE) <= 0) {
                        vals.add(JsonValue.makeInt(-mant)); // -(2^63) wraps to Long.MIN_VALUE
                        return true;
                    }
                } else if (mant >= 0) {
                    vals.add(JsonValue.makeInt(mant));
                    return true;
                }
            }
            vals.add(JsonValue.makeFloat(slowFloat(start)));
            return true;
        }
        // A decimal: exact by one multiply or divide when the significand fits 53 bits (<= 15 digits here)
        // and the power of ten is exact (|e| <= 22).
        if (!fracLost && dropped == 0 && !expBig && digits <= 15) {
            int e = exp - fracDigits;
            if (mant == 0) {
                vals.add(JsonValue.makeFloat(neg ? -0.0 : 0.0));
                return true;
            }
            if (e >= 0 && e <= 22) {
                double v = (double) mant * POW10[e];
                vals.add(JsonValue.makeFloat(neg ? -v : v));
                return true;
            }
            if (e < 0 && e >= -22) {
                double v = (double) mant / POW10[-e];
                vals.add(JsonValue.makeFloat(neg ? -v : v));
                return true;
            }
        }
        vals.add(JsonValue.makeFloat(slowFloat(start)));
        return true;
    }

    /** {@code slowFloat}: the checked number text from {@code start} read with correct rounding. */
    private double slowFloat(int start) {
        // The number text is short and ASCII (checked by the lexer); the JDK parser needs Java text.
        return Double.parseDouble(EStrs.toJava(EStrs.sub(s, start, at)));
    }
}
