package eco.kernel.elm;

import eco.kernel.elm.html.JsonRead;
import eco.kernel.elm.html.Layout;
import eco.kernel.elm.html.Xss;
import eco.runtime.Closure;
import eco.runtime.Cons;
import eco.runtime.Custom;
import eco.runtime.EStrs;
import eco.runtime.Empty;
import eco.runtime.Rt;
import eco.runtime.Shapes;

/**
 * elm/virtual-dom's kernel, a port of elm-kernel-cpp/src/virtual-dom/VirtualDomExports.cpp.
 *
 * <p>Every VirtualDom value is an ordinary {@link Custom} in the layout of eco/system's transparent
 * {@code Html.Dom.Node} and {@code Html.Dom.Fact} ({@link Layout}, VDOM_001), so Elm code compiled from
 * {@code Html.Dom} reads these objects directly. A node or fact is never written after it is built; a function
 * that "changes" one, such as {@link #mapAttribute}, builds a new object.
 *
 * <p>Two operations differ from the browser runtime, as natively. {@link #lazyThunk} applies its thunk at once
 * and returns its node: nothing is deferred or memoised (code generation passes a saturated
 * {@code lazyN f a1 .. an} as {@code lazyThunk (lazyApplyN f a1 .. an)}). {@link #map} and {@link #mapAttribute}
 * keep the tagger in the value instead of composing a closure: {@code map} builds a {@code Mapped} node, and
 * {@code mapAttribute} conses the tagger onto an event's tagger list, outermost first. The XSS filters return
 * what elm/virtual-dom 1.0.5's production build returns (VDOM_003); when nothing matches, a filter returns its
 * argument unchanged.
 *
 * <p>The program entry discards a static {@code main : Html msg}; nothing renders it. eco/system's
 * {@code Html.Dom.htmlToString} and {@code Http.Server.respondHtml} serialise nodes with
 * {@link eco.kernel.elm.html.HtmlWriter}.
 */
public final class VirtualDom {
    private VirtualDom() {}

    // --- Nodes (VirtualDomExports.cpp:95-125) ----------------------------------------------------------

    /** {@code Elm_Kernel_VirtualDom_text} (VirtualDomExports.cpp:99-101): {@code Text str}. */
    public static Object text(Object str) {
        return Shapes.custom(Layout.NODE_TEXT, new Object[] {str});
    }

    /** {@code Elm_Kernel_VirtualDom_node} (:103-105): {@code Element Nothing tag facts kids}. */
    public static Object node(Object tag, Object factList, Object kidList) {
        return Shapes.custom(Layout.NODE_ELEMENT, Empty.INSTANCE, tag, factList, kidList);
    }

    /** {@code Elm_Kernel_VirtualDom_nodeNS} (:107-109): {@code Element (Just ns) tag facts kids}. */
    public static Object nodeNS(Object ns, Object tag, Object factList, Object kidList) {
        return Shapes.custom(Layout.NODE_ELEMENT, just(ns), tag, factList, kidList);
    }

    /** {@code Elm_Kernel_VirtualDom_keyedNode} (:111-114): {@code KeyedElement Nothing tag facts keyedKids}. */
    public static Object keyedNode(Object tag, Object factList, Object keyedKidList) {
        return Shapes.custom(Layout.NODE_KEYED_ELEMENT, Empty.INSTANCE, tag, factList, keyedKidList);
    }

    /** {@code Elm_Kernel_VirtualDom_keyedNodeNS} (:116-118): {@code KeyedElement (Just ns) tag facts keyedKids}. */
    public static Object keyedNodeNS(Object ns, Object tag, Object factList, Object keyedKidList) {
        return Shapes.custom(Layout.NODE_KEYED_ELEMENT, just(ns), tag, factList, keyedKidList);
    }

    /** {@code Elm_Kernel_VirtualDom_map} (:120-123): {@code Mapped tagger node}; no closure is built. */
    public static Object map(Object closure, Object vnode) {
        return Shapes.custom(Layout.NODE_MAPPED, closure, vnode);
    }

    /** {@code Just x} ({@code alloc::just}; D4: {@code Shapes.custom(0, [x])}). */
    private static Object just(Object x) {
        return Shapes.customO(0, x);
    }

    // --- Facts (VirtualDomExports.cpp:125-166) ---------------------------------------------------------

    /** {@code Elm_Kernel_VirtualDom_attribute} (:129-131). */
    public static Object attribute(Object key, Object value) {
        return Shapes.custom(Layout.FACT_ATTRIBUTE, key, value);
    }

    /** {@code Elm_Kernel_VirtualDom_attributeNS} (:133-135). */
    public static Object attributeNS(Object ns, Object key, Object value) {
        return Shapes.custom(Layout.FACT_ATTRIBUTE_NS, ns, key, value);
    }

    /** {@code Elm_Kernel_VirtualDom_property} (:137-139); the value is a {@code Json.Value}. */
    public static Object property(Object key, Object value) {
        return Shapes.custom(Layout.FACT_PROPERTY, key, value);
    }

    /** {@code Elm_Kernel_VirtualDom_style} (:141-143). */
    public static Object style(Object key, Object value) {
        return Shapes.custom(Layout.FACT_STYLE, key, value);
    }

    /** {@code Elm_Kernel_VirtualDom_on} (:145-147): {@code Event name handler []}. */
    public static Object on(Object event, Object decoder) {
        return Shapes.custom(Layout.FACT_EVENT, event, decoder, Empty.INSTANCE);
    }

    /**
     * {@code Elm_Kernel_VirtualDom_mapAttribute} (:149-164): an event with {@code closure} consed onto its
     * taggers; any other fact unchanged.
     */
    public static Object mapAttribute(Object closure, Object fact) {
        if (!(fact instanceof Custom ev) || ev.tag() != Layout.FACT_EVENT) {
            return fact;
        }
        Object name = ev.get(Layout.EV_NAME);
        Object handler = ev.get(Layout.EV_HANDLER);
        Object taggers = ev.get(Layout.EV_TAGGERS);
        return Shapes.custom(Layout.FACT_EVENT, name, handler, Shapes.cons(closure, taggers));
    }

    // --- Lazy (VirtualDomExports.cpp:166-173) ----------------------------------------------------------

    /** {@code Elm_Kernel_VirtualDom_lazyThunk} (:170-173): applies the thunk to {@code ()} at once. */
    public static Object lazyThunk(Object thunk) {
        return ((Closure) thunk).call1(Empty.INSTANCE);
    }

    // --- XSS filters (VirtualDomExports.cpp:175-205; VDOM_003) -----------------------------------------

    private static final Object DATA = EStrs.lit("data-");

    /**
     * The units of the Elm String {@code v} for the {@link Xss} tests, read in place (an {@code EStr} is a
     * {@code CharSequence}; a rope through its cached flat copy): no Java String is made.
     */
    private static CharSequence units(Object v) {
        Object s = Rt.estr(v);
        return s == Empty.INSTANCE ? "" : EStrs.flat(s);
    }

    /** {@code Elm_Kernel_VirtualDom_noScript} (:179-181): {@code p} for a {@code script} tag. */
    public static Object noScript(Object tag) {
        return Xss.isScriptTag(units(tag)) ? Str.out("p") : tag;
    }

    /** {@code Elm_Kernel_VirtualDom_noOnOrFormAction} (:183-186): {@code data-} before an {@code on*} key. */
    public static Object noOnOrFormAction(Object key) {
        return Xss.isOnOrFormAction(units(key)) ? EStrs.append(DATA, Rt.estr(key)) : key;
    }

    /** {@code Elm_Kernel_VirtualDom_noInnerHtmlOrFormAction} (:188-191). */
    public static Object noInnerHtmlOrFormAction(Object key) {
        return Xss.isInnerHtmlOrFormAction(units(key)) ? EStrs.append(DATA, Rt.estr(key)) : key;
    }

    /** {@code Elm_Kernel_VirtualDom_noJavaScriptUri} (:193-195): {@code ""} for a {@code javascript:} URI. */
    public static Object noJavaScriptUri(Object value) {
        return Xss.isJavaScriptUri(units(value)) ? Empty.INSTANCE : value;
    }

    /** {@code Elm_Kernel_VirtualDom_noJavaScriptOrHtmlUri} (:197-199). */
    public static Object noJavaScriptOrHtmlUri(Object value) {
        return Xss.isJavaScriptOrHtmlUri(units(value)) ? Empty.INSTANCE : value;
    }

    /**
     * {@code Elm_Kernel_VirtualDom_noJavaScriptOrHtmlJson} (:201-205): the Value {@code ""} for a String or array
     * Value whose JavaScript string form is a {@code javascript:} or {@code data:text/html} URI. {@code
     * Json.wrap ""} is the String itself, Empty.
     */
    public static Object noJavaScriptOrHtmlJson(Object value) {
        java.lang.String s = JsonRead.jsToString(value);
        if (s == null || !Xss.isJavaScriptOrHtmlUri(s)) {
            return value;
        }
        return Empty.INSTANCE;
    }
}
