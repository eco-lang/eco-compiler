package eco.kernel.elm.html;

/**
 * The layout of a VirtualDom value on the JVM, a port of elm-kernel-cpp/src/virtual-dom/VirtualDomLayout.hpp
 * (invariant VDOM_001).
 *
 * <p>A node ({@code Html msg}, {@code Svg msg}) or a fact ({@code Html.Attribute msg}) is an ordinary
 * {@link eco.runtime.Custom} whose tag is the zero-based index of its constructor in eco/system's
 * transparent types {@code Html.Dom.Node} and {@code Html.Dom.Fact} (system-kernel-cpp/src/Html/Dom.elm), and
 * whose fields follow that constructor's arguments in order, all boxed (D4). Elm code compiled from
 * {@code Html.Dom} therefore reads the very objects the kernel builds, and {@code Dom.fromNode} is the
 * identity. The constants change together with Dom.elm; eco-system's DomLayoutTest checks them.
 */
public final class Layout {
    private Layout() {}

    /** {@code Text String} (VirtualDomLayout.hpp:27). */
    public static final int NODE_TEXT = 0;
    /** {@code Element (Maybe String) String (List Fact) (List Node)} (VirtualDomLayout.hpp:28). */
    public static final int NODE_ELEMENT = 1;
    /** {@code KeyedElement}, whose children are {@code (key, Node)} tuples (VirtualDomLayout.hpp:29). */
    public static final int NODE_KEYED_ELEMENT = 2;
    /** {@code Mapped Tagger Node}, a node under {@code Html.map} (VirtualDomLayout.hpp:30). */
    public static final int NODE_MAPPED = 3;

    /** {@code Attribute key value} (VirtualDomLayout.hpp:34). */
    public static final int FACT_ATTRIBUTE = 0;
    /** {@code AttributeNS namespace key value} (VirtualDomLayout.hpp:35). */
    public static final int FACT_ATTRIBUTE_NS = 1;
    /** {@code Property key value}, the value a {@code Json.Value} (VirtualDomLayout.hpp:36). */
    public static final int FACT_PROPERTY = 2;
    /** {@code Style key value} (VirtualDomLayout.hpp:37). */
    public static final int FACT_STYLE = 3;
    /** {@code Event name Handler taggers}, taggers outermost first (VirtualDomLayout.hpp:38). */
    public static final int FACT_EVENT = 4;

    // Field indices (VirtualDomLayout.hpp:40-50).
    /** {@code Element}/{@code KeyedElement}: the namespace ({@code Maybe String}). */
    public static final int EL_NS = 0;
    /** {@code Element}/{@code KeyedElement}: the tag name. */
    public static final int EL_TAG = 1;
    /** {@code Element}/{@code KeyedElement}: the fact list. */
    public static final int EL_FACTS = 2;
    /** {@code Element}/{@code KeyedElement}: the child list. */
    public static final int EL_KIDS = 3;
    /** {@code Mapped}: the tagger function. */
    public static final int MAPPED_TAGGER = 0;
    /** {@code Mapped}: the wrapped node. */
    public static final int MAPPED_NODE = 1;
    /** {@code Text}: the string. */
    public static final int TEXT_STRING = 0;
    /** {@code Attribute}, {@code Property}, {@code Style}: the key. */
    public static final int FACT_KEY = 0;
    /** {@code Attribute}, {@code Property}, {@code Style}: the value. */
    public static final int FACT_VALUE = 1;
    /** {@code AttributeNS}: the namespace. */
    public static final int NS_NAMESPACE = 0;
    /** {@code AttributeNS}: the key. */
    public static final int NS_KEY = 1;
    /** {@code AttributeNS}: the value. */
    public static final int NS_VALUE = 2;
    /** {@code Event}: the event name. */
    public static final int EV_NAME = 0;
    /** {@code Event}: the handler. */
    public static final int EV_HANDLER = 1;
    /** {@code Event}: the tagger list. */
    public static final int EV_TAGGERS = 2;
}
