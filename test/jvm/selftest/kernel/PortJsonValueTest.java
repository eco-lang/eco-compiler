package kernel;

import eco.runtime.platform.Flags;
import eco.runtime.platform.PortJson;
import eco.runtime.TypeTable;
import kernel.support.KT;

/**
 * Json.Value port payloads and flags in a JVM where no Json kernel has run (its own JVM, as every
 * self-test): PortJson must initialise eco.kernel.elm.Json itself to get the bridge it installs, for
 * a decoded payload, an encoded one, and Json.Value flags given and not given (none is JSON null).
 * Type 0 is a Custom with type_meta builtin 5 (Json.Encode.Value); type 1 is String.
 */
public final class PortJsonValueTest {
    private PortJsonValueTest() {}

    public static void main(String[] args) throws Exception {
        KT t = KT.start("PortJsonValueTest");
        TypeTable.install(TypeTable.parse("ecotypetable 1\ntypes 2\n0 4 0 0\n1 0 4\ntype_meta 2\n-1 5 0\n-1 0 0\n"));
        t.ok("type 0 is Json.Value", PortJson.isJsonValue(0) && !PortJson.isJsonValue(1));
        Object v = PortJson.fromJson("{\"a\":[1,2.5],\"b\":null,\"c\":\"x\"}", 0, "inp");
        t.eq("incoming Value payload round trips", "{\"a\":[1,2.5],\"b\":null,\"c\":\"x\"}", PortJson.toJson(v, 0));
        Flags.registerType(0);
        t.eq("Value flags given", "{\"a\":[1,2.5]}", PortJson.toJson(Flags.make("{\"a\":[1,2.5]}"), 0));
        t.eq("Value flags not given are null", "null", PortJson.toJson(Flags.make(null), 0));
        t.eq("Value flags may be any JSON", "[true,3]", PortJson.toJson(Flags.make("[true, 3]"), 0));
        t.done();
    }
}
