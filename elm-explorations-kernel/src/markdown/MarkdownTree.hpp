//===- MarkdownTree.hpp - Markdown to a plain C++ node tree (md4c) ----------===//
//
// The parse half of `Elm.Kernel.Markdown.toHtml` (MarkdownExports.cpp): md4c parses the markdown and
// `renderMarkdown` turns its callbacks into a plain C++ tree of elements and text, with no heap access, so it
// can be unit-tested on its own (test/kernel/MarkdownTreeTest.cpp). The tree follows the shapes of `marked`
// 0.3, the parser inside elm-explorations/markdown's JavaScript kernel, so that, where CommonMark and marked
// agree, `Html.Dom.htmlToString` of the node built from it prints marked's text
// (plans/eco-0.3.0-elm-explorations-07-markdown-kernel.md, M2 and M3; the table there is the specification).
//
// The JVM twin, eco.kernel.explorations.markdown.Markdown (commonmark-java), implements the same
// specification over commonmark-java's syntax tree; both backends must build the same tree for every input
// (JVM_KERN_002).
//
//===----------------------------------------------------------------------===//

#ifndef ECO_EXPLORATIONS_MARKDOWN_TREE_HPP
#define ECO_EXPLORATIONS_MARKDOWN_TREE_HPP

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Eco::Markdown {

/// The options of `Markdown.Options` that change the output (`defaultHighlighting` changes nothing: M5).
struct MdOptions {
    bool gfm = true;          ///< `githubFlavored = Just _`: strikethrough.
    bool tables = false;      ///< `githubFlavored = Just { tables = True }`: GFM tables.
    bool breaks = false;      ///< `githubFlavored = Just { breaks = True }`: a soft break is a `br`.
    bool sanitize = true;     ///< marked's `sanitize`: the link protocol test, HTML blocks as paragraphs.
    bool smartypants = false; ///< marked's seven typographic replacements on plain text.
};

/// One node of the result: an element (tag, attributes in order, children) or a text (UTF-8).
struct MdNode {
    enum Kind { Element, Text } kind = Element;
    std::string tag;
    std::vector<std::pair<std::string, std::string>> attrs;
    std::string text;
    std::vector<MdNode> kids;

    // Construction state, meaningless in a finished tree: a text node that is plain text (smartypants
    // applies to it), and a paragraph made from an HTML block under `sanitize` (whose trailing newlines are
    // decided when its container closes).
    bool plain = false;
    bool htmlPara = false;
};

/// Parses `utf8` as CommonMark (with GFM strikethrough and tables as `options` says) and returns an element
/// with an empty tag whose children are the rendered blocks: the children of the `div` the kernel returns.
/// Adjacent texts are merged. The walk keeps an explicit stack: C++ depth does not grow with the document.
MdNode renderMarkdown(std::string_view utf8, const MdOptions& options);

/// marked's `smartypants` on one run of plain text (UTF-8): `---` to an em dash, `--` to an en dash, an
/// opening `'` (at the start or after `-`, an em dash, `/`, `(`, `[`, `{`, `"` or white space) to a left
/// single quote, any other `'` to a right single quote, an opening `"` (at the start or after `-`, an em
/// dash, `/`, `(`, `[`, `{`, a left single quote or white space) to a left double quote, any other `"` to a
/// right double quote, and `...` to an ellipsis, in that order.
std::string smartypants(std::string_view text);

/// The `id` of a heading whose text is `plain` (UTF-8): ASCII letters lower-cased, every run of characters
/// other than ASCII letters, digits and `_` replaced by one `-`.
std::string headingSlug(std::string_view plain);

/// Whether marked's `sanitize` drops a link to `href`: it percent-decodes the href as `decodeURIComponent`
/// does (a malformed escape drops the link), keeps only ASCII letters, digits, `_` and `:`, lower-cases it,
/// and drops it when it starts with `javascript:`, `vbscript:` or `data:`.
bool sanitizeDropsLink(std::string_view href);

/// A debug form of `node` for tests: elements as `<tag a="v">kids</tag>` and texts as they are, with no
/// escaping and no void elements (`<br></br>`).
std::string debugString(const MdNode& node);

} // namespace Eco::Markdown

#endif // ECO_EXPLORATIONS_MARKDOWN_TREE_HPP
