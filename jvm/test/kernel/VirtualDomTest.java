package kernel;

import static kernel.support.KT.NIL;

import eco.kernel.elm.VirtualDom;
import eco.runtime.Closure;
import eco.runtime.Cons;
import eco.runtime.Custom;
import eco.runtime.Empty;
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
            l = new Cons(xs[i], l);
        }
        return l;
    }

    private static Custom c(Object v) {
        return (Custom) v;
    }

    /** A Json array Value as elm/json's kernel builds it (JsonValue.K_ARRAY). */
    private static Object jsonArray(Object... xs) {
        return new Custom(0xFFF2, new Object[] {xs});
    }

    public static void main(String[] args) {
        KT t = KT.start("VirtualDomTest");

        // Nodes (VirtualDomExports.cpp:99-123).
        Custom text = c(VirtualDom.text("hello"));
        t.eq("text tag", 0, text.tag);
        t.eq("text field", "hello", text.fields[0]);
        t.same("text of \"\"", NIL, c(VirtualDom.text(NIL)).fields[0]);

        Object kids = list(VirtualDom.text("a"));
        Custom el = c(VirtualDom.node("div", NIL, kids));
        t.eq("node tag", 1, el.tag);
        t.eq("node arity", 4, el.fields.length);
        t.same("node ns Nothing", NIL, el.fields[0]);
        t.eq("node tag name", "div", el.fields[1]);
        t.same("node kids", kids, el.fields[3]);

        Custom ns = c(VirtualDom.nodeNS("http://www.w3.org/2000/svg", "svg", NIL, NIL));
        t.eq("nodeNS tag", 1, ns.tag);
        t.ok("nodeNS ns is Just", ns.fields[0] instanceof Custom j && j.tag == 0 && j.fields.length == 1
                && "http://www.w3.org/2000/svg".equals(j.fields[0]));

        Custom keyed = c(VirtualDom.keyedNode("ul", NIL, NIL));
        t.eq("keyedNode tag", 2, keyed.tag);
        t.same("keyedNode ns Nothing", NIL, keyed.fields[0]);
        Custom keyedNs = c(VirtualDom.keyedNodeNS("n", "g", NIL, NIL));
        t.eq("keyedNodeNS tag", 2, keyedNs.tag);
        t.ok("keyedNodeNS ns is Just", keyedNs.fields[0] instanceof Custom j && "n".equals(j.fields[0]));

        Object tagger = Closure.ofFn1(x -> x);
        Custom mapped = c(VirtualDom.map(tagger, text));
        t.eq("map tag", 3, mapped.tag);
        t.same("map keeps the tagger", tagger, mapped.fields[0]);
        t.same("map keeps the node", text, mapped.fields[1]);

        // Facts (VirtualDomExports.cpp:129-147).
        t.eq("attribute tag", 0, c(VirtualDom.attribute("k", "v")).tag);
        Custom ans = c(VirtualDom.attributeNS("n", "k", "v"));
        t.eq("attributeNS tag", 1, ans.tag);
        t.eq("attributeNS fields", "n k v", ans.fields[0] + " " + ans.fields[1] + " " + ans.fields[2]);
        t.eq("property tag", 2, c(VirtualDom.property("k", "v")).tag);
        t.eq("style tag", 3, c(VirtualDom.style("k", "v")).tag);
        Object handler = new Custom(0, new Object[] {"decoder"});
        Custom ev = c(VirtualDom.on("click", handler));
        t.eq("on tag", 4, ev.tag);
        t.same("on handler", handler, ev.fields[1]);
        t.same("on taggers []", NIL, ev.fields[2]);

        // mapAttribute (VirtualDomExports.cpp:149-164): outermost tagger first.
        Object inner = Closure.ofFn1(x -> x);
        Object outer = Closure.ofFn1(x -> x);
        Custom ev1 = c(VirtualDom.mapAttribute(inner, ev));
        Custom ev2 = c(VirtualDom.mapAttribute(outer, ev1));
        t.ok("mapAttribute builds a new event", ev1 != ev && ev1.tag == 4 && ev1.fields[0] == ev.fields[0]);
        t.same("mapAttribute leaves the original", NIL, ev.fields[2]);
        t.ok("mapAttribute taggers outermost first", ev2.fields[2] instanceof Cons a && a.head == outer
                && a.tail instanceof Cons b && b.head == inner && b.tail == NIL);
        Object attr = VirtualDom.attribute("k", "v");
        t.same("mapAttribute of a non-event", attr, VirtualDom.mapAttribute(outer, attr));

        // lazyThunk (VirtualDomExports.cpp:170-173): applied to () at once.
        Object[] seen = new Object[1];
        Object thunk = Closure.ofFn1(u -> {
            seen[0] = u;
            return VirtualDom.text("lazy");
        });
        Custom lazy = c(VirtualDom.lazyThunk(thunk));
        t.same("lazyThunk passes ()", NIL, seen[0]);
        t.eq("lazyThunk returns the node", "lazy", lazy.fields[0]);

        // XSS filters (XssFilters.cpp).
        t.eq("noScript script", "p", VirtualDom.noScript("script"));
        t.eq("noScript SCRIPT", "p", VirtualDom.noScript("ScRiPt"));
        t.eq("noScript 'script ' kept", "script ", VirtualDom.noScript("script "));
        t.eq("noScript div", "div", VirtualDom.noScript("div"));
        t.eq("noOnOrFormAction onclick", "data-onclick", VirtualDom.noOnOrFormAction("onclick"));
        t.eq("noOnOrFormAction ONx", "data-ONx", VirtualDom.noOnOrFormAction("ONx"));
        t.eq("noOnOrFormAction on", "data-on", VirtualDom.noOnOrFormAction("on"));
        t.eq("noOnOrFormAction FormAction", "data-FormAction", VirtualDom.noOnOrFormAction("FormAction"));
        t.eq("noOnOrFormAction formactionx", "formactionx", VirtualDom.noOnOrFormAction("formactionx"));
        t.eq("noOnOrFormAction o", "o", VirtualDom.noOnOrFormAction("o"));
        t.same("noOnOrFormAction \"\"", NIL, VirtualDom.noOnOrFormAction(NIL));
        t.eq("noInnerHtmlOrFormAction innerHTML", "data-innerHTML", VirtualDom.noInnerHtmlOrFormAction("innerHTML"));
        t.eq("noInnerHtmlOrFormAction outerHTML", "data-outerHTML", VirtualDom.noInnerHtmlOrFormAction("outerHTML"));
        t.eq("noInnerHtmlOrFormAction formAction", "data-formAction", VirtualDom.noInnerHtmlOrFormAction("formAction"));
        t.eq("noInnerHtmlOrFormAction innerhtml (case matters)", "innerhtml",
                VirtualDom.noInnerHtmlOrFormAction("innerhtml"));
        t.same("noJavaScriptUri javascript:", NIL, VirtualDom.noJavaScriptUri("javascript:alert(1)"));
        t.same("noJavaScriptUri spaced and cased", NIL, VirtualDom.noJavaScriptUri("\tjava\tSCRIPT:alert(1)"));
        t.same("noJavaScriptUri NBSP/U+3000/U+FEFF", NIL,
                VirtualDom.noJavaScriptUri(" j　a﻿vascript :"));
        t.eq("noJavaScriptUri U+200B is not a space", "j​avascript:",
                VirtualDom.noJavaScriptUri("j​avascript:"));
        t.eq("noJavaScriptUri fullwidth J does not fold", "Ｊavascript:",
                VirtualDom.noJavaScriptUri("Ｊavascript:"));
        t.eq("noJavaScriptUri plain", "/h", VirtualDom.noJavaScriptUri("/h"));
        t.eq("noJavaScriptUri data: kept", "data:text/html,x", VirtualDom.noJavaScriptUri("data:text/html,x"));
        t.same("noJavaScriptOrHtmlUri data:text/html,", NIL,
                VirtualDom.noJavaScriptOrHtmlUri("data:text/html,<b>"));
        t.same("noJavaScriptOrHtmlUri spaced ;", NIL,
                VirtualDom.noJavaScriptOrHtmlUri(" d a t a : t e x t / h t m l \n;base64"));
        t.eq("noJavaScriptOrHtmlUri data:text/htmlx", "data:text/htmlx",
                VirtualDom.noJavaScriptOrHtmlUri("data:text/htmlx"));
        t.eq("noJavaScriptOrHtmlUri data:text/html at end", "data:text/html",
                VirtualDom.noJavaScriptOrHtmlUri("data:text/html"));
        t.same("noJavaScriptOrHtmlUri javascript:", NIL, VirtualDom.noJavaScriptOrHtmlUri("JavaScript:x"));
        t.same("noJavaScriptOrHtmlJson String", NIL, VirtualDom.noJavaScriptOrHtmlJson("javascript:x"));
        Object okString = "https://x";
        t.same("noJavaScriptOrHtmlJson safe String", okString, VirtualDom.noJavaScriptOrHtmlJson(okString));
        t.same("noJavaScriptOrHtmlJson array joined", NIL,
                VirtualDom.noJavaScriptOrHtmlJson(jsonArray("javascript:a", "b")));
        Object arr = jsonArray("x", "javascript:");
        t.same("noJavaScriptOrHtmlJson array not at start", arr, VirtualDom.noJavaScriptOrHtmlJson(arr));
        Object num = new Custom(0xFFF0, new Object[] {Long.valueOf(1)});
        t.same("noJavaScriptOrHtmlJson number unchanged", num, VirtualDom.noJavaScriptOrHtmlJson(num));
        Object nested = jsonArray(jsonArray("java", Boolean.TRUE), "script:");
        t.same("noJavaScriptOrHtmlJson nested array \"java,true,script:\" kept", nested,
                VirtualDom.noJavaScriptOrHtmlJson(nested));

        t.done();
    }
}
