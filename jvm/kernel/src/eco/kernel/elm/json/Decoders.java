package eco.kernel.elm.json;

import eco.kernel.platform.KSlot;
import eco.runtime.ApplyArgs;
import eco.runtime.ChunkBuilder;
import eco.runtime.Closure;
import eco.runtime.Cons;
import eco.runtime.Custom;
import eco.runtime.EStrs;
import eco.runtime.Empty;
import eco.runtime.JsArrays;
import eco.runtime.ListCursor;
import eco.runtime.NullCons;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import eco.runtime.Tuple2;
import java.util.ArrayList;

/**
 * elm/json's decoders and their interpreter: a port of the decoder half of
 * elm-kernel-cpp/src/json/JsonExports.cpp ({@code DEC_*} at :71-93, {@code runDecoder} at :2105-2459,
 * {@code Json.run}/{@code runOnString} at :2670-2714).
 *
 * <p>A {@code Decoder} has native's form: a decoder with no arguments ({@code string}, {@code bool},
 * {@code int}, {@code float}, {@code value}) is the null-cons constant of its tag, every other a
 * {@link Custom} of its tag whose fields are its arguments in the order the kernel takes them ({@code index}'s
 * Int and a typed {@code succeed}/{@code null} argument are typed slots: no box). Debug printing therefore shows a decoder as natively.
 *
 * <p>Results are elm/core {@code Result}s ({@code Ok} tag 0, {@code Err} tag 1) and errors elm/json's
 * {@code Json.Decode.Error} ({@code Field} 0, {@code Index} 1, {@code OneOf} 2, {@code Failure} 3), built as
 * elm/json's JavaScript kernel builds them, so {@code errorToString} gives the same text.
 *
 * <p>Recursion: the interpreter recurses once per nested decoder applied to a nested value, as natively
 * (so its depth is bounded by the decoder's and the JSON's nesting, not by a list's length); {@code andThen}
 * runs its continuation in a loop, not by a further call.
 */
public final class Decoders {
    private Decoders() {}

    public static final int DEC_STRING = 0;
    public static final int DEC_BOOL = 1;
    public static final int DEC_INT = 2;
    public static final int DEC_FLOAT = 3;
    public static final int DEC_NULL = 4;
    public static final int DEC_LIST = 5;
    public static final int DEC_ARRAY = 6;
    public static final int DEC_FIELD = 7;
    public static final int DEC_INDEX = 8;
    public static final int DEC_KEYVALUE = 9;
    public static final int DEC_VALUE = 10;
    public static final int DEC_SUCCEED = 11;
    public static final int DEC_FAIL = 12;
    public static final int DEC_ANDTHEN = 13;
    public static final int DEC_ONEOF = 14;
    public static final int DEC_MAP1 = 15;
    public static final int DEC_MAP8 = 22;
    /** Json.Auto's decoder node ({@code json::kDecAuto}), built by eco/experimental's JsonAuto kernel. */
    public static final int DEC_AUTO = 23;

    static final int ERR_FIELD = 0;
    static final int ERR_INDEX = 1;
    static final int ERR_ONE_OF = 2;
    static final int ERR_FAILURE = 3;

    /** {@code makeDecoder0}: the decoder with no arguments for {@code tag}, its null-cons constant. */
    public static Object decoder0(int tag) {
        return NullCons.of(tag);
    }

    /** A decoder of {@code tag} with the arguments {@code args}, in the order the kernel takes them. */
    public static Object decoder(int tag, Object... args) {
        return Shapes.custom(tag, args);
    }

    // --- Results and errors (JsonExports.cpp:104-180) ------------------------------------------------

    static Object ok(Object v) {
        return Shapes.customO(0, v);
    }

    /** {@code Ok v} of a slot, {@code v} in its kind. */
    private static Object okSlot(KSlot v) {
        return switch (v.kind) {
            case Shapes.KIND_INT -> Shapes.customJ(0, v.j());
            case Shapes.KIND_FLOAT -> Shapes.customD(0, v.d());
            case Shapes.KIND_CHAR -> Shapes.customC(0, v.c());
            default -> ok(v.ref);
        };
    }

    private static Object err(Object e) {
        return Shapes.customO(1, e);
    }

    private static boolean isOk(Object r) {
        return ((Custom) r).tag() == 0;
    }

    private static Object payload(Object r) {
        return ((Custom) r).get(0);
    }

    /** The cell {@code payload :: tail} of the {@code Ok} result {@code r}, its payload copied in its kind (no box). */
    private static Object consPayload(Object r, Object tail) {
        Custom c = (Custom) r;
        return switch (c.kind(0)) {
            case Shapes.KIND_INT -> Shapes.cons(c.getLong(0), tail);
            case Shapes.KIND_FLOAT -> Shapes.cons(c.getDouble(0), tail);
            case Shapes.KIND_CHAR -> Shapes.consChar(c.getChar(0), tail);
            default -> Shapes.cons(c.get(0), tail);
        };
    }

    /** Adds the payload of the {@code Ok} result {@code r} to {@code out} in its kind (no box). */
    private static void addPayload(Object r, ChunkBuilder out) {
        Custom c = (Custom) r;
        switch (c.kind(0)) {
            case Shapes.KIND_INT -> out.addJ(c.getLong(0));
            case Shapes.KIND_FLOAT -> out.addD(c.getDouble(0));
            case Shapes.KIND_CHAR -> out.addC(c.getChar(0));
            default -> out.addO(c.get(0));
        }
    }

    /** The pair {@code (key, payload)} of the {@code Ok} result {@code r}, its payload copied in its kind. */
    private static Object pairPayload(Object key, Object r) {
        Custom c = (Custom) r;
        return switch (c.kind(0)) {
            case Shapes.KIND_INT -> Shapes.tuple2OJ(key, c.getLong(0));
            case Shapes.KIND_FLOAT -> Shapes.tuple2OD(key, c.getDouble(0));
            case Shapes.KIND_CHAR -> Shapes.tuple(new eco.runtime.SlotRow(2).set(0, key).setC(1, c.getChar(0)));
            default -> Shapes.tuple2(key, c.get(0));
        };
    }

    /** {@code Ok v} with {@code v} slot {@code i} of the decoder node {@code decoder}, copied in its kind. */
    private static Object okArg(Object decoder, int i) {
        return Shapes.customOfSlot(0, (Custom) decoder, i);
    }

    /** {@code makeFailure}: {@code Err (Failure message value)}. */
    static Object failure(String message, Object value) {
        return err(Shapes.custom(ERR_FAILURE, Rt.fromJavaString(message), value));
    }

    /** {@code expecting}: {@code Err (Failure ("Expecting " ++ type) value)}, as {@code _Json_expecting}. */
    private static Object expecting(String type, Object value) {
        return failure("Expecting " + type, value);
    }

    /** {@code wrapField}: {@code Err (Field key inner)} for the {@code Err inner} result {@code inner}. */
    private static Object wrapField(Object key, Object innerResult) {
        return err(Shapes.custom(ERR_FIELD, key, payload(innerResult)));
    }

    /** {@code wrapIndex}: {@code Err (Index index inner)}. */
    private static Object wrapIndex(long index, Object innerResult) {
        return err(Shapes.customJO(ERR_INDEX, index, payload(innerResult)));
    }

    // --- Entry points ---------------------------------------------------------------------------------

    /**
     * {@code Elm_Kernel_Json_run} (JsonExports.cpp:2670-2686): a decoder must be a null-cons constant or a
     * heap object; any other constant gives {@code Err} "Invalid decoder".
     */
    public static Object run(Object decoder, Object value) {
        if (!(decoder instanceof NullCons) && (decoder == null || decoder == Empty.INSTANCE
                || decoder instanceof Boolean)) {
            return failure("Invalid decoder", value);
        }
        return runDecoder(decoder, value);
    }

    /**
     * {@code Elm_Kernel_Json_runOnString} (JsonExports.cpp:2688-2714): text that does not parse gives
     * {@code Err (Failure ("This is not valid JSON! " ++ message) string)}, where {@code message} is the
     * parser's own and {@code string} the text itself.
     */
    public static Object runOnString(Object decoder, Object jsonString) {
        JsonParser.Result p = JsonParser.parse(jsonString);
        if (!p.ok()) {
            return failure("This is not valid JSON! " + p.error(), jsonString);
        }
        return runDecoder(decoder, p.value());
    }

    // --- The interpreter (runDecoder, JsonExports.cpp:2105-2459) --------------------------------------

    /** The decoder's tag: a Custom's, a null-cons constant's, and 0 for any other constant. */
    private static int tagOf(Object decoder) {
        if (decoder instanceof Custom c) {
            return c.tag();
        }
        if (decoder instanceof NullCons n) {
            return n.tag;
        }
        return 0;
    }

    /** Field {@code i} of the decoder node {@code decoder} (a Custom). */
    private static Object arg(Object decoder, int i) {
        return ((Custom) decoder).get(i);
    }

    /** Runs {@code decoderIn} on the Value {@code value} and returns the {@code Result}. */
    public static Object runDecoder(Object decoderIn, Object value) {
        Object decoder = decoderIn;
        while (true) {
            JsonValue.Kind kind = JsonValue.classify(value);
            // A Json.Auto view is taken apart one level by a decoder that reads its structure
            // (runDecoderNode, JsonExports.cpp:1902-2056); a failure still shows the view itself.
            Object shown = value;
            if (kind == JsonValue.Kind.VIEW) {
                JsonValue.Kind wants = viewWants(tagOf(decoder));
                if (wants != null) {
                    Object expanded = JsonValue.expandView(value);
                    if (JsonValue.classify(expanded) == wants) {
                        value = expanded;
                        kind = wants;
                    }
                }
            }
            switch (tagOf(decoder)) {
                case DEC_STRING -> {
                    return kind == JsonValue.Kind.STRING ? ok(value) : expecting("a STRING", value);
                }
                case DEC_BOOL -> {
                    return kind == JsonValue.Kind.BOOL ? ok(value) : expecting("a BOOL", value);
                }
                case DEC_INT -> {
                    // Elm accepts any number for which `Number.isInteger` holds, so an integral float such
                    // as 1.0 or 1e3 decodes too (-0.0 as 0). One outside the i64 range fails, a documented
                    // divergence (JsonExports.cpp:2152-2171).
                    long n;
                    if (kind == JsonValue.Kind.INT) {
                        n = JsonValue.intOf(value);
                    } else if (kind == JsonValue.Kind.FLOAT) {
                        double d = JsonValue.floatOf(value);
                        if (d == 0.0) {
                            n = 0;
                        } else if (JsonValue.floatIsInt(d)) {
                            n = (long) d;
                        } else {
                            return expecting("an INT", value);
                        }
                    } else {
                        return expecting("an INT", value);
                    }
                    return Shapes.customJ(0, n); // Ok n
                }
                case DEC_FLOAT -> {
                    if (kind == JsonValue.Kind.FLOAT) {
                        return Shapes.customD(0, JsonValue.floatOf(value)); // Ok x
                    }
                    if (kind == JsonValue.Kind.INT) {
                        return Shapes.customD(0, (double) JsonValue.intOf(value));
                    }
                    return expecting("a FLOAT", value);
                }
                case DEC_NULL -> {
                    return kind == JsonValue.Kind.NULL ? okArg(decoder, 0) : expecting("null", value);
                }
                case DEC_VALUE -> {
                    return ok(value);
                }
                case DEC_LIST -> {
                    return decodeList(arg(decoder, 0), value, kind);
                }
                case DEC_ARRAY -> {
                    return decodeArray(arg(decoder, 0), value, kind);
                }
                case DEC_FIELD -> {
                    Object name = arg(decoder, 0);
                    if (kind != JsonValue.Kind.OBJECT) {
                        return expecting("an OBJECT with a field named `" + Rt.str(name) + "`", value);
                    }
                    // Keys are compared as Strings (by units, any form); the first match is decoded.
                    Object want = Rt.estr(name);
                    Object[] keys = JsonValue.keys(value);
                    for (int i = 0; i < keys.length; i++) {
                        Object k = keys[i];
                        if (k == name || EStrs.equal(want, Rt.estr(k))) {
                            Object result = runDecoder(arg(decoder, 1), JsonValue.values(value)[i]);
                            return isOk(result) ? result : wrapField(name, result);
                        }
                    }
                    return expecting("an OBJECT with a field named `" + Rt.str(name) + "`", shown);
                }
                case DEC_INDEX -> {
                    if (kind != JsonValue.Kind.ARRAY) {
                        return expecting("an ARRAY", value);
                    }
                    long index = ((Custom) decoder).getLong(0);
                    Object[] elements = JsonValue.elements(value);
                    if (index < 0 || index >= elements.length) {
                        return expecting("a LONGER array. Need index " + index + " but only see "
                                + elements.length + " entries", shown);
                    }
                    Object result = runDecoder(arg(decoder, 1), elements[(int) index]);
                    return isOk(result) ? result : wrapIndex(index, result);
                }
                case DEC_KEYVALUE -> {
                    return decodeKeyValuePairs(arg(decoder, 0), value, kind);
                }
                case DEC_SUCCEED -> {
                    return okArg(decoder, 0);
                }
                case DEC_FAIL -> {
                    return err(Shapes.custom(ERR_FAILURE, arg(decoder, 0), value));
                }
                case DEC_ANDTHEN -> {
                    Object inner = runDecoder(arg(decoder, 1), value);
                    if (!isOk(inner)) {
                        return inner;
                    }
                    // The continuation's decoder runs on the same value: a loop, not a call.
                    // The payload in its own kind to the continuation (G8: no box).
                    decoder = new KSlot().setFrom((Custom) inner, 0).applyTo(arg(decoder, 0));
                }
                case DEC_ONEOF -> {
                    ArrayList<Object> errors = new ArrayList<>();
                    for (ListCursor c = new ListCursor(arg(decoder, 0)); c.more(); c.advance()) {
                        Object result = runDecoder(c.head(), value);
                        if (isOk(result)) {
                            return result;
                        }
                        errors.add(payload(result));
                    }
                    Object list = Empty.INSTANCE;
                    for (int i = errors.size() - 1; i >= 0; i--) {
                        list = Shapes.cons(errors.get(i), list);
                    }
                    return err(Shapes.custom(ERR_ONE_OF, new Object[] {list}));
                }
                case 15, 16, 17, 18, 19, 20, 21, 22 -> {
                    Custom a = (Custom) decoder;
                    int n = tagOf(decoder) - DEC_MAP1 + 1;
                    if (n <= 2) {
                        // map and map2: the payloads in their own kinds through the typed entries (G8),
                        // the result kept in its kind (KSlot.mapBy reads the callback's result kind).
                        Object r0 = runDecoder(a.get(1), value);
                        if (!isOk(r0)) {
                            return r0;
                        }
                        KSlot x = new KSlot().setFrom((Custom) r0, 0);
                        if (n == 1) {
                            return okSlot(x.mapBy(a.get(0)));
                        }
                        Object r1 = runDecoder(a.get(2), value);
                        if (!isOk(r1)) {
                            return r1;
                        }
                        return okSlot(x.map2By(a.get(0), new KSlot().setFrom((Custom) r1, 0)));
                    }
                    Object[] vals = new Object[n];
                    for (int i = 0; i < n; i++) {
                        Object r = runDecoder(a.get(i + 1), value);
                        if (!isOk(r)) {
                            return r;
                        }
                        vals[i] = ApplyArgs.slot((Custom) r, 0); // K3: a 3+-argument callback takes boxed arguments
                    }
                    return ok(Closure.apply(a.get(0), vals));
                }
                case DEC_AUTO -> {
                    // Json.Auto's decoder node { type id } (eco/experimental, JsonExports.cpp:1646-1666).
                    JsonValue.AutoSupport auto = JsonValue.autoSupport();
                    if (auto == null) {
                        return failure("Unknown decoder type", value);
                    }
                    return auto.decodeAuto(((Custom) decoder).getLong(0), value);
                }
                default -> {
                    return failure("Unknown decoder type", value);
                }
            }
        }
    }

    /**
     * The kind a decoder of tag {@code tag} reads the structure of (an OBJECT for {@code field} and
     * {@code keyValuePairs}, an ARRAY for {@code list}, {@code array} and {@code index}), or null for one that
     * passes its input on or reads a scalar.
     */
    private static JsonValue.Kind viewWants(int tag) {
        return switch (tag) {
            case DEC_FIELD, DEC_KEYVALUE -> JsonValue.Kind.OBJECT;
            case DEC_LIST, DEC_ARRAY, DEC_INDEX -> JsonValue.Kind.ARRAY;
            default -> null;
        };
    }

    /**
     * {@code DEC_LIST}: decodes from the last element to the first (each head is prepended), as natively;
     * on a failure the elements are decoded again from the first ({@code firstFailingElement}) to report
     * the first that fails, wrapped in {@code Index}.
     */
    private static Object decodeList(Object elemDecoder, Object value, JsonValue.Kind kind) {
        if (kind != JsonValue.Kind.ARRAY) {
            return expecting("a LIST", value);
        }
        Object[] elements = JsonValue.elements(value);
        if (ChunkBuilder.worth(elements.length)) {
            // A chunk chain filled from the back (JVM phase 6 plan 04 S4, as natively), each payload in its
            // kind (no box); the decode order is unchanged.
            ChunkBuilder out = ChunkBuilder.reversed(elements.length, Empty.INSTANCE);
            for (int i = elements.length - 1; i >= 0; i--) {
                Object r = runDecoder(elemDecoder, elements[i]);
                if (!isOk(r)) {
                    return firstFailingElement(elemDecoder, elements);
                }
                addPayload(r, out);
            }
            return ok(out.finish());
        }
        Object result = Empty.INSTANCE;
        for (int i = elements.length - 1; i >= 0; i--) {
            Object r = runDecoder(elemDecoder, elements[i]);
            if (!isOk(r)) {
                return firstFailingElement(elemDecoder, elements);
            }
            result = consPayload(r, result);
        }
        return ok(result);
    }

    /** {@code firstFailingElement} (JsonExports.cpp:1754-1764). */
    private static Object firstFailingElement(Object elemDecoder, Object[] elements) {
        for (int i = 0; i < elements.length; i++) {
            Object r = runDecoder(elemDecoder, elements[i]);
            if (!isOk(r)) {
                return wrapIndex(i, r);
            }
        }
        // Natively an assertion: decoders are pure, so the same element fails again.
        return expecting("a LIST", JsonValue.arrayForm(elements));
    }

    /** {@code DEC_ARRAY}: decodes first to last, stopping at the first failure; builds an elm/core Array. */
    private static Object decodeArray(Object elemDecoder, Object value, JsonValue.Kind kind) {
        if (kind != JsonValue.Kind.ARRAY) {
            return expecting("an ARRAY", value);
        }
        Object[] elements = JsonValue.elements(value);
        // Each payload is copied in its slot's kind (an Int decoder's Ok holds a raw Int: no box), and the
        // elements' kind decides the class of the leaves and the tail (JsArrays).
        JsArrays.Builder out = new JsArrays.Builder(elements.length);
        for (int i = 0; i < elements.length; i++) {
            Object r = runDecoder(elemDecoder, elements[i]);
            if (!isOk(r)) {
                return wrapIndex(i, r);
            }
            Custom c = (Custom) r;
            switch (c.kind(0)) {
                case Shapes.KIND_INT -> out.addLong(c.getLong(0));
                case Shapes.KIND_FLOAT -> out.addDouble(c.getDouble(0));
                case Shapes.KIND_CHAR -> out.addChar(c.getChar(0));
                default -> out.add(c.get(0));
            }
        }
        return ok(ElmArrays.fromJsArray(out.build()));
    }

    /**
     * {@code DEC_KEYVALUE}: the members as {@code (key, value)} tuples in member order, decoded from the last
     * member to the first; on a failure the values are decoded again from the first
     * ({@code firstFailingField}) to report the first that fails, wrapped in {@code Field}.
     */
    private static Object decodeKeyValuePairs(Object valDecoder, Object value, JsonValue.Kind kind) {
        if (kind != JsonValue.Kind.OBJECT) {
            return expecting("an OBJECT", value);
        }
        Object[] keys = JsonValue.keys(value);
        Object[] values = JsonValue.values(value);
        // The pairs from the last to the first: a chunk chain from ChunkBuilder.MIN members (plan 04 S4),
        // else cells.
        ChunkBuilder out = ChunkBuilder.worth(keys.length) ? ChunkBuilder.reversed(keys.length, Empty.INSTANCE) : null;
        Object result = Empty.INSTANCE;
        for (int i = keys.length - 1; i >= 0; i--) {
            Object r = runDecoder(valDecoder, values[i]);
            if (!isOk(r)) {
                for (int j = 0; j < keys.length; j++) {
                    Object rj = runDecoder(valDecoder, values[j]);
                    if (!isOk(rj)) {
                        return wrapField(keys[j], rj);
                    }
                }
                return expecting("an OBJECT", value);
            }
            Object pair = pairPayload(keys[i], r);
            if (out != null) {
                out.addO(pair);
            } else {
                result = Shapes.cons(pair, result);
            }
        }
        return ok(out != null ? out.finish() : result);
    }
}
