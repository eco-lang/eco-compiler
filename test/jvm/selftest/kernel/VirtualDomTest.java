package kernel;

import static kernel.support.KT.NIL;

import eco.kernel.elm.VirtualDom;
import eco.runtime.Closure;
import eco.runtime.Cons;
import eco.runtime.Custom;
import eco.runtime.Empty;
import eco.runtime.Shapes;
import kernel.support.KT;

/**
 * Self-test of the VirtualDom kernel (eco.kernel.elm.VirtualDom): the node and fact layout of Html.Dom
 * (VirtualDomLayout.hpp, VDOM_001), map/mapAttribute keeping taggers, lazyThunk applying at once, and the XSS
 * filters of elm/virtual-dom 1.0.5 (XssFilters.cpp, VDOM_003), with cases from test/eco-system/src/DomGoldenTest.elm
 * and DomLayoutTest.elm.
 */
public final class VirtualDomTest {
    private VirtualDomTest() {}

    private static Object list(Object... xs) {
        Object l = Empty.INSTANCE;
        for (int i = xs.length - 1; i >= 0; i--) {
            l = Shapes.cons(xs[i], l);
        }
        return l;
    }

    private static Custom c(Object v) {
        return (Custom) v;
    }

    /** A Json array Value as elm/json's kernel builds it (JsonValue.K_ARRAY). */
    private static Object jsonArray(Object... xs) {
        return Shapes.custom(0xFFF2, new Object[] {xs});
    }

    public static void main(String[] args) {
        KT t = KT.start("VirtualDomTest");

        // Nodes (VirtualDomExports.cpp:99-123).
        Custom text = c(VirtualDom.text(KT.s("hello")));
        t.eq("text tag", 0, text.tag());
        t.eq("text field", "hello", text.get(0));
        t.same("text of \"\"", NIL, c(VirtualDom.text(NIL)).get(0));

        Object kids = list(VirtualDom.text(KT.s("a")));
        Custom el = c(VirtualDom.node(KT.s("div"), NIL, kids));
        t.eq("node tag", 1, el.tag());
        t.eq("node arity", 4, el.arity());
        t.same("node ns Nothing", NIL, el.get(0));
        t.eq("node tag name", "div", el.get(1));
        t.same("node kids", kids, el.get(3));

        Custom ns = c(VirtualDom.nodeNS(KT.s("http://www.w3.org/2000/svg"), KT.s("svg"), NIL, NIL));
        t.eq("nodeNS tag", 1, ns.tag());
        t.ok("nodeNS ns is Just", ns.get(0) instanceof Custom j && j.tag() == 0 && j.arity() == 1
                && "http://www.w3.org/2000/svg".equals(eco.runtime.Rt.str(j.get(0))));

        Custom keyed = c(VirtualDom.keyedNode(KT.s("ul"), NIL, NIL));
        t.eq("keyedNode tag", 2, keyed.tag());
        t.same("keyedNode ns Nothing", NIL, keyed.get(0));
        Custom keyedNs = c(VirtualDom.keyedNodeNS(KT.s("n"), KT.s("g"), NIL, NIL));
        t.eq("keyedNodeNS tag", 2, keyedNs.tag());
        t.ok("keyedNodeNS ns is Just", keyedNs.get(0) instanceof Custom j && "n".equals(eco.runtime.Rt.str(j.get(0))));

        Object tagger = Closure.ofFn1(x -> x);
        Custom mapped = c(VirtualDom.map(tagger, text));
        t.eq("map tag", 3, mapped.tag());
        t.same("map keeps the tagger", tagger, mapped.get(0));
        t.same("map keeps the node", text, mapped.get(1));

        // Facts (VirtualDomExports.cpp:129-147).
        t.eq("attribute tag", 0, c(VirtualDom.attribute(KT.s("k"), KT.s("v"))).tag());
        Custom ans = c(VirtualDom.attributeNS(KT.s("n"), KT.s("k"), KT.s("v")));
        t.eq("attributeNS tag", 1, ans.tag());
        t.eq("attributeNS fields", "n k v", ans.get(0) + " " + ans.get(1) + " " + ans.get(2));
        t.eq("property tag", 2, c(VirtualDom.property(KT.s("k"), KT.s("v"))).tag());
        t.eq("style tag", 3, c(VirtualDom.style(KT.s("k"), KT.s("v"))).tag());
        Object handler = Shapes.custom(0, "decoder");
        Custom ev = c(VirtualDom.on(KT.s("click"), handler));
        t.eq("on tag", 4, ev.tag());
        t.same("on handler", handler, ev.get(1));
        t.same("on taggers []", NIL, ev.get(2));

        // mapAttribute (VirtualDomExports.cpp:149-164): outermost tagger first.
        Object inner = Closure.ofFn1(x -> x);
        Object outer = Closure.ofFn1(x -> x);
        Custom ev1 = c(VirtualDom.mapAttribute(inner, ev));
        Custom ev2 = c(VirtualDom.mapAttribute(outer, ev1));
        t.ok("mapAttribute builds a new event", ev1 != ev && ev1.tag() == 4 && ev1.get(0) == ev.get(0));
        t.same("mapAttribute leaves the original", NIL, ev.get(2));
        t.ok("mapAttribute taggers outermost first", ev2.get(2) instanceof Cons a && a.head() == outer
                && a.tail() instanceof Cons b && b.head() == inner && b.tail() == NIL);
        Object attr = VirtualDom.attribute(KT.s("k"), KT.s("v"));
        t.same("mapAttribute of a non-event", attr, VirtualDom.mapAttribute(outer, attr));

        // lazyThunk (VirtualDomExports.cpp:170-173): applied to () at once.
        Object[] seen = new Object[1];
        Object thunk = Closure.ofFn1(u -> {
            seen[0] = u;
            return VirtualDom.text(KT.s("lazy"));
        });
        Custom lazy = c(VirtualDom.lazyThunk(thunk));
        t.same("lazyThunk passes ()", NIL, seen[0]);
        t.eq("lazyThunk returns the node", "lazy", lazy.get(0));

        // XSS filters (XssFilters.cpp).
        t.eq("noScript script", "p", VirtualDom.noScript(KT.s("script")));
        t.eq("noScript SCRIPT", "p", VirtualDom.noScript(KT.s("ScRiPt")));
        t.eq("noScript 'script ' kept", "script ", VirtualDom.noScript(KT.s("script ")));
        t.eq("noScript div", "div", VirtualDom.noScript(KT.s("div")));
        t.eq("noOnOrFormAction onclick", "data-onclick", VirtualDom.noOnOrFormAction(KT.s("onclick")));
        t.eq("noOnOrFormAction ONx", "data-ONx", VirtualDom.noOnOrFormAction(KT.s("ONx")));
        t.eq("noOnOrFormAction on", "data-on", VirtualDom.noOnOrFormAction(KT.s("on")));
        t.eq("noOnOrFormAction FormAction", "data-FormAction", VirtualDom.noOnOrFormAction(KT.s("FormAction")));
        t.eq("noOnOrFormAction formactionx", "formactionx", VirtualDom.noOnOrFormAction(KT.s("formactionx")));
        t.eq("noOnOrFormAction o", "o", VirtualDom.noOnOrFormAction(KT.s("o")));
        t.same("noOnOrFormAction \"\"", NIL, VirtualDom.noOnOrFormAction(NIL));
        t.eq("noInnerHtmlOrFormAction innerHTML", "data-innerHTML", VirtualDom.noInnerHtmlOrFormAction(KT.s("innerHTML")));
        t.eq("noInnerHtmlOrFormAction outerHTML", "data-outerHTML", VirtualDom.noInnerHtmlOrFormAction(KT.s("outerHTML")));
        t.eq("noInnerHtmlOrFormAction formAction", "data-formAction", VirtualDom.noInnerHtmlOrFormAction(KT.s("formAction")));
        t.eq("noInnerHtmlOrFormAction innerhtml (case matters)", "innerhtml",
                VirtualDom.noInnerHtmlOrFormAction(KT.s("innerhtml")));
        t.same("noJavaScriptUri javascript:", NIL, VirtualDom.noJavaScriptUri(KT.s("javascript:alert(1)")));
        t.same("noJavaScriptUri spaced and cased", NIL, VirtualDom.noJavaScriptUri(KT.s("\tjava\tSCRIPT:alert(1)")));
        t.same("noJavaScriptUri NBSP/U+3000/U+FEFF", NIL,
                VirtualDom.noJavaScriptUri(KT.s(" j　a﻿vascript :")));
        t.eq("noJavaScriptUri U+200B is not a space", "j​avascript:",
                VirtualDom.noJavaScriptUri(KT.s("j​avascript:")));
        t.eq("noJavaScriptUri fullwidth J does not fold", "Ｊavascript:",
                VirtualDom.noJavaScriptUri(KT.s("Ｊavascript:")));
        t.eq("noJavaScriptUri plain", "/h", VirtualDom.noJavaScriptUri(KT.s("/h")));
        t.eq("noJavaScriptUri data: kept", "data:text/html,x", VirtualDom.noJavaScriptUri(KT.s("data:text/html,x")));
        t.same("noJavaScriptOrHtmlUri data:text/html,", NIL,
                VirtualDom.noJavaScriptOrHtmlUri(KT.s("data:text/html,<b>")));
        t.same("noJavaScriptOrHtmlUri spaced ;", NIL,
                VirtualDom.noJavaScriptOrHtmlUri(KT.s(" d a t a : t e x t / h t m l \n;base64")));
        t.eq("noJavaScriptOrHtmlUri data:text/htmlx", "data:text/htmlx",
                VirtualDom.noJavaScriptOrHtmlUri(KT.s("data:text/htmlx")));
        t.eq("noJavaScriptOrHtmlUri data:text/html at end", "data:text/html",
                VirtualDom.noJavaScriptOrHtmlUri(KT.s("data:text/html")));
        t.same("noJavaScriptOrHtmlUri javascript:", NIL, VirtualDom.noJavaScriptOrHtmlUri(KT.s("JavaScript:x")));
        t.same("noJavaScriptOrHtmlJson String", NIL, VirtualDom.noJavaScriptOrHtmlJson(KT.s("javascript:x")));
        Object okString = KT.s("https://x");
        t.same("noJavaScriptOrHtmlJson safe String", okString, VirtualDom.noJavaScriptOrHtmlJson(okString));
        t.same("noJavaScriptOrHtmlJson array joined", NIL,
                VirtualDom.noJavaScriptOrHtmlJson(jsonArray(KT.s("javascript:a"), KT.s("b"))));
        Object arr = jsonArray(KT.s("x"), KT.s("javascript:"));
        t.same("noJavaScriptOrHtmlJson array not at start", arr, VirtualDom.noJavaScriptOrHtmlJson(arr));
        Object num = Shapes.custom(0xFFF0, Long.valueOf(1));
        t.same("noJavaScriptOrHtmlJson number unchanged", num, VirtualDom.noJavaScriptOrHtmlJson(num));
        Object nested = jsonArray(jsonArray(KT.s("java"), Boolean.TRUE), KT.s("script:"));
        t.same("noJavaScriptOrHtmlJson nested array \"java,true,script:\" kept", nested,
                VirtualDom.noJavaScriptOrHtmlJson(nested));

        t.done();
    }
}
