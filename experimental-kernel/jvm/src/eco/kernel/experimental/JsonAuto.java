package eco.kernel.experimental;

import eco.kernel.experimental.dynamic.AutoDecode;
import eco.kernel.experimental.dynamic.JsonMapping;
import eco.kernel.elm.json.JsonValue;
import eco.runtime.Custom;
import eco.runtime.Shapes;

/**
 * eco/experimental's {@code Json.Auto} kernel ({@code Eco.Kernel.JsonAuto}): a port of
 * experimental-kernel/src/eco-experimental/JsonAuto/JsonAutoExports.cpp. The mapping and the JSON views
 * live in {@link JsonMapping}, the decoder in {@link AutoDecode}.
 *
 * <p>elm/json's kernel (eco.kernel.elm.json) knows a view (0xFFF5) and the Json.Auto decoder node (tag 23,
 * {@code json::kDecAuto}) only by their tags; this class installs the code that reads them
 * ({@link JsonValue#setAutoSupport}) when it is first used, which is before any view or Json.Auto decoder can
 * exist, since only its two kernels make them.
 */
public final class JsonAuto {
    private JsonAuto() {}

    /** The decoder tag of a Json.Auto decoder node ({@code json::kDecAuto}, JsonValue.hpp:51-54). */
    public static final int DEC_AUTO = 23;

    /** The support elm/json's interpreter, writer and {@code ==} call for views and the auto decoder. */
    private static final JsonValue.AutoSupport SUPPORT = new JsonValue.AutoSupport() {
        @Override
        public Object expandView(Object view) {
            return JsonMapping.expandView(view);
        }

        @Override
        public void writeView(Object view, int indent, int depth0, StringBuilder out) {
            JsonMapping.writeView(view, indent, depth0, out);
        }

        @Override
        public boolean equal(Object a, Object b) {
            return JsonMapping.equal(a, b);
        }

        @Override
        public Object decodeAuto(long typeId, Object value) {
            return AutoDecode.decodeAuto((int) typeId, value);
        }
    };

    static {
        JsonValue.setAutoSupport(SUPPORT);
    }

    /** Installs the support (idempotent); for tests that build views without the kernels. */
    public static void install() {
        JsonValue.setAutoSupport(SUPPORT);
    }

    /**
     * {@code Eco_Kernel_JsonAuto_fromDynamic}: the Value of the Dynamic {@code d}'s value at its type, a view
     * for an array or object, else the plain form ({@code json::fromTyped}).
     */
    public static Object fromDynamic(Object d) {
        return JsonMapping.fromTyped(Dynamic.slotOf(d));
    }

    /** {@code Eco_Kernel_JsonAuto_decoder}: the decoder node {@code { type id }} that elm/json runs. */
    public static Object decoder(long id) {
        return Shapes.customJ(DEC_AUTO, id);
    }
}
