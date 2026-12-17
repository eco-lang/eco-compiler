//===- MarkdownTree.cpp - Markdown to a plain C++ node tree (md4c) ----------===//
//
// md4c reports a document as nested enter/leave callbacks for blocks and spans, and text callbacks for
// their contents. `Builder` keeps an explicit stack of open frames, one per open block or span; leaving a
// block pops its frame, finishes the element (merging adjacent texts, applying smartypants) and appends it to
// the frame below, followed by the newline text marked writes after that block. The table of
// plans/eco-0.3.0-elm-explorations-07-markdown-kernel.md (M2) is the specification, and
// eco.kernel.explorations.markdown.Markdown (the JVM twin, over commonmark-java) implements the same one.
//
// md4c is called with MD_FLAG_STRIKETHROUGH under `githubFlavored` and MD_FLAG_TABLES under its `tables`,
// and nothing else: no permissive autolinks (M4), raw HTML recognised (never MD_FLAG_NOHTML), so that it
// recognises what commonmark-java recognises; raw HTML is printed as escaped text.
//
//===----------------------------------------------------------------------===//

#include "markdown/MarkdownTree.hpp"

// entity.h declares entity_lookup without extern "C" (md4c.h has its own guard).
extern "C" {
#include "entity.h"
}
#include "md4c.h"

#include <cstdint>
#include <cstring>

namespace Eco::Markdown {

namespace {

// ---------------------------------------------------------------------------------------------------
// UTF-8 helpers
// ---------------------------------------------------------------------------------------------------

/// Appends the UTF-8 form of `cp` to `out`.
void putUtf8(std::string& out, uint32_t cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

constexpr const char* kReplacement = "\xEF\xBF\xBD"; // U+FFFD

/// The code point that ends just before byte `i` of `s` (i > 0), decoded leniently: a malformed
/// sequence gives its last byte.
uint32_t prevCodePoint(std::string_view s, size_t i) {
    size_t j = i - 1;
    unsigned char last = static_cast<unsigned char>(s[j]);
    if (last < 0x80) return last;
    size_t back = 0;
    while (j > 0 && back < 3 && (static_cast<unsigned char>(s[j]) & 0xC0) == 0x80) {
        --j;
        ++back;
    }
    unsigned char lead = static_cast<unsigned char>(s[j]);
    size_t len = (lead & 0xE0) == 0xC0 ? 2 : (lead & 0xF0) == 0xE0 ? 3 : (lead & 0xF8) == 0xF0 ? 4 : 0;
    if (len != back + 1) return last;
    uint32_t cp = lead & (len == 2 ? 0x1F : len == 3 ? 0x0F : 0x07);
    for (size_t k = j + 1; k < i; ++k) cp = (cp << 6) | (static_cast<unsigned char>(s[k]) & 0x3F);
    return cp;
}

/// JavaScript's `\s`.
bool isJsSpace(uint32_t c) {
    return c == ' ' || (c >= 0x09 && c <= 0x0D) || c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) ||
           c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000 || c == 0xFEFF;
}

/// Replaces every non-overlapping `from` (left to right) by `to`.
std::string replaceAll(std::string_view s, std::string_view from, std::string_view to) {
    std::string out;
    out.reserve(s.size());
    size_t i = 0;
    while (i < s.size()) {
        if (s.compare(i, from.size(), from) == 0) {
            out += to;
            i += from.size();
        } else {
            out += s[i++];
        }
    }
    return out;
}

/// Replaces each `q` that is opening (at the start, or after a code point `opens` accepts, both judged on
/// `s` as given) by `to`.
template <class Opens>
std::string replaceOpening(std::string_view s, char q, std::string_view to, Opens opens) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == q && (i == 0 || opens(prevCodePoint(s, i)))) {
            out += to;
        } else {
            out += s[i];
        }
    }
    return out;
}

// ---------------------------------------------------------------------------------------------------
// Tree helpers
// ---------------------------------------------------------------------------------------------------

MdNode element(std::string tag) {
    MdNode n;
    n.kind = MdNode::Element;
    n.tag = std::move(tag);
    return n;
}

MdNode textNode(std::string s, bool plain) {
    MdNode n;
    n.kind = MdNode::Text;
    n.text = std::move(s);
    n.plain = plain;
    return n;
}

/// `s` with every NUL replaced by U+FFFD.
std::string withoutNul(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c == '\0') out += kReplacement;
        else out += c;
    }
    return out;
}

/// Removes the spaces and tabs at the end of `n`'s trailing texts (md4c's rule at a line's end, which
/// commonmark-java applies to spaces only): before a line break, and at the end of a paragraph, heading or
/// table cell.
void stripTrailingBlanks(MdNode& n) {
    while (!n.kids.empty() && n.kids.back().kind == MdNode::Text) {
        std::string& t = n.kids.back().text;
        while (!t.empty() && (t.back() == ' ' || t.back() == '\t')) t.pop_back();
        if (!t.empty()) return;
        n.kids.pop_back();
    }
}

void addText(MdNode& parent, std::string s, bool plain) {
    if (s.empty()) return;
    parent.kids.push_back(textNode(std::move(s), plain));
}

/// Appends `s` to `parent`'s children, to its last child when that is a text.
void appendTextMerged(MdNode& parent, const std::string& s) {
    if (s.empty()) return;
    if (!parent.kids.empty() && parent.kids.back().kind == MdNode::Text) {
        parent.kids.back().text += s;
    } else {
        parent.kids.push_back(textNode(s, false));
    }
}

/// The texts of `n`'s subtree, concatenated in document order (iterative).
std::string collectText(const MdNode& n) {
    std::string out;
    std::vector<std::pair<const MdNode*, size_t>> stack{{&n, 0}};
    while (!stack.empty()) {
        auto& [node, next] = stack.back();
        if (node->kind == MdNode::Text) {
            out += node->text;
            stack.pop_back();
            continue;
        }
        if (next == node->kids.size()) {
            stack.pop_back();
            continue;
        }
        const MdNode* kid = &node->kids[next++];
        stack.emplace_back(kid, 0);
    }
    return out;
}

/// Decodes one md4c entity (`&name;`, `&#123;` or `&#x7B;`) to UTF-8; an unknown name stays as written.
std::string decodeEntity(std::string_view e) {
    std::string out;
    if (e.size() >= 3 && e[1] == '#') {
        uint32_t cp = 0;
        bool hex = e[2] == 'x' || e[2] == 'X';
        for (size_t i = hex ? 3 : 2; i + 1 < e.size(); ++i) {
            char c = e[i];
            uint32_t d = (c >= '0' && c <= '9') ? uint32_t(c - '0')
                       : (c >= 'a' && c <= 'f') ? uint32_t(c - 'a' + 10)
                       : (c >= 'A' && c <= 'F') ? uint32_t(c - 'A' + 10) : 0;
            cp = cp * (hex ? 16 : 10) + d;
            if (cp > 0x10FFFF) cp = 0x110000; // saturate; replaced below
        }
        if (cp == 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
            out = kReplacement;
        } else {
            putUtf8(out, cp);
        }
        return out;
    }
    const ENTITY* ent = entity_lookup(e.data(), e.size());
    if (ent == nullptr) return std::string(e);
    putUtf8(out, ent->codepoints[0]);
    if (ent->codepoints[1] != 0) putUtf8(out, ent->codepoints[1]);
    return out;
}

/// The text of an md4c attribute (href, title, src, the code block's lang), entities decoded.
std::string attrText(const MD_ATTRIBUTE& a) {
    std::string out;
    if (a.size == 0 || a.substr_offsets == nullptr) return out;
    for (size_t i = 0; a.substr_offsets[i] < a.size; ++i) {
        std::string_view piece(a.text + a.substr_offsets[i], a.substr_offsets[i + 1] - a.substr_offsets[i]);
        switch (a.substr_types[i]) {
            case MD_TEXT_ENTITY: out += decodeEntity(piece); break;
            case MD_TEXT_NULLCHAR: out += kReplacement; break;
            default: out += withoutNul(piece); break;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------------------------------
// The builder
// ---------------------------------------------------------------------------------------------------

enum class FrameKind {
    Doc,        // the document
    Container,  // blockquote, ul, ol, li: blocks inside, trailing newlines of HTML paragraphs decided here
    Block,      // p, h1-h6, hr, table and its parts
    Code,       // a code block: the text is collected raw
    Html,       // an HTML block: the text is collected raw
    Span,       // em, strong, code, del
    Link,       // a
    Image,      // img: the children become the alt text
    Splice,     // a construct no flag enables: its children go to its parent
};

struct Frame {
    FrameKind kind;
    MdNode node;
    std::string raw;   // Code, Html: the collected text
    std::string lang;  // Code: the first word of the info string
    bool fenced = false;
    bool drop = false; // Link: dropped by `sanitize`
    std::string src, title; // Image
};

struct Builder {
    const MdOptions& opt;
    std::string_view input;
    std::vector<Frame> stack;
    MdNode root;

    Builder(const MdOptions& o, std::string_view in) : opt(o), input(in) {}

    MdNode& top() { return stack.back().node; }

    void push(FrameKind k, MdNode n) {
        Frame f;
        f.kind = k;
        f.node = std::move(n);
        stack.push_back(std::move(f));
    }

    Frame pop() {
        Frame f = std::move(stack.back());
        stack.pop_back();
        return f;
    }

    std::string smarty(const std::string& run) const { return opt.smartypants ? smartypants(run) : run; }

    /// Merges each sequence of adjacent texts of `n`'s children into one, applying smartypants to each run
    /// of plain texts inside it, and drops empty texts.
    void finish(MdNode& n) const {
        std::vector<MdNode> out;
        out.reserve(n.kids.size());
        size_t i = 0;
        while (i < n.kids.size()) {
            if (n.kids[i].kind == MdNode::Element) {
                out.push_back(std::move(n.kids[i++]));
                continue;
            }
            std::string merged, run;
            while (i < n.kids.size() && n.kids[i].kind == MdNode::Text) {
                if (n.kids[i].plain) {
                    run += n.kids[i].text;
                } else {
                    merged += smarty(run);
                    run.clear();
                    merged += n.kids[i].text;
                }
                ++i;
            }
            merged += smarty(run);
            if (!merged.empty()) out.push_back(textNode(std::move(merged), false));
        }
        n.kids = std::move(out);
    }

    /// `finish`, then the trailing newlines of each paragraph made from an HTML block: `\n\n` when another
    /// element follows it in the container (marked keeps the blank line that ends the block); else, at the
    /// document's end, `\n` when the input ends with a newline; else none.
    void finishContainer(MdNode& n, bool isDoc) const {
        finish(n);
        for (size_t k = 0; k < n.kids.size(); ++k) {
            MdNode& kid = n.kids[k];
            if (kid.kind != MdNode::Element || !kid.htmlPara) continue;
            kid.htmlPara = false;
            bool followed = false;
            for (size_t j = k + 1; j < n.kids.size() && !followed; ++j) {
                followed = n.kids[j].kind == MdNode::Element;
            }
            if (followed) {
                appendTextMerged(kid, "\n\n");
            } else if (isDoc && !input.empty() && input.back() == '\n') {
                appendTextMerged(kid, "\n");
            }
        }
    }

    /// Appends `n` to the frame below, then `nl` (marked's newline after the block) when not empty.
    void emit(MdNode n, const char* nl) {
        MdNode& parent = top();
        parent.kids.push_back(std::move(n));
        if (nl != nullptr && *nl != '\0') parent.kids.push_back(textNode(nl, false));
    }

    // ---- blocks --------------------------------------------------------------------------------------

    void enterBlock(MD_BLOCKTYPE type, void* detail) {
        // In a tight list item md4c reports no paragraph: the item's inline text ends where its next block
        // starts, and loses its trailing blanks there as a paragraph would.
        if (!stack.empty() && stack.back().kind == FrameKind::Container) stripTrailingBlanks(top());
        switch (type) {
            case MD_BLOCK_DOC: push(FrameKind::Doc, element("")); break;
            case MD_BLOCK_QUOTE: openWithNewline(FrameKind::Container, "blockquote"); break;
            case MD_BLOCK_UL: openWithNewline(FrameKind::Container, "ul"); break;
            case MD_BLOCK_OL: openWithNewline(FrameKind::Container, "ol"); break;
            case MD_BLOCK_LI: push(FrameKind::Container, element("li")); break;
            case MD_BLOCK_HR: push(FrameKind::Block, element("hr")); break;
            case MD_BLOCK_H: {
                unsigned level = static_cast<MD_BLOCK_H_DETAIL*>(detail)->level;
                push(FrameKind::Block, element("h" + std::to_string(level)));
                break;
            }
            case MD_BLOCK_CODE: {
                auto* d = static_cast<MD_BLOCK_CODE_DETAIL*>(detail);
                push(FrameKind::Code, element("pre"));
                stack.back().fenced = d->fence_char != 0;
                stack.back().lang = attrText(d->lang);
                break;
            }
            case MD_BLOCK_HTML: push(FrameKind::Html, element("")); break;
            case MD_BLOCK_P: push(FrameKind::Block, element("p")); break;
            case MD_BLOCK_TABLE: openWithNewline(FrameKind::Block, "table"); break;
            case MD_BLOCK_THEAD: openWithNewline(FrameKind::Block, "thead"); break;
            case MD_BLOCK_TBODY: openWithNewline(FrameKind::Block, "tbody"); break;
            case MD_BLOCK_TR: openWithNewline(FrameKind::Block, "tr"); break;
            case MD_BLOCK_TH:
            case MD_BLOCK_TD: {
                MdNode cell = element(type == MD_BLOCK_TH ? "th" : "td");
                switch (static_cast<MD_BLOCK_TD_DETAIL*>(detail)->align) {
                    case MD_ALIGN_LEFT: cell.attrs.emplace_back("style", "text-align:left"); break;
                    case MD_ALIGN_CENTER: cell.attrs.emplace_back("style", "text-align:center"); break;
                    case MD_ALIGN_RIGHT: cell.attrs.emplace_back("style", "text-align:right"); break;
                    default: break;
                }
                push(FrameKind::Block, std::move(cell));
                break;
            }
            default: push(FrameKind::Splice, element("")); break;
        }
    }

    void openWithNewline(FrameKind k, const char* tag) {
        MdNode n = element(tag);
        n.kids.push_back(textNode("\n", false));
        push(k, std::move(n));
    }

    void leaveBlock(MD_BLOCKTYPE type) {
        Frame f = pop();
        MdNode& n = f.node;
        switch (type) {
            case MD_BLOCK_DOC:
                finishContainer(n, true);
                root = std::move(n);
                return;
            case MD_BLOCK_QUOTE:
            case MD_BLOCK_UL:
            case MD_BLOCK_OL:
            case MD_BLOCK_LI:
                stripTrailingBlanks(n);
                finishContainer(n, false);
                emit(std::move(n), "\n");
                return;
            case MD_BLOCK_H:
                stripTrailingBlanks(n);
                finish(n);
                n.attrs.emplace_back("id", headingSlug(collectText(n)));
                emit(std::move(n), "\n");
                return;
            case MD_BLOCK_CODE: leaveCode(f); return;
            case MD_BLOCK_HTML: leaveHtml(f); return;
            case MD_BLOCK_TABLE: {
                finish(n);
                bool hasBody = false;
                for (const MdNode& k : n.kids) hasBody = hasBody || (k.kind == MdNode::Element && k.tag == "tbody");
                if (!hasBody) {
                    MdNode body = element("tbody");
                    body.kids.push_back(textNode("\n", false));
                    n.kids.push_back(std::move(body));
                    n.kids.push_back(textNode("\n", false));
                }
                emit(std::move(n), "\n");
                return;
            }
            case MD_BLOCK_P:
            case MD_BLOCK_TH:
            case MD_BLOCK_TD:
                stripTrailingBlanks(n);
                finish(n);
                emit(std::move(n), "\n");
                return;
            case MD_BLOCK_HR:
            case MD_BLOCK_THEAD:
            case MD_BLOCK_TBODY:
            case MD_BLOCK_TR:
                finish(n);
                emit(std::move(n), "\n");
                return;
            default: splice(n); return;
        }
    }

    void splice(MdNode& n) {
        for (MdNode& k : n.kids) top().kids.push_back(std::move(k));
    }

    /// `pre [code [class = "lang-" ++ lang] [text]]`, then `\n` when there is a lang: marked's two shapes. The
    /// text is the code with one final newline (CommonMark's literal already ends with one unless empty).
    void leaveCode(Frame& f) {
        std::string text = std::move(f.raw);
        if (text.empty() || text.back() != '\n') text += '\n';
        MdNode code = element("code");
        if (!f.lang.empty()) code.attrs.emplace_back("class", "lang-" + f.lang);
        code.kids.push_back(textNode(std::move(text), false));
        MdNode pre = element("pre");
        pre.kids.push_back(std::move(code));
        emit(std::move(pre), f.lang.empty() ? "" : "\n");
    }

    /// An HTML block. Without `sanitize`: its text, escaped by the writer like any text (eco never emits raw
    /// markup). With it, as marked lexes it: a paragraph of the block's text parsed as inline markdown. The
    /// inline parse is a parse of the text with every `<` escaped (`\<`), so no HTML is recognised again; when
    /// that gives one paragraph its children are used, else the text as it is.
    void leaveHtml(Frame& f) {
        std::string literal = std::move(f.raw);
        while (!literal.empty() && literal.back() == '\n') literal.pop_back();
        if (!opt.sanitize) {
            MdNode& parent = top();
            addText(parent, std::move(literal), false);
            parent.kids.push_back(textNode("\n", false));
            return;
        }
        MdNode p = element("p");
        p.htmlPara = true;
        std::string escaped;
        escaped.reserve(literal.size() + 16);
        for (char c : literal) {
            if (c == '<') escaped += '\\';
            escaped += c;
        }
        MdNode sub = renderMarkdown(escaped, opt);
        MdNode* only = nullptr;
        size_t elements = 0;
        for (MdNode& k : sub.kids) {
            if (k.kind == MdNode::Element) {
                ++elements;
                only = &k;
            }
        }
        if (elements == 1 && only->tag == "p") {
            p.kids = std::move(only->kids);
        } else {
            addText(p, literal, true);
            finish(p);
        }
        emit(std::move(p), "\n");
    }

    // ---- spans ---------------------------------------------------------------------------------------

    void enterSpan(MD_SPANTYPE type, void* detail) {
        switch (type) {
            case MD_SPAN_EM: push(FrameKind::Span, element("em")); break;
            case MD_SPAN_STRONG: push(FrameKind::Span, element("strong")); break;
            case MD_SPAN_CODE: push(FrameKind::Span, element("code")); break;
            case MD_SPAN_DEL: push(FrameKind::Span, element("del")); break;
            case MD_SPAN_A: {
                auto* d = static_cast<MD_SPAN_A_DETAIL*>(detail);
                MdNode a = element("a");
                std::string href = attrText(d->href);
                std::string title = attrText(d->title);
                bool drop = opt.sanitize && sanitizeDropsLink(href);
                a.attrs.emplace_back("href", std::move(href));
                if (!title.empty()) a.attrs.emplace_back("title", std::move(title));
                push(FrameKind::Link, std::move(a));
                stack.back().drop = drop;
                break;
            }
            case MD_SPAN_IMG: {
                auto* d = static_cast<MD_SPAN_IMG_DETAIL*>(detail);
                push(FrameKind::Image, element("img"));
                stack.back().src = attrText(d->src);
                stack.back().title = attrText(d->title);
                break;
            }
            default: push(FrameKind::Splice, element("")); break;
        }
    }

    void leaveSpan(MD_SPANTYPE) {
        Frame f = pop();
        MdNode& n = f.node;
        finish(n);
        switch (f.kind) {
            case FrameKind::Link:
                if (!f.drop) emit(std::move(n), nullptr);
                return;
            case FrameKind::Image: {
                std::string alt = collectText(n);
                n.kids.clear();
                n.attrs.emplace_back("src", std::move(f.src));
                n.attrs.emplace_back("alt", std::move(alt));
                if (!f.title.empty()) n.attrs.emplace_back("title", std::move(f.title));
                emit(std::move(n), nullptr);
                return;
            }
            case FrameKind::Splice: splice(n); return;
            default: emit(std::move(n), nullptr); return;
        }
    }

    // ---- text ----------------------------------------------------------------------------------------

    /// md4c reports a NUL as MD_TEXT_NULLCHAR, but inside a code or HTML block the next chunk holds the NUL
    /// again, and a code span's text holds it raw: so a NULLCHAR is used only outside those blocks, and every
    /// raw NUL becomes U+FFFD (commonmark-java replaces NULs in its input).
    void text(MD_TEXTTYPE type, std::string_view s) {
        Frame& f = stack.back();
        if (f.kind == FrameKind::Code || f.kind == FrameKind::Html) {
            if (type != MD_TEXT_NULLCHAR) f.raw += withoutNul(s);
            return;
        }
        MdNode& n = f.node;
        switch (type) {
            case MD_TEXT_NORMAL: addText(n, withoutNul(s), true); break;
            case MD_TEXT_NULLCHAR: addText(n, kReplacement, true); break;
            case MD_TEXT_BR:
                stripTrailingBlanks(n);
                n.kids.push_back(element("br"));
                break;
            case MD_TEXT_SOFTBR:
                stripTrailingBlanks(n);
                if (opt.breaks) n.kids.push_back(element("br"));
                else addText(n, "\n", true);
                break;
            case MD_TEXT_ENTITY: addText(n, decodeEntity(s), true); break;
            default: addText(n, withoutNul(s), false); break; // code span text, inline HTML
        }
    }
};

int cbEnterBlock(MD_BLOCKTYPE t, void* d, void* u) { static_cast<Builder*>(u)->enterBlock(t, d); return 0; }
int cbLeaveBlock(MD_BLOCKTYPE t, void*, void* u) { static_cast<Builder*>(u)->leaveBlock(t); return 0; }
int cbEnterSpan(MD_SPANTYPE t, void* d, void* u) { static_cast<Builder*>(u)->enterSpan(t, d); return 0; }
int cbLeaveSpan(MD_SPANTYPE t, void*, void* u) { static_cast<Builder*>(u)->leaveSpan(t); return 0; }
int cbText(MD_TEXTTYPE t, const MD_CHAR* s, MD_SIZE n, void* u) {
    static_cast<Builder*>(u)->text(t, std::string_view(s, n));
    return 0;
}

} // namespace

MdNode renderMarkdown(std::string_view input, const MdOptions& options) {
    // CommonMark replaces NUL by U+FFFD; done here, before md4c, whose marks treat a raw NUL as neither
    // white space nor punctuation (commonmark-java replaces it in its input too).
    std::string replaced;
    std::string_view utf8 = input;
    if (input.find('\0') != std::string_view::npos) {
        replaced = withoutNul(input);
        utf8 = replaced;
    }
    Builder b(options, utf8);
    MD_PARSER parser;
    std::memset(&parser, 0, sizeof parser);
    parser.abi_version = 0;
    parser.flags = MD_DIALECT_COMMONMARK;
    if (options.gfm) parser.flags |= MD_FLAG_STRIKETHROUGH;
    if (options.gfm && options.tables) parser.flags |= MD_FLAG_TABLES;
    parser.enter_block = cbEnterBlock;
    parser.leave_block = cbLeaveBlock;
    parser.enter_span = cbEnterSpan;
    parser.leave_span = cbLeaveSpan;
    parser.text = cbText;
    // md4c fails only when it cannot allocate; the document is then whatever was finished, which is
    // nothing when the failure came before the document closed.
    if (md_parse(utf8.data(), static_cast<MD_SIZE>(utf8.size()), &parser, &b) != 0 || !b.stack.empty()) {
        return element("");
    }
    return std::move(b.root);
}

std::string smartypants(std::string_view text) {
    auto opensSingle = [](uint32_t c) {
        return c == '-' || c == 0x2014 || c == '/' || c == '(' || c == '[' || c == '{' || c == '"' || isJsSpace(c);
    };
    auto opensDouble = [](uint32_t c) {
        return c == '-' || c == 0x2014 || c == '/' || c == '(' || c == '[' || c == '{' || c == 0x2018 ||
               isJsSpace(c);
    };
    std::string s = replaceAll(text, "---", "\xE2\x80\x94");
    s = replaceAll(s, "--", "\xE2\x80\x93");
    s = replaceOpening(s, '\'', "\xE2\x80\x98", opensSingle);
    s = replaceAll(s, "'", "\xE2\x80\x99");
    s = replaceOpening(s, '"', "\xE2\x80\x9C", opensDouble);
    s = replaceAll(s, "\"", "\xE2\x80\x9D");
    return replaceAll(s, "...", "\xE2\x80\xA6");
}

std::string headingSlug(std::string_view plain) {
    std::string out;
    bool inRun = false;
    for (char ch : plain) {
        unsigned char c = static_cast<unsigned char>(ch);
        bool word = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
        if (word) {
            out += static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
            inRun = false;
        } else if ((c & 0xC0) == 0x80 && inRun) {
            // a continuation byte of the code point that opened the run
        } else if (!inRun) {
            out += '-';
            inRun = true;
        }
    }
    return out;
}

bool sanitizeDropsLink(std::string_view href) {
    auto hexVal = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    // decodeURIComponent: a malformed escape is a URIError, which makes marked drop the link. Decoded
    // non-ASCII code points are not kept: the next step removes them anyway.
    auto escapeAt = [&](size_t i) -> int {
        if (i + 2 >= href.size() || href[i] != '%') return -1;
        int h = hexVal(href[i + 1]), l = hexVal(href[i + 2]);
        return (h < 0 || l < 0) ? -1 : h * 16 + l;
    };
    std::string decoded;
    size_t i = 0;
    while (i < href.size()) {
        if (href[i] != '%') {
            decoded += href[i++];
            continue;
        }
        int b = escapeAt(i);
        if (b < 0) return true;
        i += 3;
        if (b < 0x80) {
            decoded += static_cast<char>(b);
            continue;
        }
        int n = (b & 0xE0) == 0xC0 ? 2 : (b & 0xF0) == 0xE0 ? 3 : (b & 0xF8) == 0xF0 ? 4 : 0;
        if (n == 0) return true;
        uint32_t cp = static_cast<uint32_t>(b & (n == 2 ? 0x1F : n == 3 ? 0x0F : 0x07));
        for (int k = 1; k < n; ++k) {
            int c = escapeAt(i);
            if (c < 0 || (c & 0xC0) != 0x80) return true;
            cp = (cp << 6) | static_cast<uint32_t>(c & 0x3F);
            i += 3;
        }
        const uint32_t minimum = n == 2 ? 0x80 : n == 3 ? 0x800 : 0x10000;
        if (cp < minimum || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return true;
    }
    std::string prot;
    for (char ch : decoded) {
        unsigned char c = static_cast<unsigned char>(ch);
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == ':') prot += ch;
        else if (c >= 'A' && c <= 'Z') prot += static_cast<char>(c - 'A' + 'a');
    }
    auto starts = [&](const char* p) { return prot.compare(0, std::strlen(p), p) == 0; };
    return starts("javascript:") || starts("vbscript:") || starts("data:");
}

std::string debugString(const MdNode& node) {
    std::string out;
    // An explicit stack of (node, next child); a closing tag is written when a node's children are done.
    std::vector<std::pair<const MdNode*, size_t>> stack{{&node, 0}};
    while (!stack.empty()) {
        auto& [n, next] = stack.back();
        if (n->kind == MdNode::Text) {
            out += n->text;
            stack.pop_back();
            continue;
        }
        if (next == 0 && !n->tag.empty()) {
            out += '<';
            out += n->tag;
            for (const auto& [k, v] : n->attrs) out += " " + k + "=\"" + v + "\"";
            out += '>';
        }
        if (next == n->kids.size()) {
            if (!n->tag.empty()) out += "</" + n->tag + ">";
            stack.pop_back();
            continue;
        }
        const MdNode* kid = &n->kids[next++];
        stack.emplace_back(kid, 0);
    }
    return out;
}

} // namespace Eco::Markdown
