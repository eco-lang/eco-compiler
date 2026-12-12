package eco.kernel.eco;

import eco.kernel.elm.html.HtmlWriter;
import eco.runtime.Rt;

/**
 * eco/system's {@code Eco.Kernel.Dom}, a port of system-kernel-cpp/src/eco-system/Dom/DomExports.cpp: it lets Elm
 * code treat elm/html and elm/svg values as the {@code Html.Dom} types it can inspect and render.
 *
 * <p>A VirtualDom node or attribute already is a {@code Custom} in the layout of {@code Html.Dom.Node} and
 * {@code Html.Dom.Fact} ({@link eco.kernel.elm.html.Layout}), so {@link #fromNode} and {@link #fromAttribute}
 * return their argument unchanged, and {@link #toString} renders a node with {@link HtmlWriter}, whose output
 * equals the Elm serializer {@code Html.Dom.toString} (VDOM_005). Nothing keeps state between calls.
 */
public final class Dom {
    private Dom() {}

    /** {@code Eco_Kernel_Dom_fromNode} (DomExports.cpp:28-34): the node, unchanged. */
    public static Object fromNode(Object node) {
        return node;
    }

    /** {@code Eco_Kernel_Dom_fromAttribute} (DomExports.cpp:36-42): the fact, unchanged. */
    public static Object fromAttribute(Object fact) {
        return fact;
    }

    /** {@code Eco_Kernel_Dom_toString} (DomExports.cpp:44-53): the HTML text of {@code node}. */
    public static Object toString(Object node) {
        return Rt.fromJavaString(HtmlWriter.toHtml(node));
    }
}
