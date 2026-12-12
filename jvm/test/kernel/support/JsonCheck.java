package kernel.support;

import eco.kernel.elm.Json;
import eco.runtime.Closure;
import eco.runtime.Cons;
import eco.runtime.Custom;
import eco.runtime.Empty;
import eco.runtime.Rt;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.util.ArrayList;
import java.util.List;

/**
 * Helpers for the elm/json kernel self-test (JsonTest): elm/json's own {@code errorToString} (Elm code in
 * elm/json 1.1.3's Json/Decode.elm, ported here so a check can compare the full message text the E2E tests
 * pin), the {@code shape} rendering of elm-conformance's JsonDecodeErrorTest, and value builders.
 */
public final class JsonCheck {
    private JsonCheck() {}

    /** {@code Json.Decode.decodeString decoder text}. */
    public static Object decode(Object decoder, String text) {
        return Json.runOnString(decoder, Rt.fromJavaString(text));
    }

    /** {@code Json.Encode.encode indent value} as Java text. */
    public static String encode(long indent, Object value) {
        return Rt.str(Json.encode(indent, value));
    }

    public static boolean isOk(Object result) {
        return ((Custom) result).tag == 0;
    }

    public static Object payload(Object result) {
        return ((Custom) result).fields[0];
    }

    /** An Elm list of the items. */
    public static Object list(Object... xs) {
        Object l = Empty.INSTANCE;
        for (int k = xs.length - 1; k >= 0; k--) {
            l = new Cons(xs[k], l);
        }
        return l;
    }

    /** The items of an Elm list. */
    public static List<Object> items(Object l) {
        List<Object> out = new ArrayList<>();
        for (Object p = l; p instanceof Cons c; p = c.tail) {
            out.add(c.head);
        }
        return out;
    }

    /** {@code Json.Encode.list identity values}. */
    public static Object array(Object... values) {
        Object b = Json.emptyArray(Empty.INSTANCE);
        Object id = Closure.ofFn1(x -> x);
        for (Object v : values) {
            b = Json.addEntry(id, v, b);
        }
        return Json.wrap(b);
    }

    /** {@code Json.Encode.object} of alternating key (Java String) and value. */
    public static Object object(Object... kv) {
        Object b = Json.emptyObject(Empty.INSTANCE);
        for (int i = 0; i < kv.length; i += 2) {
            b = Json.addField(Rt.fromJavaString((String) kv[i]), kv[i + 1], b);
        }
        return Json.wrap(b);
    }

    /** A closure of {@code arity} arguments that gives {@code f} of its arguments. */
    public static Object closureN(int arity, java.util.function.Function<Object[], Object> f) {
        try {
            var entry = MethodHandles.insertArguments(
                    MethodHandles.lookup().findStatic(JsonCheck.class, "applyWith",
                            MethodType.methodType(Object.class, java.util.function.Function.class, Object[].class)),
                    0, f);
            return Closure.create(entry, arity, new Object[0]);
        } catch (ReflectiveOperationException e) {
            throw new IllegalStateException(e);
        }
    }

    static Object applyWith(java.util.function.Function<Object[], Object> f, Object[] slots) {
        return f.apply(slots);
    }

    /** elm-conformance JsonDecodeErrorTest's {@code shape}: the four constructors, each value re-encoded. */
    public static String shape(Object error) {
        Custom e = (Custom) error;
        switch (e.tag) {
            case 0:
                return "Field " + Rt.str(e.fields[0]) + " (" + shape(e.fields[1]) + ")";
            case 1:
                return "Index " + e.fields[0] + " (" + shape(e.fields[1]) + ")";
            case 2: {
                StringBuilder sb = new StringBuilder("OneOf [");
                List<Object> es = items(e.fields[0]);
                for (int i = 0; i < es.size(); i++) {
                    if (i > 0) {
                        sb.append(", ");
                    }
                    sb.append(shape(es.get(i)));
                }
                return sb.append(']').toString();
            }
            default: {
                String msg = Rt.str(e.fields[0]);
                if (msg.startsWith("This is not valid JSON! ")) {
                    return "Failure <parse error> " + encode(0, e.fields[1]);
                }
                return "Failure " + msg + " " + encode(0, e.fields[1]);
            }
        }
    }

    /** elm/json's {@code errorToString}. */
    public static String errorToString(Object error) {
        return help(error, new ArrayList<>());
    }

    private static String help(Object error, List<String> context) {
        Custom e = (Custom) error;
        switch (e.tag) {
            case 0: {
                String f = Rt.str(e.fields[0]);
                boolean simple = !f.isEmpty() && Character.isLetter(f.charAt(0));
                for (int i = 1; i < f.length() && simple; i++) {
                    simple = Character.isLetterOrDigit(f.charAt(i));
                }
                List<String> c = new ArrayList<>();
                c.add(simple ? "." + f : "['" + f + "']");
                c.addAll(context);
                return help(e.fields[1], c);
            }
            case 1: {
                List<String> c = new ArrayList<>();
                c.add("[" + e.fields[0] + "]");
                c.addAll(context);
                return help(e.fields[1], c);
            }
            case 2: {
                List<Object> es = items(e.fields[0]);
                if (es.isEmpty()) {
                    return "Ran into a Json.Decode.oneOf with no possibilities"
                            + (context.isEmpty() ? "!" : " at json" + path(context));
                }
                if (es.size() == 1) {
                    return help(es.get(0), context);
                }
                String starter = context.isEmpty() ? "Json.Decode.oneOf"
                        : "The Json.Decode.oneOf at json" + path(context);
                StringBuilder sb = new StringBuilder(starter + " failed in the following " + es.size() + " ways:");
                for (int i = 0; i < es.size(); i++) {
                    sb.append("\n\n").append("\n\n(").append(i + 1).append(") ")
                            .append(indent(errorToString(es.get(i))));
                }
                return sb.toString();
            }
            default: {
                String intro = context.isEmpty() ? "Problem with the given value:\n\n"
                        : "Problem with the value at json" + path(context) + ":\n\n    ";
                return intro + indent(encode(4, e.fields[1])) + "\n\n" + Rt.str(e.fields[0]);
            }
        }
    }

    private static String path(List<String> context) {
        List<String> r = new ArrayList<>(context);
        java.util.Collections.reverse(r);
        return String.join("", r);
    }

    private static String indent(String s) {
        return s.replace("\n", "\n    ");
    }
}
