package kernel;

import static kernel.support.KT.NIL;

import eco.kernel.system.Dom;
import eco.kernel.elm.VirtualDom;
import eco.runtime.Rt;
import eco.runtime.Closure;
import eco.runtime.Cons;
import eco.runtime.Custom;
import eco.runtime.Empty;
import eco.runtime.NullCons;
import eco.runtime.Shapes;
import eco.runtime.Tuple2;
import kernel.support.KT;

/**
 * Self-test of eco/system's Dom kernel (eco.kernel.system.Dom) and the HTML writer behind it
 * (eco.kernel.elm.html.HtmlWriter, a port of HtmlWriter.cpp): the expected text of
 * test/eco-system/src/DomGoldenTest.elm, with trees built through the VirtualDom kernel exactly as elm/html 1.0.0
 * and elm/virtual-dom build them, plus property reflection, style and token rules and a deep tree.
 */
public final class DomTest {
    /** A test input: the Elm String value of Java text (EStrs.fromJava; Empty for ""). */
    private static Object es(String s) {
        return eco.runtime.EStrs.fromJava(s);
    }

    private DomTest() {}

    // --- elm/virtual-dom and elm/html, as their Elm code calls the kernel -------------------------------

    private static Object list(Object... xs) {
        Object l = Empty.INSTANCE;
        for (int i = xs.length - 1; i >= 0; i--) {
            l = Shapes.cons(xs[i], l);
        }
        return l;
    }

    private static Object node(String tag, Object attrs, Object kids) {
        return VirtualDom.node(VirtualDom.noScript(es(tag)), attrs, kids);
    }

    private static Object text(String s) {
        return VirtualDom.text(es(s));
    }

    private static Object attribute(String k, String v) {
        return VirtualDom.attribute(VirtualDom.noOnOrFormAction(es(k)), VirtualDom.noJavaScriptOrHtmlUri(es(v)));
    }

    private static Object property(String k, Object json) {
        return VirtualDom.property(VirtualDom.noInnerHtmlOrFormAction(es(k)), VirtualDom.noJavaScriptOrHtmlJson(json));
    }

    private static Object stringProperty(String k, String v) {
        return property(k, es(v));
    }

    private static Object boolProperty(String k, boolean v) {
        return property(k, Boolean.valueOf(v));
    }

    private static Object jsonInt(long v) {
        return Shapes.custom(0xFFF0, Long.valueOf(v));
    }

    private static Object jsonFloat(double v) {
        return Shapes.custom(0xFFF1, Double.valueOf(v));
    }

    private static Object cls(String c) {
        return stringProperty("className", c);
    }

    private static Object style(String k, String v) {
        return VirtualDom.style(es(k), es(v));
    }

    private static String html(Object node) {
        Object s = Dom.toString(node);
        return Rt.str(s);
    }

    public static void main(String[] args) {
        KT t = KT.start("DomTest");

        // fromNode / fromAttribute are the identity (DomExports.cpp:28-42).
        Object n = text("x");
        t.same("fromNode", n, Dom.fromNode(n));
        Object a = attribute("k", "v");
        t.same("fromAttribute", a, Dom.fromAttribute(a));
        t.same("toString of \"\" is Empty", NIL, Dom.toString(text("")));

        // DomGoldenTest.elm cases.
        t.eq("1", "a&lt;b&gt;&amp;&quot;&#039;", html(text("a<b>&\"'")));
        t.eq("2", "<div></div>", html(node("div", NIL, NIL)));
        t.eq("3", "<div id=\"x\" class=\"a b\">hi</div>",
                html(node("div", list(stringProperty("id", "x"), cls("a"), cls("b")), list(text("hi")))));
        t.eq("4", "<div class=\"b\"></div>", html(node("div", list(cls("a"), attribute("class", "b")), NIL)));
        t.eq("5", "<div class=\"a\"></div>", html(node("div", list(attribute("class", "b"), cls("a")), NIL)));
        t.eq("6", "<input type=\"checkbox\" checked>", html(node("input",
                list(stringProperty("type", "checkbox"), boolProperty("checked", true), boolProperty("disabled", false)),
                NIL)));
        t.eq("7", "<br>", html(node("br", NIL, list(text("x")))));
        t.eq("8", "<div style=\"color:green;background-color:blue;\"></div>", html(node("div",
                list(style("color", "red"), style("backgroundColor", "blue"), style("color", "green")), NIL)));
        t.eq("9", "<div style=\"margin: 0;color:red;\"></div>",
                html(node("div", list(attribute("style", "margin: 0"), style("color", "red")), NIL)));
        t.eq("10", "<div style=\"margin: 0\"></div>",
                html(node("div", list(style("color", "red"), attribute("style", "margin: 0")), NIL)));
        t.eq("11", "<style>a > b {}<\\/style><script></style>",
                html(node("style", NIL, list(text("a > b {}</style><script>")))));
        t.eq("12", "<p>x</p>", html(node("script", NIL, list(text("x")))));
        t.eq("13", "<div data-onclick=\"alert(1)\"></div>", html(node("div", list(attribute("onclick", "alert(1)")), NIL)));
        t.eq("14", "<a href=\"\">x</a>",
                html(node("a", list(stringProperty("href", jstr(VirtualDom.noJavaScriptUri(es("javascript:alert(1)"))))),
                        list(text("x")))));
        t.eq("16", "<iframe src=\"\"></iframe>", html(node("iframe",
                list(stringProperty("src", jstr(VirtualDom.noJavaScriptOrHtmlUri(es("data:text/html,<b>"))))), NIL)));
        t.eq("17", "<div></div>", html(node("div", list(property("innerHTML", es("<b>"))), NIL)));
        t.eq("18", "x", html(node("div onclick=alert(1)", NIL, list(text("x")))));
        t.eq("19", "x", html(node("script ", NIL, list(text("x")))));
        t.eq("20", "<div data-ok=\"1\"></div>", html(node("div",
                list(attribute("x onclick", "y"), attribute("a=b", "z"), attribute("data-ok", "1")), NIL)));
        t.eq("21", "<my-widget aria-label=\"q&quot;&lt;\"></my-widget>",
                html(node("my-widget", list(attribute("aria-label", "q\"<")), NIL)));
        t.eq("22", "<div tabindex=\"2\"></div>",
                html(node("div", list(attribute("tabIndex", "1"), attribute("TABINDEX", "2")), NIL)));
        t.eq("23", "<ul><li>1</li></ul>", html(VirtualDom.map(Closure.ofFn1(x -> x),
                VirtualDom.keyedNode(es("ul"), NIL, list(Shapes.tuple2(es("a"), node("li", NIL, list(text("1")))))))));
        t.eq("24", "<textarea>a&lt;b</textarea>",
                html(node("textarea", list(stringProperty("value", "a<b")), list(text("ignored")))));
        t.eq("25", "<select><option value=\"a\"></option><option value=\"b\"></option></select>",
                html(node("select", list(stringProperty("value", "b")), list(
                        node("option", list(stringProperty("value", "a")), NIL),
                        node("option", list(stringProperty("value", "b")), NIL)))));
        Object svg = es("http://www.w3.org/2000/svg");
        t.eq("26", "<svg viewBox=\"0 0 10 10\"><use xlink:href=\"#a\"></use></svg>",
                html(VirtualDom.nodeNS(svg, es("svg"), list(attribute("viewBox", "0 0 10 10")), list(
                        VirtualDom.nodeNS(svg, es("use"), list(VirtualDom.attributeNS(es("http://www.w3.org/1999/xlink"),
                                es("xlink:href"), es("#a"))), NIL)))));
        t.eq("27", "<div id=\"e\"></div>", html(node("div",
                list(VirtualDom.on(es("click"), Shapes.custom(0, es("d"))), stringProperty("id", "e")), NIL)));
        t.eq("28", "5", html(VirtualDom.lazyThunk(Closure.ofFn1(u -> text("5")))));
        t.eq("29", "<div title=\"3\"></div>",
                html(node("div", list(property("title", jsonInt(3)), property("foo", es("x"))), NIL)));
        t.eq("30", "x", html(node("", NIL, list(text("x")))));
        t.eq("31", "<div contenteditable=\"true\" spellcheck=\"false\"></div>", html(node("div",
                list(stringProperty("contentEditable", "true"), stringProperty("spellcheck", "false")), NIL)));
        t.eq("32", "<input autocomplete=\"off\">", html(node("input", list(stringProperty("autocomplete", "off")), NIL)));
        t.eq("33", "<div class=\"a c\"></div>", html(node("div", list(cls("a c")), NIL)));
        t.eq("34", "<div class=\"a b\"></div>",
                html(node("div", list(attribute("class", "a"), attribute("class", "b")), NIL)));
        t.eq("35", "<html><body>x</body></html>",
                html(node("html", NIL, list(node("body", NIL, list(text("x")))))));

        // Property reflection and JavaScript String(v) (HtmlWriter.cpp:178-251, 381-411).
        t.eq("number property", "<div title=\"1.5\" id=\"1e+21\"></div>", html(node("div",
                list(property("title", jsonFloat(1.5)), property("id", jsonFloat(1e21))), NIL)));
        t.eq("null and bool as strings", "<div title=\"null\" id=\"true\"></div>", html(node("div",
                list(property("title", NullCons.of(100)), property("id", Boolean.TRUE)), NIL)));
        t.eq("array property not reflected as string", "<div hidden></div>", html(node("div",
                list(property("title", Shapes.custom(0xFFF2, new Object[] {new Object[0]})),
                        property("hidden", Shapes.custom(0xFFF2, new Object[] {new Object[0]}))), NIL)));
        t.eq("bool property removed when falsy", "<input>", html(node("input",
                list(attribute("disabled", ""), property("disabled", jsonInt(0))), NIL)));
        t.eq("NaN is falsy, readOnly renamed", "<input readonly>", html(node("input",
                list(property("checked", jsonFloat(Double.NaN)), property("readOnly", es("x"))), NIL)));
        t.eq("className joined with a later className", "<div class=\"a b\"></div>",
                html(node("div", list(cls("a"), cls("b")), NIL)));
        t.eq("htmlFor and httpEquiv", "<label for=\"f\" http-equiv=\"r\"></label>",
                html(node("label", list(stringProperty("htmlFor", "f"), stringProperty("httpEquiv", "r")), NIL)));
        t.eq("unknown property not written", "<div></div>", html(node("div", list(stringProperty("foo", "x")), NIL)));
        t.eq("textarea value compound keeps children", "<textarea>k</textarea>", html(node("textarea",
                list(property("value", Shapes.custom(0xFFF4, NIL, NIL))), list(text("k")))));

        // Styles (cssName, setStyle, finishStyle).
        t.eq("vendor prefix and cssFloat", "<div style=\"-webkit-transition:x;float:left;--my-var:1;\"></div>",
                html(node("div", list(style("webkitTransition", "x"), style("cssFloat", "left"),
                        style("--my-var", "1")), NIL)));
        t.eq("empty style value removes it", "<div></div>",
                html(node("div", list(style("color", "red"), style("color", "")), NIL)));
        t.eq("style attribute ending in ;", "<div style=\"a:b;color:red;\"></div>",
                html(node("div", list(attribute("style", "a:b;"), style("color", "red")), NIL)));

        // Tokens, namespaces and case.
        t.eq("SVG attributes keep case", "<svg viewBox=\"1\"></svg>",
                html(VirtualDom.nodeNS(svg, es("svg"), list(attribute("viewBox", "1")), NIL)));
        t.eq("void only for HTML", "<br></br>", html(VirtualDom.nodeNS(svg, es("br"), NIL, NIL)));
        t.eq("upper-case void", "<BR>", html(node("BR", NIL, list(text("x")))));
        t.eq("STYLE raw inside", "<STYLE><\\/</STYLE>", html(node("STYLE", NIL, list(text("</")))));
        t.eq("svg style not raw", "<style>&lt;/</style>", html(VirtualDom.nodeNS(svg, es("style"), NIL, list(text("</")))));
        t.eq("non-ASCII passes", "<p title=\"é\">é😀</p>",
                html(node("p", list(attribute("title", "é")), list(text("é😀")))));
        t.eq("keyed child that is not a tuple is skipped", "<ul>b</ul>",
                html(VirtualDom.keyedNode(es("ul"), NIL, list(text("a"), Shapes.tuple2(es("k"), text("b"))))));
        t.eq("events and non-nodes write nothing", "<div></div>",
                html(node("div", list(VirtualDom.on(es("x"), NIL)), list(Long.valueOf(3), NIL))));
        t.eq("mapped text in style stays raw", "<style><\\/</style>",
                html(node("style", NIL, list(VirtualDom.map(NIL, text("</"))))));

        // Deep and wide trees: no recursion proportional to size.
        Object deep = text("x");
        for (int i = 0; i < 200_000; i++) {
            deep = node("b", NIL, list(deep));
        }
        String d = html(deep);
        t.eq("deep length", 200_000 * 7 + 1, d.length());
        Object wide = Empty.INSTANCE;
        for (int i = 0; i < 200_000; i++) {
            wide = Shapes.cons(text("y"), wide);
        }
        t.eq("wide length", 200_000 + 11, html(node("div", NIL, wide)).length());

        t.done();
    }

    /** The Java text of a String value. */
    private static String jstr(Object v) {
        return Rt.str(v);
    }
}
