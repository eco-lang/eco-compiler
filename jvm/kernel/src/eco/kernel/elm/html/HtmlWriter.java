package eco.kernel.elm.html;

import eco.runtime.Custom;
import eco.runtime.EStr;
import eco.runtime.EStrBuilder;
import eco.runtime.EStrs;
import eco.runtime.Empty;
import eco.runtime.JsNumber;
import eco.runtime.ListCursor;
import eco.runtime.Rt;

import eco.runtime.Tuple2;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Iterator;

/**
 * HTML serialization of VirtualDom values, a port of elm-kernel-cpp/src/virtual-dom/HtmlWriter.cpp.
 *
 * <p>The output must be identical to eco/system's Elm serializer {@code Html.Dom.toString}
 * (system-kernel-cpp/src/Html/Dom.elm; invariant VDOM_005), which the C++ file mirrors function by function, and
 * the helpers here keep the C++ names. An element is written in two steps: its facts are first organized and
 * applied, as the browser runtime would set them on a live element, into the ordered attribute list of its
 * opening tag; then the tag, those attributes and the children are written. The walk uses an explicit work
 * stack, so its Java call depth does not grow with the tree.
 *
 * <p>The C++ writer works on UTF-8 bytes, this one on UTF-16 units. Every rule here tests or changes only ASCII
 * characters, and a UTF-8 byte of a non-ASCII character is at least 0x80 just as its UTF-16 unit is, so both
 * produce the same text; a lone surrogate survives the native UTF-8 round trip (StringOps::toStdString writes
 * it as three bytes, HeapHelpers.hpp allocStringFromUTF8 reads them back), as it does here.
 *
 * <p>The output is an {@link EStrBuilder}: text node content, the bulk of a page, is escaped straight from
 * the Elm String (leaf by leaf, unescaped runs copied in bulk); tag names, attributes and property text,
 * which the fact rules work on, are Java text appended unit by unit.
 */
public final class HtmlWriter {
    private HtmlWriter() {}

    /** Returns the HTML text of {@code node} as an Elm String ({@code writeHtml}, HtmlWriter.cpp:617-645). */
    public static Object toHtmlValue(Object node) {
        EStrBuilder out = new EStrBuilder(256);
        writeHtml(node, out);
        return out.build();
    }

    /** Returns the HTML text of {@code node} as Java text ({@link #toHtmlValue} converted). */
    public static String toHtml(Object node) {
        return EStrs.toJava(toHtmlValue(node));
    }

    /**
     * Appends the HTML text of the node {@code node} to {@code out} ({@code writeHtml}, HtmlWriter.hpp:27-41).
     * A value that is not a node contributes nothing, at the top or as a child. An element whose tag name is
     * empty or contains a character that would end an HTML token is not written, but its children are. Event
     * handlers are never written.
     */
    public static void writeHtml(Object node, EStrBuilder out) {
        ArrayDeque<Work> work = new ArrayDeque<>();
        work.push(new Work(false, false, node, null));
        while (!work.isEmpty()) {
            Work w = work.pop();
            if (w.emit) {
                out.appendJava(w.text);
                continue;
            }
            Custom n = asCustom(w.node);
            if (n == null) {
                continue;
            }
            switch (n.tag()) {
                case Layout.NODE_TEXT -> {
                    if (w.raw) {
                        rawText(text(field(n, Layout.TEXT_STRING)), out);
                    } else {
                        escapeText(text(field(n, Layout.TEXT_STRING)), out);
                    }
                }
                case Layout.NODE_MAPPED -> work.push(new Work(false, w.raw, field(n, Layout.MAPPED_NODE), null));
                case Layout.NODE_ELEMENT -> expand(n, false, work, out);
                case Layout.NODE_KEYED_ELEMENT -> expand(n, true, work, out);
                default -> { }
            }
        }
    }

    // --- Heap reading (HtmlWriter.cpp:39-71) ---------------------------------------------------------

    /** The {@code Custom} behind {@code v}, or null for a constant or any other value. */
    private static Custom asCustom(Object v) {
        return v instanceof Custom c ? c : null;
    }

    /** Field {@code i} of {@code c}, or Nothing (Empty) if {@code c} has no such field. */
    private static Object field(Custom c, int i) {
        return i < c.arity() ? c.get(i) : eco.runtime.Empty.INSTANCE;
    }

    /** The text of the Elm String {@code v}; {@code ""} for Empty or any other value. */
    private static String str(Object v) {
        return Rt.isStr(v) ? Rt.str(v) : "";

    }

    /** The Elm String {@code v} itself (no conversion); Empty for Empty or any other value. */
    private static Object text(Object v) {
        return Rt.isStr(v) ? Rt.estr(v) : Empty.INSTANCE;
    }

    /** {@code s} for {@code Just s}; null for Nothing or anything else that is not a {@code Custom}. */
    private static String maybeStr(Object v) {
        Custom j = asCustom(v);
        if (j == null) {
            return null;
        }
        return str(field(j, 0));
    }

    /**
     * The elements of the list {@code list}, in order ({@code alloc::ListCursor}); stops at anything not a
     * Cons. Through {@link ListCursor}, so a chunk run (JVM phase 6 K7: a children list built by
     * {@code List.concat} or {@code ++}) is read by index, with no view per element.
     */
    private static Iterable<Object> elements(Object list) {
        return () -> new Iterator<Object>() {
            private final ListCursor cur = new ListCursor(list);

            @Override
            public boolean hasNext() {
                return cur.more();
            }

            @Override
            public Object next() {
                Object h = cur.head();
                cur.advance();
                return h;
            }
        };
    }

    // --- Text helpers (HtmlWriter.cpp:73-176) --------------------------------------------------------

    /** Whether {@code c} cannot appear in a tag name, or in an attribute name when {@code isAttribute}. */
    private static boolean breaksToken(boolean isAttribute, char c) {
        return c <= 0x20 || c == 0x7F || c == '"' || c == '\'' || c == '<' || c == '>' || c == '/'
                || (isAttribute && c == '=');
    }

    /** Whether {@code name} is empty or contains a character {@link #breaksToken} rejects. */
    private static boolean isTokenBreaking(boolean isAttribute, String name) {
        if (name.isEmpty()) {
            return true;
        }
        for (int i = 0; i < name.length(); i++) {
            if (breaksToken(isAttribute, name.charAt(i))) {
                return true;
            }
        }
        return false;
    }

    private static boolean isUpper(char c) {
        return c >= 'A' && c <= 'Z';
    }

    private static char lowerChar(char c) {
        return isUpper(c) ? (char) (c + 32) : c;
    }

    /** {@code s} with its ASCII capitals lowered; other characters unchanged. */
    private static String asciiLower(String s) {
        StringBuilder r = new StringBuilder(s.length());
        for (int i = 0; i < s.length(); i++) {
            r.append(lowerChar(s.charAt(i)));
        }
        return r.toString();
    }

    /**
     * The CSS property name of style key {@code key} ({@code cssName}, HtmlWriter.cpp:107-128): a key with a
     * {@code -} or without capitals unchanged, {@code cssFloat} as {@code float}, any other camelCase key in kebab
     * case, with a leading {@code -} when that starts with a vendor prefix.
     */
    static String cssName(String key) {
        boolean anyUpper = false;
        for (int i = 0; i < key.length(); i++) {
            if (isUpper(key.charAt(i))) {
                anyUpper = true;
            }
        }
        if (key.indexOf('-') >= 0 || !anyUpper) {
            return key;
        }
        if (key.equals("cssFloat")) {
            return "float";
        }
        StringBuilder kebab = new StringBuilder();
        for (int i = 0; i < key.length(); i++) {
            char c = key.charAt(i);
            if (isUpper(c)) {
                kebab.append('-').append(lowerChar(c));
            } else {
                kebab.append(c);
            }
        }
        String k = kebab.toString();
        for (String p : new String[] {"webkit-", "moz-", "ms-", "o-"}) {
            if (k.startsWith(p)) {
                return "-" + k;
            }
        }
        return k;
    }

    /** The entity {@code escapeText} writes for {@code c}, or null when {@code c} is written as itself. */
    private static String textEntity(int c) {
        return switch (c) {
            case '&' -> "&amp;";
            case '<' -> "&lt;";
            case '>' -> "&gt;";
            case '"' -> "&quot;";
            case '\'' -> "&#039;";
            default -> null;
        };
    }

    /**
     * Appends the Elm String {@code s} as HTML text content, escaping {@code & < > " '} (HtmlWriter.cpp:131-143):
     * leaf by leaf, each run between escaped units copied in bulk.
     */
    static void escapeText(Object s, EStrBuilder out) {
        if (s instanceof EStr e) {
            escapeRun(e, out);
            return;
        }
        EStrs.Segments it = new EStrs.Segments(s);
        for (EStr e; (e = it.next()) != null;) {
            escapeRun(e, out);
        }
    }

    private static void escapeRun(EStr e, EStrBuilder out) {
        int n = e.length();
        int from = 0;
        for (int i = 0; i < n; i++) {
            String ent = textEntity(e.unitAt(i));
            if (ent != null) {
                if (i > from) {
                    out.append(e, from, i);
                }
                out.appendJava(ent);
                from = i + 1;
            }
        }
        if (n > from) {
            out.append(e, from, n);
        }
    }

    /** {@link #escapeText(Object, EStrBuilder)} of Java text (a textarea's value). */
    static void escapeText(String s, EStrBuilder out) {
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            String ent = textEntity(c);
            if (ent != null) {
                out.appendJava(ent);
            } else {
                out.appendUnit(c);
            }
        }
    }

    /** Appends {@code s} as a double-quoted attribute value, escaping {@code & " < >} but not {@code '} (:147-158). */
    static void escapeAttr(String s, EStrBuilder out) {
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            switch (c) {
                case '&' -> out.appendJava("&amp;");
                case '"' -> out.appendJava("&quot;");
                case '<' -> out.appendJava("&lt;");
                case '>' -> out.appendJava("&gt;");
                default -> out.appendUnit(c);
            }
        }
    }

    /**
     * Appends the Elm String {@code s} unescaped as {@code style} element content, each {@code </} as
     * {@code <\/} (:162-172). A rope is read flat (style text is short).
     */
    static void rawText(Object s, EStrBuilder out) {
        EStr e = EStrs.flat(s);
        if (e == null) {
            return;
        }
        int n = e.length();
        int from = 0;
        for (int i = 0; i + 1 < n; i++) {
            if (e.unitAt(i) == '<' && e.unitAt(i + 1) == '/') {
                if (i > from) {
                    out.append(e, from, i);
                }
                out.appendJava("<\\/");
                i++;
                from = i + 1;
            }
        }
        if (n > from) {
            out.append(e, from, n);
        }
    }

    // --- Property values (HtmlWriter.cpp:178-251) ----------------------------------------------------

    /** A property's JSON value reduced to what reflecting it needs ({@code PropValue}). */
    private static final class PropValue {
        enum Kind { PSTRING, PBOOL, PNUMBER, PNULL, PCOMPOUND }

        final Kind kind;
        final String s;
        final boolean b;
        final double f;

        PropValue(Kind kind, String s, boolean b, double f) {
            this.kind = kind;
            this.s = s;
            this.b = b;
            this.f = f;
        }

        static PropValue string(String s) {
            return new PropValue(Kind.PSTRING, s, false, 0.0);
        }
    }

    /** The {@code PropValue} of the Json.Value {@code json} ({@code propValue}, HtmlWriter.cpp:190-215). */
    private static PropValue propValue(Object json) {
        return switch (JsonRead.kind(json)) {
            case STRING -> PropValue.string(JsonRead.string(json));
            case BOOL -> new PropValue(PropValue.Kind.PBOOL, "", JsonRead.bool(json), 0.0);
            case NUMBER -> new PropValue(PropValue.Kind.PNUMBER, "", false, JsonRead.number(json));
            case NULL -> new PropValue(PropValue.Kind.PNULL, "", false, 0.0);
            case ARRAY, OBJECT -> new PropValue(PropValue.Kind.PCOMPOUND, "", false, 0.0);
        };
    }

    /** JavaScript's {@code String(v)} for a scalar; null for an array or object ({@code jsString}, :219-232). */
    private static String jsString(PropValue v) {
        return switch (v.kind) {
            case PSTRING -> v.s;
            case PBOOL -> v.b ? "true" : "false";
            case PNUMBER -> JsNumber.toString(v.f);
            case PNULL -> "null";
            case PCOMPOUND -> null;
        };
    }

    /** JavaScript truthiness; an array or object is truthy ({@code truthy}, :235-244). */
    private static boolean truthy(PropValue v) {
        return switch (v.kind) {
            case PSTRING -> !v.s.isEmpty();
            case PBOOL -> v.b;
            case PNUMBER -> v.f != 0 && !Double.isNaN(v.f);
            case PNULL -> false;
            case PCOMPOUND -> true;
        };
    }

    /** {@link #jsString}, or {@code ""} for an array or object (:247-250). */
    private static String jsStringOrEmpty(PropValue v) {
        String s = jsString(v);
        return s != null ? s : "";
    }

    // --- Organize helpers (HtmlWriter.cpp:253-325) ---------------------------------------------------

    /** An ordered association list, as the C++ {@code std::vector<std::pair<std::string, V>>}. */
    private static final class Entries<V> {
        final ArrayList<String> keys = new ArrayList<>();
        final ArrayList<V> values = new ArrayList<>();

        int indexOf(String key) {
            for (int i = 0; i < keys.size(); i++) {
                if (keys.get(i).equals(key)) {
                    return i;
                }
            }
            return -1;
        }

        /** {@code lookup}: whether there is an entry keyed {@code key}. */
        boolean has(String key) {
            return indexOf(key) >= 0;
        }

        /** {@code lookup}: the first value keyed {@code key}; only after {@link #has}. */
        V get(String key) {
            return values.get(indexOf(key));
        }

        /** {@code upsert}: replaces the first entry keyed {@code key}, or appends one. */
        void upsert(String key, V value) {
            int i = indexOf(key);
            if (i >= 0) {
                values.set(i, value);
            } else {
                keys.add(key);
                values.add(value);
            }
        }

        /** Appends an entry without looking for an earlier one ({@code emplace_back}). */
        void append(String key, V value) {
            keys.add(key);
            values.add(value);
        }

        /** Removes every entry keyed {@code key}. */
        void removeAll(String key) {
            for (int i = keys.size() - 1; i >= 0; i--) {
                if (keys.get(i).equals(key)) {
                    keys.remove(i);
                    values.remove(i);
                }
            }
        }

        int size() {
            return keys.size();
        }

        void clear() {
            keys.clear();
            values.clear();
        }
    }

    /** {@code old} and {@code neu} joined by a space, or {@code neu} alone when {@code old} is empty (:291-294). */
    private static String joinClass(String old, String neu) {
        if (old.isEmpty()) {
            return neu;
        }
        return old + " " + neu;
    }

    /** The slot kinds ({@code Slot::Kind}, :299-303). */
    private enum SlotKind { STYLE, ATTR, ATTR_NS, PROP }

    /** One step of applying an element's facts ({@code Slot}). {@code key}/{@code value} are for PROP only. */
    private static final class Slot {
        final SlotKind kind;
        final String key;
        PropValue value;

        Slot(SlotKind kind, String key, PropValue value) {
            this.kind = kind;
            this.key = key;
            this.value = value;
        }
    }

    /** Appends a slot of {@code kind} unless one is already there ({@code addSlot}, :306-310). */
    private static void addSlot(SlotKind kind, ArrayList<Slot> slots) {
        for (Slot s : slots) {
            if (s.kind == kind) {
                return;
            }
        }
        slots.add(new Slot(kind, null, null));
    }

    /** Records property {@code key} = {@code value}; a repeated {@code className} is joined (:314-331). */
    private static void upsertProp(String key, PropValue value, ArrayList<Slot> slots) {
        for (Slot s : slots) {
            if (s.kind == SlotKind.PROP && s.key.equals(key)) {
                if (key.equals("className")) {
                    s.value = PropValue.string(joinClass(jsStringOrEmpty(s.value), jsStringOrEmpty(value)));
                } else {
                    s.value = value;
                }
                return;
            }
        }
        slots.add(new Slot(SlotKind.PROP, key, value));
    }

    // --- Resolve (HtmlWriter.cpp:333-560) ------------------------------------------------------------

    /** The facts of one element, grouped by kind, with the slots that order them ({@code Organized}). */
    private static final class Organized {
        final ArrayList<Slot> slots = new ArrayList<>();
        final Entries<String> styles = new Entries<>();
        final Entries<String> attrs = new Entries<>();
        final Entries<String> attrsNS = new Entries<>();
    }

    /**
     * The attributes applying the slots sets ({@code Applied}). A value of null in {@code attrs} is an attribute
     * written without a value; the {@code style} entry's text is {@code styleRaw} then {@code styleProps}.
     */
    private static final class Applied {
        final Entries<String> attrs = new Entries<>();
        String styleRaw = "";
        final Entries<String> styleProps = new Entries<>();
        String textareaValue;
    }

    /** The final attributes and the textarea content ({@code Resolved}). */
    private static final class Resolved {
        final Entries<String> attrs = new Entries<>();
        String textareaValue;
    }

    /** How a property is reflected into an attribute ({@code ReflectKind}). */
    private enum ReflectKind { AS_STRING, AS_BOOL, AS_VALUE, NO_REFLECT }

    private static final String[][] RENAMED_STRING = {
        {"className", "class"}, {"htmlFor", "for"}, {"httpEquiv", "http-equiv"},
        {"acceptCharset", "accept-charset"}, {"accessKey", "accesskey"}, {"useMap", "usemap"},
        {"contentEditable", "contenteditable"}, {"spellcheck", "spellcheck"}};
    private static final String[][] RENAMED_BOOL = {
        {"isMap", "ismap"}, {"noValidate", "novalidate"}, {"readOnly", "readonly"}};
    private static final String[] SAME_NAME_STRING = {
        "accept", "action", "align", "alt", "autocomplete", "cite", "coords", "dir", "download",
        "dropzone", "enctype", "headers", "href", "hreflang", "id", "kind", "label", "lang", "max",
        "method", "min", "name", "pattern", "ping", "placeholder", "poster", "preload", "sandbox",
        "scope", "shape", "span", "src", "srcdoc", "srclang", "start", "step", "target", "title",
        "type", "wrap"};
    private static final String[] SAME_NAME_BOOL = {
        "autofocus", "autoplay", "checked", "controls", "default", "disabled", "hidden", "loop",
        "multiple", "required", "reversed", "selected"};

    /** The reflection kind of property {@code key}, with {@link #reflectName} its attribute name (:381-411). */
    private static ReflectKind reflectKind(String key) {
        for (String[] r : RENAMED_STRING) {
            if (key.equals(r[0])) {
                return ReflectKind.AS_STRING;
            }
        }
        for (String[] r : RENAMED_BOOL) {
            if (key.equals(r[0])) {
                return ReflectKind.AS_BOOL;
            }
        }
        if (key.equals("value")) {
            return ReflectKind.AS_VALUE;
        }
        for (String n : SAME_NAME_STRING) {
            if (key.equals(n)) {
                return ReflectKind.AS_STRING;
            }
        }
        for (String n : SAME_NAME_BOOL) {
            if (key.equals(n)) {
                return ReflectKind.AS_BOOL;
            }
        }
        return ReflectKind.NO_REFLECT;
    }

    /** The attribute name of a reflected property (AS_STRING or AS_BOOL only). */
    private static String reflectName(String key) {
        for (String[] r : RENAMED_STRING) {
            if (key.equals(r[0])) {
                return r[1];
            }
        }
        for (String[] r : RENAMED_BOOL) {
            if (key.equals(r[0])) {
                return r[1];
            }
        }
        return key;
    }

    /** Adds the fact {@code fact} to {@code o}; events and non-facts are ignored ({@code organizeFact}, :415-446). */
    private static void organizeFact(Object fact, Organized o) {
        Custom f = asCustom(fact);
        if (f == null) {
            return;
        }
        switch (f.tag()) {
            case Layout.FACT_ATTRIBUTE -> {
                String k = str(field(f, Layout.FACT_KEY));
                String v = str(field(f, Layout.FACT_VALUE));
                addSlot(SlotKind.ATTR, o.slots);
                if (k.equals("class") && o.attrs.has(k)) {
                    o.attrs.upsert(k, joinClass(o.attrs.get(k), v));
                } else {
                    o.attrs.upsert(k, v);
                }
            }
            case Layout.FACT_ATTRIBUTE_NS -> {
                addSlot(SlotKind.ATTR_NS, o.slots);
                o.attrsNS.upsert(str(field(f, Layout.NS_KEY)), str(field(f, Layout.NS_VALUE)));
            }
            case Layout.FACT_STYLE -> {
                addSlot(SlotKind.STYLE, o.slots);
                o.styles.upsert(str(field(f, Layout.FACT_KEY)), str(field(f, Layout.FACT_VALUE)));
            }
            case Layout.FACT_PROPERTY ->
                upsertProp(str(field(f, Layout.FACT_KEY)), propValue(field(f, Layout.FACT_VALUE)), o.slots);
            default -> { } // FACT_EVENT and anything unknown
        }
    }

    /** Sets attribute {@code name}; setting {@code style} replaces the style text ({@code setAttr}, :450-459). */
    private static void setAttr(String name, String value, Applied st) {
        if (isTokenBreaking(true, name)) {
            return;
        }
        if (name.equals("style")) {
            st.attrs.upsert("style", null);
            st.styleRaw = value != null ? value : "";
            st.styleProps.clear();
            return;
        }
        st.attrs.upsert(name, value);
    }

    /** Sets style property {@code key}, or removes it when {@code value} is empty ({@code setStyle}, :470-483). */
    private static void setStyle(String key, String value, Applied st) {
        String name = cssName(key);
        if (value.isEmpty()) {
            st.styleProps.removeAll(name);
            return;
        }
        st.styleProps.upsert(name, value);
        if (!st.attrs.has("style")) {
            st.attrs.append("style", null);
        }
    }

    /** Sets attribute {@code name} to the string form of {@code value}; nothing for a compound (:486-489). */
    private static void setString(String name, PropValue value, Applied st) {
        String s = jsString(value);
        if (s != null) {
            setAttr(name, s, st);
        }
    }

    /** Applies property {@code key} as its reflection says ({@code reflectProp}, :493-512). */
    private static void reflectProp(String lowerTag, String key, PropValue value, Applied st) {
        switch (reflectKind(key)) {
            case AS_STRING -> setString(reflectName(key), value, st);
            case AS_BOOL -> {
                String name = reflectName(key);
                if (truthy(value)) {
                    setAttr(name, null, st);
                } else {
                    st.attrs.removeAll(name);
                }
            }
            case AS_VALUE -> {
                if (lowerTag.equals("textarea")) {
                    st.textareaValue = jsString(value);
                } else if (!lowerTag.equals("select")) {
                    setString("value", value, st);
                }
            }
            case NO_REFLECT -> { }
        }
    }

    /** Applies one slot ({@code applySlot}, :516-533); plain attribute names are lowered on HTML elements. */
    private static void applySlot(boolean isHtml, String lowerTag, Organized o, Slot slot, Applied st) {
        switch (slot.kind) {
            case STYLE -> {
                for (int i = 0; i < o.styles.size(); i++) {
                    setStyle(o.styles.keys.get(i), o.styles.values.get(i), st);
                }
            }
            case ATTR -> {
                for (int i = 0; i < o.attrs.size(); i++) {
                    String k = o.attrs.keys.get(i);
                    setAttr(isHtml ? asciiLower(k) : k, o.attrs.values.get(i), st);
                }
            }
            case ATTR_NS -> {
                for (int i = 0; i < o.attrsNS.size(); i++) {
                    setAttr(o.attrsNS.keys.get(i), o.attrsNS.values.get(i), st);
                }
            }
            case PROP -> reflectProp(lowerTag, slot.key, slot.value, st);
        }
    }

    /** The value of an attribute after {@code finishStyle} (:537-546): {@code style} gets its full text. */
    private static String finishStyle(Applied st, String name, String value) {
        if (!name.equals("style")) {
            return value;
        }
        StringBuilder props = new StringBuilder();
        for (int i = 0; i < st.styleProps.size(); i++) {
            props.append(st.styleProps.keys.get(i)).append(':').append(st.styleProps.values.get(i)).append(';');
        }
        if (props.isEmpty() || st.styleRaw.isEmpty() || st.styleRaw.endsWith(";")) {
            return st.styleRaw + props;
        }
        return st.styleRaw + ";" + props;
    }

    /** The attributes and textarea content the fact list {@code facts} gives an element ({@code resolve}, :550-560). */
    private static Resolved resolve(boolean isHtml, String lowerTag, Object facts) {
        Organized organized = new Organized();
        for (Object fact : elements(facts)) {
            organizeFact(fact, organized);
        }
        Applied applied = new Applied();
        for (Slot slot : organized.slots) {
            applySlot(isHtml, lowerTag, organized, slot, applied);
        }
        Resolved r = new Resolved();
        for (int i = 0; i < applied.attrs.size(); i++) {
            String name = applied.attrs.keys.get(i);
            r.attrs.append(name, finishStyle(applied, name, applied.attrs.values.get(i)));
        }
        r.textareaValue = applied.textareaValue;
        return r;
    }

    // --- Render (HtmlWriter.cpp:562-615) -------------------------------------------------------------

    private static final String[] VOID_ELEMENTS = {
        "area", "base", "br", "col", "embed", "hr", "img", "input", "link", "meta", "source", "track", "wbr"};

    /** Whether HTML element {@code lowerTag} is void ({@code isVoidElement}, :567-573). */
    private static boolean isVoidElement(String lowerTag) {
        for (String v : VOID_ELEMENTS) {
            if (lowerTag.equals(v)) {
                return true;
            }
        }
        return false;
    }

    /** Appends each attribute as {@code  name} or {@code  name="value"} ({@code renderAttrs}, :576-586). */
    private static void renderAttrs(Entries<String> attrs, EStrBuilder out) {
        for (int i = 0; i < attrs.size(); i++) {
            out.appendUnit(' ').appendJava(attrs.keys.get(i));
            String v = attrs.values.get(i);
            if (v != null) {
                out.appendJava("=\"");
                escapeAttr(v, out);
                out.appendUnit('"');
            }
        }
    }

    /** One work-stack item ({@code Work}, :590-595): emit {@code text}, or visit {@code node}. */
    private record Work(boolean emit, boolean raw, Object node, String text) {}

    /** Pushes a visit to each of {@code kids} so that they pop in order ({@code pushVisits}, :598-600). */
    private static void pushVisits(ArrayDeque<Work> work, boolean raw, ArrayList<Object> kids) {
        for (int i = kids.size() - 1; i >= 0; i--) {
            work.push(new Work(false, raw, kids.get(i), null));
        }
    }

    /**
     * Writes the opening tag of {@code el} and pushes its closing tag and children ({@code expand}, :608-645).
     * Keyed children are {@code (key, node)} tuples; one that is not a tuple is skipped.
     */
    private static void expand(Custom el, boolean keyed, ArrayDeque<Work> work, EStrBuilder out) {
        String ns = maybeStr(field(el, Layout.EL_NS));
        String tag = str(field(el, Layout.EL_TAG));
        ArrayList<Object> kids = new ArrayList<>();
        for (Object kid : elements(field(el, Layout.EL_KIDS))) {
            if (keyed) {
                if (!(kid instanceof Tuple2 t)) {
                    continue;
                }
                kid = t.get(1);
            }
            kids.add(kid);
        }

        if (isTokenBreaking(false, tag)) {
            pushVisits(work, false, kids);
            return;
        }
        String lowerTag = asciiLower(tag);
        boolean isHtml = ns == null;
        Resolved resolved = resolve(isHtml, lowerTag, field(el, Layout.EL_FACTS));

        out.appendUnit('<').appendJava(tag);
        renderAttrs(resolved.attrs, out);
        out.appendUnit('>');

        if (isHtml && isVoidElement(lowerTag)) {
            return;
        }
        if (isHtml && lowerTag.equals("textarea") && resolved.textareaValue != null) {
            escapeText(resolved.textareaValue, out);
            out.appendJava("</").appendJava(tag).appendUnit('>');
            return;
        }
        work.push(new Work(true, false, null, "</" + tag + ">"));
        pushVisits(work, isHtml && lowerTag.equals("style"), kids);
    }
}
