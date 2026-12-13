package eco.kernel.elm;

import eco.kernel.elm.json.Decoders;
import eco.kernel.elm.json.JsonBuild;
import eco.kernel.elm.json.JsonValue;
import eco.kernel.elm.json.JsonWriter;
import eco.runtime.Closure;
import eco.runtime.Custom;
import eco.runtime.ElmChar;
import eco.runtime.Empty;
import eco.runtime.Shapes;
import eco.runtime.StrCheck;

/**
 * The elm/json kernel ({@code Elm_Kernel_Json_*}), a port of elm-kernel-cpp/src/json/JsonExports.cpp:2461-2852.
 * Descriptors follow the MLIR declarations the compiler emits (JVM_KERN_001): {@code !eco.value} is
 * {@code Object}, {@code i64} {@code long}, {@code f64} {@code double}, {@code i32} (a Char) {@code int}.
 * The {@code _Int}/{@code _Float}/{@code _Char} variants are the ones the compiler selects by the payload's
 * type (compiler/src/Compiler/GenerateMlir/KernelAbi.elm:274-300, 414); on the JVM they box their payload
 * and share the generic path.
 *
 * <p>The Value forms are described in {@link JsonValue}, the decoder forms and their interpreter in
 * {@link Decoders}, the parser in {@code JsonParser} and the writer in {@link JsonWriter}.
 */
public final class Json {
    private Json() {}

    static {
        // Json.Value port payloads cross the platform's port codec through this kernel (PortBridge).
        eco.kernel.platform.PortJson.setJsonBridge(eco.kernel.elm.json.PortBridge.INSTANCE);
    }

    // --- Primitive decoders (JsonExports.cpp:2467-2523) -------------------------------------------------

    public static Object decodeString() {
        return Decoders.decoder0(Decoders.DEC_STRING);
    }

    public static Object decodeBool() {
        return Decoders.decoder0(Decoders.DEC_BOOL);
    }

    public static Object decodeInt() {
        return Decoders.decoder0(Decoders.DEC_INT);
    }

    public static Object decodeFloat() {
        return Decoders.decoder0(Decoders.DEC_FLOAT);
    }

    public static Object decodeValue() {
        return Decoders.decoder0(Decoders.DEC_VALUE);
    }

    /** {@code null fallback}. */
    public static Object decodeNull(Object fallback) {
        return Decoders.decoder(Decoders.DEC_NULL, fallback);
    }

    public static Object decodeNull_Int(long fallback) {
        return Shapes.customJ(Decoders.DEC_NULL, fallback);
    }

    public static Object decodeNull_Float(double fallback) {
        return Shapes.customD(Decoders.DEC_NULL, fallback);
    }

    public static Object decodeNull_Char(int fallback) {
        return Shapes.customC(Decoders.DEC_NULL, fallback);
    }

    public static Object decodeList(Object decoder) {
        return Decoders.decoder(Decoders.DEC_LIST, decoder);
    }

    public static Object decodeArray(Object decoder) {
        return Decoders.decoder(Decoders.DEC_ARRAY, decoder);
    }

    public static Object decodeField(Object fieldName, Object decoder) {
        return Decoders.decoder(Decoders.DEC_FIELD, fieldName, decoder);
    }

    public static Object decodeIndex(long index, Object decoder) {
        return Shapes.customJO(Decoders.DEC_INDEX, index, decoder);
    }

    public static Object decodeKeyValuePairs(Object decoder) {
        return Decoders.decoder(Decoders.DEC_KEYVALUE, decoder);
    }

    // --- Combinators (JsonExports.cpp:2529-2555) --------------------------------------------------------

    public static Object succeed(Object value) {
        return Decoders.decoder(Decoders.DEC_SUCCEED, value);
    }

    public static Object succeed_Int(long value) {
        return Shapes.customJ(Decoders.DEC_SUCCEED, value);
    }

    public static Object succeed_Float(double value) {
        return Shapes.customD(Decoders.DEC_SUCCEED, value);
    }

    public static Object succeed_Char(int value) {
        return Shapes.customC(Decoders.DEC_SUCCEED, value);
    }

    public static Object fail(Object message) {
        return Decoders.decoder(Decoders.DEC_FAIL, message);
    }

    public static Object andThen(Object callback, Object decoder) {
        return Decoders.decoder(Decoders.DEC_ANDTHEN, callback, decoder);
    }

    public static Object oneOf(Object decoders) {
        return Decoders.decoder(Decoders.DEC_ONEOF, decoders);
    }

    // --- mapN (JsonExports.cpp:2561-2627): the callback, then the decoders -----------------------------

    public static Object map1(Object f, Object d1) {
        return Decoders.decoder(Decoders.DEC_MAP1, f, d1);
    }

    public static Object map2(Object f, Object d1, Object d2) {
        return Decoders.decoder(Decoders.DEC_MAP1 + 1, f, d1, d2);
    }

    public static Object map3(Object f, Object d1, Object d2, Object d3) {
        return Decoders.decoder(Decoders.DEC_MAP1 + 2, f, d1, d2, d3);
    }

    public static Object map4(Object f, Object d1, Object d2, Object d3, Object d4) {
        return Decoders.decoder(Decoders.DEC_MAP1 + 3, f, d1, d2, d3, d4);
    }

    public static Object map5(Object f, Object d1, Object d2, Object d3, Object d4, Object d5) {
        return Decoders.decoder(Decoders.DEC_MAP1 + 4, f, d1, d2, d3, d4, d5);
    }

    public static Object map6(Object f, Object d1, Object d2, Object d3, Object d4, Object d5, Object d6) {
        return Decoders.decoder(Decoders.DEC_MAP1 + 5, f, d1, d2, d3, d4, d5, d6);
    }

    public static Object map7(Object f, Object d1, Object d2, Object d3, Object d4, Object d5, Object d6,
            Object d7) {
        return Decoders.decoder(Decoders.DEC_MAP1 + 6, f, d1, d2, d3, d4, d5, d6, d7);
    }

    public static Object map8(Object f, Object d1, Object d2, Object d3, Object d4, Object d5, Object d6,
            Object d7, Object d8) {
        return Decoders.decoder(Decoders.DEC_MAP8, f, d1, d2, d3, d4, d5, d6, d7, d8);
    }

    // --- Running (JsonExports.cpp:2670-2714) ------------------------------------------------------------

    /** {@code Json.Decode.decodeValue}. */
    public static Object run(Object decoder, Object value) {
        return Decoders.run(decoder, value);
    }

    /** {@code Json.Decode.decodeString}. */
    public static Object runOnString(Object decoder, Object jsonString) {
        return Decoders.runOnString(decoder, jsonString);
    }

    // --- Json.Encode (JsonExports.cpp:2722-2850) ------------------------------------------------------

    /** {@code Json.Encode.encode}: {@code JSON.stringify(value, null, indent)}, indent clamped to 0..10. */
    public static Object encode(long indent, Object value) {
        return JsonWriter.writeValue(value, indent);

    }

    /**
     * {@code Json.wrap} (JsonExports.cpp:2736-2766): a String (Empty included), Bool or other constant is
     * already a Value and returns as it is; a boxed Int becomes an Int Value and a boxed Float a Float Value
     * (NaN null); a boxed Char a one-character String. A Json.Encode builder ({@code list}, {@code array},
     * {@code set}, {@code object} and {@code dict} all end in {@code wrap}) is finished into an array or
     * object. Anything else, a Value or a user value, returns unchanged.
     */
    public static Object wrap(Object value) {
        return switch (value) {
            case Long l -> JsonValue.makeInt(l);
            case Double d -> JsonValue.makeFloat(d);
            case ElmChar c -> Str.fromChar(c.code);
            case Custom c when c.tag() == JsonValue.K_ENC_ARRAY_CELL || c.tag() == JsonValue.K_ENC_ARRAY_END ->
                JsonBuild.finishArray(c);
            case Custom c when c.tag() == JsonValue.K_ENC_OBJECT_CELL || c.tag() == JsonValue.K_ENC_OBJECT_END ->
                JsonBuild.finishObject(c);
            case null, default -> StrCheck.v(value);

        };
    }

    public static Object wrap_Int(long value) {
        return JsonValue.makeInt(value);
    }

    public static Object wrap_Float(double value) {
        return JsonValue.makeFloat(value);
    }

    /** The one-character String of the Char, as JavaScript gives. */
    public static Object wrap_Char(int value) {
        return Str.fromChar(value);
    }

    /** JSON null. */
    public static Object encodeNull() {
        return JsonValue.NULL;
    }

    /** The end of an array builder (called with {@code ()}), a one-field Custom as natively. */
    public static Object emptyArray(Object unit) {
        return Shapes.custom(JsonValue.K_ENC_ARRAY_END, Empty.INSTANCE);
    }

    /** The end of an object builder (called with {@code ()}). */
    public static Object emptyObject(Object unit) {
        return Shapes.custom(JsonValue.K_ENC_OBJECT_END, Empty.INSTANCE);
    }

    /** A new array cell {@code { func entry, array }}, newest first; {@code array} is not changed. */
    public static Object addEntry(Object func, Object entry, Object array) {
        return Shapes.custom(JsonValue.K_ENC_ARRAY_CELL, ((Closure) func).call1(entry), array);
    }

    /** {@link #addEntry} of an Int entry: the encoder gets it raw ({@code call_J_O}). */
    public static Object addEntry_Int(Object func, long entry, Object array) {
        return Shapes.custom(JsonValue.K_ENC_ARRAY_CELL, ((Closure) func).call_J_O(entry), array);
    }

    /** {@link #addEntry} of a Float entry ({@code call_D_O}). */
    public static Object addEntry_Float(Object func, double entry, Object array) {
        return Shapes.custom(JsonValue.K_ENC_ARRAY_CELL, ((Closure) func).call_D_O(entry), array);
    }

    /** {@link #addEntry} of a Char entry ({@code call_C_O}). */
    public static Object addEntry_Char(Object func, int entry, Object array) {
        return Shapes.custom(JsonValue.K_ENC_ARRAY_CELL, ((Closure) func).call_C_O(entry), array);
    }

    /** A new object cell {@code { key, value, object }}, newest first; {@code object} is not changed. */
    public static Object addField(Object key, Object value, Object object) {
        return Shapes.custom(JsonValue.K_ENC_OBJECT_CELL, key, value, object);
    }
}
