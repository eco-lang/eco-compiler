package eco.kernel.explorations.markdown;

import eco.kernel.elm.VirtualDom;
import eco.runtime.Custom;
import eco.runtime.Empty;
import eco.runtime.Record;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.List;
import org.commonmark.Extension;
import org.commonmark.ext.gfm.strikethrough.Strikethrough;
import org.commonmark.ext.gfm.strikethrough.StrikethroughExtension;
import org.commonmark.ext.gfm.tables.TableBlock;
import org.commonmark.ext.gfm.tables.TableBody;
import org.commonmark.ext.gfm.tables.TableCell;
import org.commonmark.ext.gfm.tables.TableHead;
import org.commonmark.ext.gfm.tables.TableRow;
import org.commonmark.ext.gfm.tables.TablesExtension;
import org.commonmark.node.BlockQuote;
import org.commonmark.node.BulletList;
import org.commonmark.node.Code;
import org.commonmark.node.Document;
import org.commonmark.node.Emphasis;
import org.commonmark.node.FencedCodeBlock;
import org.commonmark.node.HardLineBreak;
import org.commonmark.node.Heading;
import org.commonmark.node.HtmlBlock;
import org.commonmark.node.HtmlInline;
import org.commonmark.node.Image;
import org.commonmark.node.IndentedCodeBlock;
import org.commonmark.node.Link;
import org.commonmark.node.LinkReferenceDefinition;
import org.commonmark.node.ListBlock;
import org.commonmark.node.ListItem;
import org.commonmark.node.Node;
import org.commonmark.node.OrderedList;
import org.commonmark.node.Paragraph;
import org.commonmark.node.SoftLineBreak;
import org.commonmark.node.StrongEmphasis;
import org.commonmark.node.Text;
import org.commonmark.node.ThematicBreak;
import org.commonmark.parser.Parser;

/**
 * The kernel of elm-explorations/markdown ({@code Elm.Kernel.Markdown}): a port of
 * elm-explorations-kernel/src/markdown/MarkdownExports.cpp and MarkdownTree.cpp, over commonmark-java (vendored
 * under elm-explorations-kernel/vendor/commonmark-java, BSD-2-Clause) instead of md4c. Outputs must be equal:
 * both build the same virtual-dom tree for every input (JVM_KERN_002), following the specification of
 * plans/eco-0.3.0-elm-explorations-07-markdown-kernel.md (M2, M3), which mirrors the output shapes of the
 * {@code marked} 0.3 inside the package's JavaScript kernel (MIT, Christopher Jeffrey).
 *
 * <p>The syntax tree is walked iteratively (an explicit stack, not commonmark's recursive {@code Visitor}), so
 * the Java stack does not grow with the document's nesting, as on the native side.
 */
public final class Markdown {
    private Markdown() {}

    // ---- the kernel ------------------------------------------------------------------------------------

    /**
     * {@code Elm_Kernel_Markdown_toHtml} (MarkdownExports.cpp): {@code Element Nothing "div" factList kids},
     * kids rendered from {@code markdown}. {@code options} is {@code Markdown.Options}, fields in name order:
     * defaultHighlighting (ignored), githubFlavored ({@code Maybe {breaks, tables}}), sanitize, smartypants.
     */
    public static Object toHtml(Object options, Object factList, Object markdown) {
        Opts o = readOptions(options);
        MdNode root = render(Rt.str(markdown), o);
        return VirtualDom.node(Rt.fromJavaString("div"), factList, buildKids(root));
    }

    private static Opts readOptions(Object options) {
        Opts o = new Opts();
        Record r = (Record) options;
        Object gfm = r.get(1);
        o.gfm = gfm instanceof Custom;
        if (gfm instanceof Custom just) {
            Record g = (Record) just.get(0);
            o.breaks = g.get(0) == Boolean.TRUE;
            o.tables = g.get(1) == Boolean.TRUE;
        }
        o.sanitize = r.get(2) == Boolean.TRUE;
        o.smartypants = r.get(3) == Boolean.TRUE;
        return o;
    }

    /** A node being walked: the index of its next child, and where its built children start in a list. */
    private static final class Walk {
        final MdNode node;
        final int base;
        int next;

        Walk(MdNode node, int base) {
            this.node = node;
            this.base = base;
        }
    }

    /** The children of {@code root} as a list of virtual-dom nodes, built bottom-up with an explicit stack. */
    private static Object buildKids(MdNode root) {
        // Built children wait in `done` until their parent's children are all built.
        ArrayDeque<Walk> stack = new ArrayDeque<>();
        ArrayList<Object> done = new ArrayList<>();
        stack.push(new Walk(root, 0));
        while (true) {
            Walk w = stack.peek();
            MdNode n = w.node;
            if (w.next < n.kids.size()) {
                MdNode kid = n.kids.get(w.next++);
                if (!kid.element) {
                    done.add(VirtualDom.text(Rt.fromJavaString(kid.text)));
                } else {
                    stack.push(new Walk(kid, done.size()));
                }
                continue;
            }
            stack.pop();
            Object kids = Empty.INSTANCE;
            for (int k = done.size() - 1; k >= w.base; k--) {
                kids = Shapes.cons(done.get(k), kids);
            }
            while (done.size() > w.base) {
                done.remove(done.size() - 1);
            }
            if (stack.isEmpty()) {
                return kids;
            }
            Object facts = Empty.INSTANCE;
            for (int k = n.attrs.size() - 1; k >= 0; k--) {
                String[] a = n.attrs.get(k);
                facts = Shapes.cons(
                        VirtualDom.attribute(Rt.fromJavaString(a[0]), Rt.fromJavaString(a[1])), facts);
            }
            done.add(VirtualDom.node(Rt.fromJavaString(n.tag), facts, kids));
        }
    }

    // ---- the plain tree (MarkdownTree.hpp's MdNode) -----------------------------------------------------

    /** MarkdownTree.hpp's {@code MdOptions}. */
    static final class Opts {
        boolean gfm = true;
        boolean tables;
        boolean breaks;
        boolean sanitize = true;
        boolean smartypants;
    }

    /** MarkdownTree.hpp's {@code MdNode}: an element (tag, attributes in order, children) or a text. */
    static final class MdNode {
        final boolean element;
        String tag = "";
        final List<String[]> attrs = new ArrayList<>();
        String text = "";
        List<MdNode> kids = new ArrayList<>();
        boolean plain;
        boolean htmlPara;

        private MdNode(boolean element) {
            this.element = element;
        }

        static MdNode element(String tag) {
            MdNode n = new MdNode(true);
            n.tag = tag;
            return n;
        }

        static MdNode text(String s, boolean plain) {
            MdNode n = new MdNode(false);
            n.text = s;
            n.plain = plain;
            return n;
        }
    }

    private static final Parser[] PARSERS = new Parser[4];

    /** The parser of an option set (gfm: strikethrough; gfm and tables: tables); a Parser is thread-safe. */
    private static Parser parser(Opts o) {
        int k = (o.gfm ? 1 : 0) | (o.gfm && o.tables ? 2 : 0);
        synchronized (PARSERS) {
            if (PARSERS[k] == null) {
                List<Extension> ext = new ArrayList<>();
                if (o.gfm) {
                    ext.add(StrikethroughExtension.create());
                }
                if (o.gfm && o.tables) {
                    ext.add(TablesExtension.create());
                }
                PARSERS[k] = Parser.builder().extensions(ext).build();
            }
            return PARSERS[k];
        }
    }

    /** MarkdownTree.cpp's {@code renderMarkdown}: the rendered blocks, as children of an element with no tag. */
    static MdNode render(String src, Opts o) {
        Node doc = parser(o).parse(src);
        return new Builder(o, src).run(doc);
    }

    private enum Kind { DOC, CONTAINER, BLOCK, SPAN, LINK, IMAGE, SPLICE }

    private static final class Frame {
        final Node source;
        final Kind kind;
        final MdNode node;
        Node nextChild;
        boolean drop;
        String src = "";
        String title = "";

        Frame(Node source, Kind kind, MdNode node) {
            this.source = source;
            this.kind = kind;
            this.node = node;
            this.nextChild = source.getFirstChild();
        }
    }

    private static final class Builder {
        private final Opts opt;
        private final String input;
        private final ArrayDeque<Frame> stack = new ArrayDeque<>();

        Builder(Opts opt, String input) {
            this.opt = opt;
            this.input = input;
        }

        MdNode run(Node doc) {
            MdNode root = MdNode.element("");
            stack.push(new Frame(doc, Kind.DOC, root));
            while (true) {
                Frame f = stack.peek();
                Node child = f.nextChild;
                if (child != null) {
                    f.nextChild = child.getNext();
                    enter(child);
                    continue;
                }
                stack.pop();
                if (f.kind == Kind.DOC) {
                    finishContainer(f.node, true);
                    return f.node;
                }
                leave(f);
            }
        }

        private MdNode top() {
            return stack.peek().node;
        }

        private void push(Node n, Kind k, MdNode out) {
            stack.push(new Frame(n, k, out));
        }

        private static MdNode withNewline(String tag) {
            MdNode n = MdNode.element(tag);
            n.kids.add(MdNode.text("\n", false));
            return n;
        }

        private static void addText(MdNode parent, String s, boolean plain) {
            if (!s.isEmpty()) {
                parent.kids.add(MdNode.text(s, plain));
            }
        }

        private void emit(MdNode n, String nl) {
            MdNode parent = top();
            parent.kids.add(n);
            if (nl != null && !nl.isEmpty()) {
                parent.kids.add(MdNode.text(nl, false));
            }
        }

        /** A paragraph directly inside an item of a tight list is not reported (md4c), its inlines go to the li. */
        private static boolean inTightItem(Paragraph p) {
            Node parent = p.getParent();
            return parent instanceof ListItem && parent.getParent() instanceof ListBlock list && list.isTight();
        }

        private void enter(Node n) {
            if (n instanceof BlockQuote) {
                push(n, Kind.CONTAINER, withNewline("blockquote"));
            } else if (n instanceof BulletList) {
                push(n, Kind.CONTAINER, withNewline("ul"));
            } else if (n instanceof OrderedList) {
                push(n, Kind.CONTAINER, withNewline("ol"));
            } else if (n instanceof ListItem) {
                push(n, Kind.CONTAINER, MdNode.element("li"));
            } else if (n instanceof Paragraph p) {
                push(n, inTightItem(p) ? Kind.SPLICE : Kind.BLOCK, MdNode.element("p"));
            } else if (n instanceof Heading h) {
                push(n, Kind.BLOCK, MdNode.element("h" + h.getLevel()));
            } else if (n instanceof ThematicBreak) {
                emit(MdNode.element("hr"), "\n");
            } else if (n instanceof FencedCodeBlock c) {
                code(expandLeadingTabs(c.getLiteral()), firstWord(c.getInfo()));
            } else if (n instanceof IndentedCodeBlock c) {
                code(expandLeadingTabs(c.getLiteral()), "");
            } else if (n instanceof HtmlBlock h) {
                htmlBlock(expandLeadingTabs(h.getLiteral()));
            } else if (n instanceof TableBlock) {
                push(n, Kind.BLOCK, withNewline("table"));
            } else if (n instanceof TableHead) {
                push(n, Kind.BLOCK, withNewline("thead"));
            } else if (n instanceof TableBody) {
                push(n, Kind.BLOCK, withNewline("tbody"));
            } else if (n instanceof TableRow) {
                push(n, Kind.BLOCK, withNewline("tr"));
            } else if (n instanceof TableCell c) {
                MdNode cell = MdNode.element(c.isHeader() ? "th" : "td");
                if (c.getAlignment() != null) {
                    String a = switch (c.getAlignment()) {
                        case LEFT -> "left";
                        case CENTER -> "center";
                        case RIGHT -> "right";
                    };
                    cell.attrs.add(new String[] {"style", "text-align:" + a});
                }
                push(n, Kind.BLOCK, cell);
            } else if (n instanceof Text t) {
                addText(top(), t.getLiteral(), true);
            } else if (n instanceof Code c) {
                MdNode code = MdNode.element("code");
                addText(code, c.getLiteral(), false);
                emit(code, null);
            } else if (n instanceof Emphasis) {
                push(n, Kind.SPAN, MdNode.element("em"));
            } else if (n instanceof StrongEmphasis) {
                push(n, Kind.SPAN, MdNode.element("strong"));
            } else if (n instanceof Strikethrough) {
                push(n, Kind.SPAN, MdNode.element("del"));
            } else if (n instanceof Link l) {
                MdNode a = MdNode.element("a");
                String href = nz(l.getDestination());
                String title = nz(l.getTitle());
                boolean drop = opt.sanitize && sanitizeDropsLink(href);
                a.attrs.add(new String[] {"href", href});
                if (!title.isEmpty()) {
                    a.attrs.add(new String[] {"title", title});
                }
                push(n, Kind.LINK, a);
                stack.peek().drop = drop;
            } else if (n instanceof Image i) {
                push(n, Kind.IMAGE, MdNode.element("img"));
                stack.peek().src = nz(i.getDestination());
                stack.peek().title = nz(i.getTitle());
            } else if (n instanceof HtmlInline h) {
                addText(top(), h.getLiteral(), false);
            } else if (n instanceof SoftLineBreak) {
                stripTrailingBlanks(top());
                if (opt.breaks) {
                    top().kids.add(MdNode.element("br"));
                } else {
                    addText(top(), "\n", true);
                }
            } else if (n instanceof HardLineBreak) {
                stripTrailingBlanks(top());
                top().kids.add(MdNode.element("br"));
            } else if (n instanceof LinkReferenceDefinition || n instanceof Document) {
                // nothing to render
            } else {
                push(n, Kind.SPLICE, MdNode.element(""));
            }
        }

        private void leave(Frame f) {
            MdNode n = f.node;
            switch (f.kind) {
                case CONTAINER -> {
                    finishContainer(n, false);
                    emit(n, "\n");
                }
                case BLOCK -> {
                    if (f.source instanceof Paragraph || f.source instanceof Heading || f.source instanceof TableCell) {
                        stripTrailingBlanks(n);
                    }
                    finish(n);
                    if (f.source instanceof Heading) {
                        n.attrs.add(new String[] {"id", headingSlug(collectText(n))});
                    } else if (f.source instanceof TableBlock) {
                        boolean hasBody = false;
                        for (MdNode k : n.kids) {
                            hasBody |= k.element && k.tag.equals("tbody");
                        }
                        if (!hasBody) {
                            n.kids.add(withNewline("tbody"));
                            n.kids.add(MdNode.text("\n", false));
                        }
                    }
                    emit(n, "\n");
                }
                case LINK -> {
                    finish(n);
                    if (!f.drop) {
                        emit(n, null);
                    }
                }
                case IMAGE -> {
                    finish(n);
                    String alt = collectText(n);
                    n.kids.clear();
                    n.attrs.add(new String[] {"src", f.src});
                    n.attrs.add(new String[] {"alt", alt});
                    if (!f.title.isEmpty()) {
                        n.attrs.add(new String[] {"title", f.title});
                    }
                    emit(n, null);
                }
                case SPLICE -> {
                    if (f.source instanceof Paragraph) {
                        stripTrailingBlanks(n);
                    }
                    top().kids.addAll(n.kids);
                }
                default -> {
                    finish(n);
                    emit(n, null);
                }
            }
        }

        /** MarkdownTree.cpp's {@code leaveCode}. */
        private void code(String literal, String lang) {
            String text = literal.isEmpty() || literal.charAt(literal.length() - 1) != '\n' ? literal + "\n" : literal;
            MdNode code = MdNode.element("code");
            if (!lang.isEmpty()) {
                code.attrs.add(new String[] {"class", "lang-" + lang});
            }
            code.kids.add(MdNode.text(text, false));
            MdNode pre = MdNode.element("pre");
            pre.kids.add(code);
            emit(pre, lang.isEmpty() ? null : "\n");
        }

        /** MarkdownTree.cpp's {@code leaveHtml}. */
        private void htmlBlock(String raw) {
            int end = raw.length();
            while (end > 0 && raw.charAt(end - 1) == '\n') {
                end--;
            }
            String literal = raw.substring(0, end);
            if (!opt.sanitize) {
                MdNode parent = top();
                addText(parent, literal, false);
                parent.kids.add(MdNode.text("\n", false));
                return;
            }
            MdNode p = MdNode.element("p");
            p.htmlPara = true;
            MdNode sub = render(literal.replace("<", "\\<"), opt);
            MdNode only = null;
            int elements = 0;
            for (MdNode k : sub.kids) {
                if (k.element) {
                    elements++;
                    only = k;
                }
            }
            if (elements == 1 && only.tag.equals("p")) {
                p.kids = only.kids;
            } else {
                addText(p, literal, true);
                finish(p);
            }
            emit(p, "\n");
        }

        private String smarty(String run) {
            return opt.smartypants ? smartypants(run) : run;
        }

        /** MarkdownTree.cpp's {@code finish}: adjacent texts merged, smartypants on each plain run. */
        private void finish(MdNode n) {
            List<MdNode> out = new ArrayList<>(n.kids.size());
            int i = 0;
            while (i < n.kids.size()) {
                if (n.kids.get(i).element) {
                    out.add(n.kids.get(i++));
                    continue;
                }
                StringBuilder merged = new StringBuilder();
                StringBuilder run = new StringBuilder();
                while (i < n.kids.size() && !n.kids.get(i).element) {
                    MdNode t = n.kids.get(i);
                    if (t.plain) {
                        run.append(t.text);
                    } else {
                        merged.append(smarty(run.toString()));
                        run.setLength(0);
                        merged.append(t.text);
                    }
                    i++;
                }
                merged.append(smarty(run.toString()));
                if (merged.length() > 0) {
                    out.add(MdNode.text(merged.toString(), false));
                }
            }
            n.kids = out;
        }

        /** MarkdownTree.cpp's {@code finishContainer}. */
        private void finishContainer(MdNode n, boolean isDoc) {
            finish(n);
            for (int k = 0; k < n.kids.size(); k++) {
                MdNode kid = n.kids.get(k);
                if (!kid.element || !kid.htmlPara) {
                    continue;
                }
                kid.htmlPara = false;
                boolean followed = false;
                for (int j = k + 1; j < n.kids.size() && !followed; j++) {
                    followed = n.kids.get(j).element;
                }
                if (followed) {
                    appendTextMerged(kid, "\n\n");
                } else if (isDoc && !input.isEmpty() && input.charAt(input.length() - 1) == '\n') {
                    appendTextMerged(kid, "\n");
                }
            }
        }

        /** MarkdownTree.cpp's {@code stripTrailingBlanks}: spaces and tabs at the end of the trailing texts. */
        private static void stripTrailingBlanks(MdNode n) {
            while (!n.kids.isEmpty() && !n.kids.get(n.kids.size() - 1).element) {
                MdNode t = n.kids.get(n.kids.size() - 1);
                int end = t.text.length();
                while (end > 0 && (t.text.charAt(end - 1) == ' ' || t.text.charAt(end - 1) == '\t')) {
                    end--;
                }
                t.text = t.text.substring(0, end);
                if (end > 0) {
                    return;
                }
                n.kids.remove(n.kids.size() - 1);
            }
        }

        private static void appendTextMerged(MdNode parent, String s) {
            int last = parent.kids.size() - 1;
            if (last >= 0 && !parent.kids.get(last).element) {
                parent.kids.get(last).text += s;
            } else {
                parent.kids.add(MdNode.text(s, false));
            }
        }
    }

    private static String nz(String s) {
        return s == null ? "" : s;
    }

    /**
     * md4c writes the leading white space of each line of a code or HTML block as spaces (tab stops every four
     * columns, counted from where the block's content starts); commonmark-java keeps the tabs. This does what
     * md4c does, counting columns from the start of the literal's line, which is md4c's count whenever the
     * content starts at a multiple of four columns (always outside list items and block quotes).
     */
    static String expandLeadingTabs(String literal) {
        if (literal.indexOf('\t') < 0) {
            return literal;
        }
        StringBuilder out = new StringBuilder(literal.length() + 16);
        boolean leading = true;
        int col = 0;
        for (int i = 0; i < literal.length(); i++) {
            char c = literal.charAt(i);
            if (c == '\n') {
                out.append(c);
                leading = true;
                col = 0;
            } else if (leading && c == ' ') {
                out.append(c);
                col++;
            } else if (leading && c == '\t') {
                int next = (col / 4 + 1) * 4;
                out.append(" ".repeat(next - col));
                col = next;
            } else {
                out.append(c);
                leading = false;
            }
        }
        return out.toString();
    }

    /** The first word of a code block's info string (up to space, tab, vertical tab or form feed, as md4c). */
    private static String firstWord(String info) {
        if (info == null) {
            return "";
        }
        int i = 0;
        while (i < info.length() && " \t\u000B\f".indexOf(info.charAt(i)) < 0) {
            i++;
        }
        return info.substring(0, i);
    }

    /** MarkdownTree.cpp's {@code collectText}: the texts of {@code n}'s subtree in document order. */
    static String collectText(MdNode n) {
        StringBuilder out = new StringBuilder();
        ArrayDeque<Walk> stack = new ArrayDeque<>();
        stack.push(new Walk(n, 0));
        while (!stack.isEmpty()) {
            Walk w = stack.peek();
            MdNode m = w.node;
            if (!m.element) {
                out.append(m.text);
                stack.pop();
            } else if (w.next == m.kids.size()) {
                stack.pop();
            } else {
                stack.push(new Walk(m.kids.get(w.next++), 0));
            }
        }
        return out.toString();
    }

    // ---- MarkdownTree.cpp's free functions ---------------------------------------------------------------

    /** JavaScript's {@code \s}. */
    private static boolean isJsSpace(char c) {
        return c == ' ' || (c >= 0x09 && c <= 0x0D) || c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A)
                || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000 || c == 0xFEFF;
    }

    private static boolean opensSingle(char c) {
        return c == '-' || c == '—' || c == '/' || c == '(' || c == '[' || c == '{' || c == '"' || isJsSpace(c);
    }

    private static boolean opensDouble(char c) {
        return c == '-' || c == '—' || c == '/' || c == '(' || c == '[' || c == '{' || c == '‘'
                || isJsSpace(c);
    }

    private static String replaceOpening(String s, char q, char to, boolean single) {
        StringBuilder out = new StringBuilder(s.length());
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            boolean opening = c == q && (i == 0
                    || (single ? opensSingle(s.charAt(i - 1)) : opensDouble(s.charAt(i - 1))));
            out.append(opening ? to : c);
        }
        return out.toString();
    }

    /** MarkdownTree.cpp's {@code smartypants}: marked's seven replacements, in marked's order. */
    static String smartypants(String text) {
        String s = text.replace("---", "—").replace("--", "–");
        s = replaceOpening(s, '\'', '‘', true).replace('\'', '’');
        s = replaceOpening(s, '"', '“', false).replace('"', '”');
        return s.replace("...", "…");
    }

    /** MarkdownTree.cpp's {@code headingSlug}. */
    static String headingSlug(String plain) {
        StringBuilder out = new StringBuilder();
        boolean inRun = false;
        for (int i = 0; i < plain.length(); i++) {
            char c = plain.charAt(i);
            boolean word = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
            if (word) {
                out.append(c >= 'A' && c <= 'Z' ? (char) (c - 'A' + 'a') : c);
                inRun = false;
            } else if (!inRun) {
                out.append('-');
                inRun = true;
            }
        }
        return out.toString();
    }

    private static int hexVal(char c) {
        if (c >= '0' && c <= '9') {
            return c - '0';
        }
        if (c >= 'a' && c <= 'f') {
            return c - 'a' + 10;
        }
        if (c >= 'A' && c <= 'F') {
            return c - 'A' + 10;
        }
        return -1;
    }

    private static int escapeAt(String href, int i) {
        if (i + 2 >= href.length() || href.charAt(i) != '%') {
            return -1;
        }
        int h = hexVal(href.charAt(i + 1));
        int l = hexVal(href.charAt(i + 2));
        return (h < 0 || l < 0) ? -1 : h * 16 + l;
    }

    /** MarkdownTree.cpp's {@code sanitizeDropsLink}. */
    static boolean sanitizeDropsLink(String href) {
        StringBuilder decoded = new StringBuilder();
        int i = 0;
        while (i < href.length()) {
            if (href.charAt(i) != '%') {
                decoded.append(href.charAt(i++));
                continue;
            }
            int b = escapeAt(href, i);
            if (b < 0) {
                return true;
            }
            i += 3;
            if (b < 0x80) {
                decoded.append((char) b);
                continue;
            }
            int n = (b & 0xE0) == 0xC0 ? 2 : (b & 0xF0) == 0xE0 ? 3 : (b & 0xF8) == 0xF0 ? 4 : 0;
            if (n == 0) {
                return true;
            }
            int cp = b & (n == 2 ? 0x1F : n == 3 ? 0x0F : 0x07);
            for (int k = 1; k < n; k++) {
                int c = escapeAt(href, i);
                if (c < 0 || (c & 0xC0) != 0x80) {
                    return true;
                }
                cp = (cp << 6) | (c & 0x3F);
                i += 3;
            }
            int minimum = n == 2 ? 0x80 : n == 3 ? 0x800 : 0x10000;
            if (cp < minimum || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
                return true;
            }
        }
        StringBuilder prot = new StringBuilder();
        for (int k = 0; k < decoded.length(); k++) {
            char c = decoded.charAt(k);
            if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == ':') {
                prot.append(c);
            } else if (c >= 'A' && c <= 'Z') {
                prot.append((char) (c - 'A' + 'a'));
            }
        }
        String p = prot.toString();
        return p.startsWith("javascript:") || p.startsWith("vbscript:") || p.startsWith("data:");
    }
}
