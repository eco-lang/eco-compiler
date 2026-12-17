package eco.kernel.explorations.test;

import eco.kernel.elm.Json;
import eco.kernel.elm.html.Layout;
import eco.kernel.elm.json.JsonValue;
import eco.runtime.Closure;
import eco.runtime.Custom;
import eco.runtime.Empty;
import eco.runtime.ListCursor;
import eco.runtime.Record;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import eco.runtime.SlotRow;
import eco.runtime.Tuple2;
import java.util.ArrayList;
import java.util.List;

/**
 * elm-explorations/test's {@code Elm.Kernel.HtmlAsJson}, the kernel behind {@code Test.Html.Internal.Inert}:
 * the port of elm-explorations-kernel/src/test/HtmlAsJsonExports.cpp, whose header describes the shape
 * (plans/eco-0.3.0-elm-explorations-05-test-kernels.md, Design 2 and 4). {@code toJson} turns an
 * {@code Html msg} (a {@link Custom} in the layout of {@link Layout}) into a Json.Value object tree in the
 * shape of elm/virtual-dom's JavaScript objects, which {@code Test.Html}'s decoders read:
 *
 * <pre>
 *   text      {"$":0, "a":text}
 *   element   {"$":1, "c":tag, "d":facts, "e":[kid...], "f":namespace (only under nodeNS), "b":count}
 *   keyed     {"$":2, ... as element, each kid {"$":"#2", "a":key, "b":node}}
 *   Html.map  {"$":4, "j":tagger, "k":node, "b":1 + node's count}
 * </pre>
 *
 * <p>The facts are organised as {@code _VirtualDom_organizeFacts} does it: events under "a0", styles
 * under "a1", attributes under "a3", namespaced attributes under "a4" ({@code {"f":ns,"o":value}}), each
 * property at the top level; a later key replaces an earlier one in its place, and {@code class} attributes
 * and {@code className} properties join with a space. Handlers and taggers go in as themselves
 * ({@code Json.Decode.value} hands back a member that is no JSON unchanged), so {@link #eventHandler} is the
 * identity and {@link #taggerFunction} applies the tagger. An event's {@code Html.Attributes.map} taggers
 * are composed into its handler as {@code _VirtualDom_mapHandler} does. Objects are built as
 * {@code Json.Encode.object} builds them, so the members are in JavaScript's order.
 *
 * <p>The behaviour is that of HtmlAsJson.js (BSD-3-Clause, elm-explorations) and of elm/virtual-dom's
 * {@code _VirtualDom_organizeFacts} and {@code _VirtualDom_mapHandler} (BSD-3-Clause); the code is new.
 */
public final class HtmlAsJson {
    private HtmlAsJson() {}

    /** The constructors of elm/virtual-dom's {@code Handler msg}: Normal, MayStopPropagation, MayPreventDefault, Custom. */
    private static final int HANDLER_NORMAL = 0;
    private static final int HANDLER_CUSTOM = 3;

    private static final String[] GROUP_KEY = {"a0", "a1", "a3", "a4"};
    private static final int G_EVENTS = 0;
    private static final int G_STYLES = 1;
    private static final int G_ATTRS = 2;
    private static final int G_NS_ATTRS = 3;

    // ---- Exports

    /** {@code Elm_Kernel_HtmlAsJson_toJson}: the Json.Value of the node {@code html}. */
    public static Object toJson(Object html) {
        return node(html).json;
    }

    /** {@code Elm_Kernel_HtmlAsJson_attributeToJson}: {@code {"$":tag, "n":key, "o":value}} of the fact. */
    public static Object attributeToJson(Object attribute) {
        Custom f = custom(attribute, "fact");
        return switch (f.tag()) {
            case Layout.FACT_ATTRIBUTE -> attr("a3", f.get(Layout.FACT_KEY), f.get(Layout.FACT_VALUE));
            case Layout.FACT_STYLE -> attr("a1", f.get(Layout.FACT_KEY), f.get(Layout.FACT_VALUE));
            // The dev-mode wrapper the decoder reads with `at ["o","a"]`.
            case Layout.FACT_PROPERTY -> attr("a2", f.get(Layout.FACT_KEY), object("$", JsonValue.makeInt(0), "a",
                    f.get(Layout.FACT_VALUE)));
            case Layout.FACT_ATTRIBUTE_NS -> attr("a4", f.get(Layout.NS_KEY), nsValue(f));
            case Layout.FACT_EVENT -> attr("a0", f.get(Layout.EV_NAME), handlerOf(f));
            default -> throw corrupt("fact constructor", f.tag());
        };
    }

    /** {@code Elm_Kernel_HtmlAsJson_eventHandler}: the identity (the handler is stored as itself). */
    public static Object eventHandler(Object event) {
        return event;
    }

    /**
     * {@code Elm_Kernel_HtmlAsJson_taggerFunction tagger value}: the tagger applied to {@code value}. Two
     * parameters: {@code taggerFunction tagger = Elm.Kernel.HtmlAsJson.taggerFunction tagger} is no alias, so
     * the arity is that of the reference's type {@code Tagger -> (a -> msg)} (MONO_037).
     */
    public static Object taggerFunction(Object tagger, Object value) {
        return ((Closure) tagger).call1(value);
    }

    // ---- Nodes

    /** A node's Json.Value and its descendants count as JavaScript's parent reads it ({@code kid.b || 0}). */
    private record Node(Object json, long count) {}

    private static Node node(Object v) {
        Custom n = custom(v, "node");
        switch (n.tag()) {
            case Layout.NODE_TEXT:
                return new Node(object("$", JsonValue.makeInt(0), "a", n.get(Layout.TEXT_STRING)), 0);
            case Layout.NODE_MAPPED: {
                Node inner = node(n.get(Layout.MAPPED_NODE));
                long count = 1 + inner.count;
                return new Node(object("$", JsonValue.makeInt(4), "j", n.get(Layout.MAPPED_TAGGER), "k", inner.json,
                        "b", JsonValue.makeInt(count)), count);
            }
            case Layout.NODE_ELEMENT:
            case Layout.NODE_KEYED_ELEMENT: {
                boolean keyed = n.tag() == Layout.NODE_KEYED_ELEMENT;
                List<Object> kids = list(n.get(Layout.EL_KIDS));
                Object[] out = new Object[kids.size()];
                long count = kids.size();
                for (int i = 0; i < out.length; i++) {
                    if (!keyed) {
                        Node k = node(kids.get(i));
                        count += k.count;
                        out[i] = k.json;
                    } else {
                        Tuple2 t = (Tuple2) kids.get(i);
                        Node k = node(t.get(1));
                        count += k.count;
                        out[i] = object("$", Rt.fromJavaString("#2"), "a", t.get(0), "b", k.json);
                    }
                }
                List<Object> kv = new ArrayList<>();
                add(kv, "$", JsonValue.makeInt(keyed ? 2 : 1));
                add(kv, "c", n.get(Layout.EL_TAG));
                add(kv, "d", facts(n.get(Layout.EL_FACTS)));
                add(kv, "e", JsonValue.arrayForm(out));
                // `Just ns`: the namespace under "f" (JavaScript's field is undefined otherwise).
                Object ns = n.get(Layout.EL_NS);
                if (ns instanceof Custom just) {
                    add(kv, "f", just.get(0));
                }
                add(kv, "b", JsonValue.makeInt(count));
                return new Node(object(kv), count);
            }
            default:
                throw corrupt("node constructor", n.tag());
        }
    }

    // ---- Facts: _VirtualDom_organizeFacts

    /** One member of an object being organised. */
    private static final class Member {
        final String key;
        final Object keyValue;
        Object value;

        Member(String key, Object keyValue, Object value) {
            this.key = key;
            this.keyValue = keyValue;
            this.value = value;
        }
    }

    /** A top-level member: a property, or the place of a group (made when its first fact is met). */
    private record Top(int group, Member property) {}

    private static Object facts(Object factList) {
        List<Top> top = new ArrayList<>();
        List<List<Member>> groups = List.of(new ArrayList<>(), new ArrayList<>(), new ArrayList<>(), new ArrayList<>());
        for (Object fv : list(factList)) {
            Custom f = custom(fv, "fact");
            switch (f.tag()) {
                case Layout.FACT_PROPERTY: {
                    Object k = f.get(Layout.FACT_KEY);
                    String key = Rt.str(k);
                    Member found = null;
                    for (Top t : top) {
                        if (t.property != null && t.property.key.equals(key)) {
                            found = t.property;
                        }
                    }
                    if (found == null) {
                        top.add(new Top(-1, new Member(key, k, f.get(Layout.FACT_VALUE))));
                    } else {
                        set(found, f.get(Layout.FACT_VALUE), key.equals("className"));
                    }
                    break;
                }
                case Layout.FACT_ATTRIBUTE:
                case Layout.FACT_STYLE: {
                    int g = f.tag() == Layout.FACT_STYLE ? G_STYLES : G_ATTRS;
                    Object k = f.get(Layout.FACT_KEY);
                    String key = Rt.str(k);
                    useGroup(top, g);
                    setMember(groups.get(g), key, k, f.get(Layout.FACT_VALUE), g == G_ATTRS && key.equals("class"));
                    break;
                }
                case Layout.FACT_ATTRIBUTE_NS: {
                    Object k = f.get(Layout.NS_KEY);
                    useGroup(top, G_NS_ATTRS);
                    setMember(groups.get(G_NS_ATTRS), Rt.str(k), k, nsValue(f), false);
                    break;
                }
                case Layout.FACT_EVENT: {
                    Object k = f.get(Layout.EV_NAME);
                    useGroup(top, G_EVENTS);
                    setMember(groups.get(G_EVENTS), Rt.str(k), k, handlerOf(f), false);
                    break;
                }
                default:
                    throw corrupt("fact constructor", f.tag());
            }
        }
        List<Object> kv = new ArrayList<>();
        for (Top t : top) {
            if (t.property != null) {
                kv.add(t.property.keyValue);
                kv.add(t.property.value);
                continue;
            }
            List<Object> members = new ArrayList<>();
            for (Member m : groups.get(t.group)) {
                members.add(m.keyValue);
                members.add(m.value);
            }
            add(kv, GROUP_KEY[t.group], object(members));
        }
        return object(kv);
    }

    private static void useGroup(List<Top> top, int g) {
        for (Top t : top) {
            if (t.property == null && t.group == g) {
                return;
            }
        }
        top.add(new Top(g, null));
    }

    /** Sets {@code key} in {@code ms}: replaces an existing member's value in its place, or appends one. */
    private static void setMember(List<Member> ms, String key, Object keyValue, Object value, boolean joinClass) {
        for (Member m : ms) {
            if (m.key.equals(key)) {
                set(m, value, joinClass);
                return;
            }
        }
        ms.add(new Member(key, keyValue, value));
    }

    /**
     * Gives {@code m} the value {@code value}; {@code joinClass} joins a String to an earlier non-empty String
     * with a space, as {@code _VirtualDom_addClass} does.
     */
    private static void set(Member m, Object value, boolean joinClass) {
        if (joinClass && Rt.isStr(m.value) && Rt.isStr(value)) {
            String old = Rt.str(m.value);
            if (!old.isEmpty()) {
                m.value = Rt.fromJavaString(old + " " + Rt.str(value));
                return;
            }
        }
        m.value = value;
    }

    /** {@code {"f": namespace, "o": value}} of an {@code AttributeNS} fact. */
    private static Object nsValue(Custom f) {
        return object("f", f.get(Layout.NS_NAMESPACE), "o", f.get(Layout.NS_VALUE));
    }

    // ---- Event handlers: _VirtualDom_mapHandler

    /** The handler of the event fact {@code f} with its taggers composed in, the last tagger applied first. */
    private static Object handlerOf(Custom f) {
        List<Object> taggers = list(f.get(Layout.EV_TAGGERS));
        Object h = f.get(Layout.EV_HANDLER);
        for (int i = taggers.size() - 1; i >= 0; i--) {
            h = mapHandler((Closure) taggers.get(i), h);
        }
        return h;
    }

    /**
     * The handler {@code h} mapped by {@code f}: the same constructor around {@code Json.map f decoder} for
     * {@code Normal}, and around the decoder mapped by the message of its {@code (msg, Bool)} pair or of its
     * {@code { message, preventDefault, stopPropagation }} record for the others.
     */
    private static Object mapHandler(Closure f, Object h) {
        Custom hc = custom(h, "handler");
        int ctor = hc.tag();
        if (ctor < HANDLER_NORMAL || ctor > HANDLER_CUSTOM || hc.arity() != 1) {
            throw corrupt("handler constructor", ctor);
        }
        Closure mapper;
        if (ctor == HANDLER_NORMAL) {
            mapper = f;
        } else if (ctor == HANDLER_CUSTOM) {
            mapper = new Closure.Of1() {
                @Override
                public Object call1(Object a) {
                    Record r = (Record) a;
                    // Fields in layout order, by name: message, preventDefault, stopPropagation.
                    SlotRow row = new SlotRow(3);
                    row.set(0, f.call1(r.get(0)));
                    row.set(1, r.get(1));
                    row.set(2, r.get(2));
                    return Shapes.record(row);
                }
            };
        } else {
            mapper = new Closure.Of1() {
                @Override
                public Object call1(Object a) {
                    Tuple2 t = (Tuple2) a;
                    SlotRow row = new SlotRow(2);
                    row.set(0, f.call1(t.get(0)));
                    row.set(1, t.get(1));
                    return Shapes.tuple(row);
                }
            };
        }
        return Shapes.customO(ctor, Json.map1(mapper, hc.get(0)));
    }

    // ---- Helpers

    private static Object attr(String tag, Object key, Object value) {
        return object("$", Rt.fromJavaString(tag), "n", key, "o", value);
    }

    /** The object of alternating keys (a Java String or an Elm String) and values, as Json.Encode.object builds it. */
    private static Object object(Object... kv) {
        return object(List.of(kv));
    }

    private static Object object(List<Object> kv) {
        Object b = Json.emptyObject(Empty.INSTANCE);
        for (int i = 0; i < kv.size(); i += 2) {
            Object k = kv.get(i);
            b = Json.addField(k instanceof String s ? Rt.fromJavaString(s) : k, kv.get(i + 1), b);
        }
        return Json.wrap(b);
    }

    private static void add(List<Object> kv, String key, Object value) {
        kv.add(key);
        kv.add(value);
    }

    /** The elements of an Elm list, read through {@link ListCursor} (a chunk run by index). */
    private static List<Object> list(Object l) {
        List<Object> out = new ArrayList<>();
        for (ListCursor c = new ListCursor(l); c.more(); c.advance()) {
            out.add(c.head());
        }
        return out;
    }

    private static Custom custom(Object v, String what) {
        if (v instanceof Custom c) {
            return c;
        }
        throw corrupt(what + " of class " + (v == null ? "null" : v.getClass().getName()), -1);
    }

    private static Error corrupt(String what, int v) {
        return new AssertionError("Elm.Kernel.HtmlAsJson: " + what + " " + v + " is not a virtual-dom value");
    }
}
