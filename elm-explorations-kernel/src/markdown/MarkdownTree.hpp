//===- MarkdownTree.hpp - Markdown to a plain C++ node tree (md4c) ----------===//
//
// `Elm.Kernel.Markdown.toHtml` has to turn markdown into the nodes that elm-explorations/markdown shows in a
// browser. This component does the part of that work that needs no Elm values: it turns markdown into a plain
// C++ tree of elements and texts, without touching the Elm heap, so it can be tested on its own.
//
// Two parsers matter here. The package's JavaScript kernel uses `marked` 0.3, and its output decides the shape
// of the tree: which elements stand for a construct, which attributes they have, and where a newline text
// follows a block. The parser used here is md4c, which reads CommonMark, so CommonMark decides what the
// constructs are. Where the two parsers agree, the HTML printed from the tree is meant to be marked's text.
//
// The main deliberate exceptions are these. Raw HTML in the markdown becomes text and never markup. Entities are
// decoded. A heading's `id` and an image's `alt` are made from plain text, without the markdown inside them. A bare
// URL is not made into a link. A table without body rows has no row in its `tbody`, where marked writes one.
//
// The JVM backend has a twin of this component, `eco.kernel.explorations.markdown.Markdown`, which walks the
// syntax tree of commonmark-java. Both must build the same tree for every input, so a change to one needs the
// same change in the other.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_EXPLORATIONS_MARKDOWN_TREE_HPP
#define ECO_EXPLORATIONS_MARKDOWN_TREE_HPP

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Eco::Markdown {

/// The options of Elm's `Markdown.Options` that change the tree. The remaining one, `defaultHighlighting`,
/// has no effect and is left out.
struct MdOptions {
    bool gfm = true;          ///< `githubFlavored` is a `Just`: `~~text~~` is struck through.
    bool tables = false;      ///< GitHub tables. Has an effect only together with `gfm`.
    bool breaks = false;      ///< A soft line break is a `br` and not a newline, with or without `gfm`.
    /// Leaves out each link that `sanitizeDropsLink` refuses, its text included, and makes each HTML block a
    /// paragraph in which the tags are text. Inline markdown in the block is rendered only if the block, with its
    /// tags read as text, is a single paragraph. An image's address is not tested.
    bool sanitize = true;
    /// Applies `smartypants` to text, but not to code, inline HTML, or an HTML block without `sanitize`.
    bool smartypants = false;
};

/// One node of a rendered document: an element, with a tag, attributes and children, or a text.
///
/// A node holds its children by value, so copying or destroying a tree recurses as deep as the tree is nested.
struct MdNode {
    /// Which of the two the node is.
    enum Kind { Element, Text } kind = Element;
    std::string tag; ///< Empty on a text, and on the element that `renderMarkdown` returns.
    std::vector<std::pair<std::string, std::string>> attrs; ///< Names and values, in the order they are to be written.
    std::string text; ///< The characters of a text, not escaped for HTML. Empty on an element.
    std::vector<MdNode> kids;

    // Used while a tree is built. Both are false throughout the tree `renderMarkdown` returns.

    /// `smartypants` applies to the text if that option is on.
    bool plain = false;
    /// The element is a paragraph made from an HTML block under `sanitize`. Its trailing newlines are added when
    /// the block that contains it ends.
    bool htmlPara = false;
};

/// Parses `utf8` as CommonMark, with the extensions `options` turns on, and returns an element with an empty tag
/// whose children are the rendered blocks. No two texts in the tree are next to each other.
///
/// Each NUL is read as U+FFFD, the replacement character. If the parser fails, as it does when it runs out of memory,
/// the returned element has no children. `utf8` must be shorter than 4 GiB once each NUL is replaced by the three
/// bytes of U+FFFD, because the parser counts bytes in an `unsigned`; this is not checked.
MdNode renderMarkdown(std::string_view utf8, const MdOptions& options);

/// Returns `text` (UTF-8) with its ASCII quotes, dashes and dots replaced by typographic ones, as marked's
/// `smartypants` option does.
///
/// The replacements are made one after another, each on the result of the one before:
/// 1. `---` becomes an em dash.
/// 2. `--` becomes an en dash.
/// 3. An opening `'` becomes a left single quote. It is opening at the start of `text`, or after white space, `-`,
///    an em dash, `/`, `(`, `[`, `{` or `"`.
/// 4. Any other `'` becomes a right single quote.
/// 5. An opening `"` becomes a left double quote. It is opening at the start of `text`, or after white space, `-`,
///    an em dash, `/`, `(`, `[`, `{` or a left single quote.
/// 6. Any other `"` becomes a right double quote.
/// 7. `...` becomes an ellipsis.
std::string smartypants(std::string_view text);

/// Returns the `id` of a heading whose text is `plain` (UTF-8): its ASCII letters are lower-cased, and each run of
/// characters other than ASCII letters, digits and `_` is replaced by one `-`.
std::string headingSlug(std::string_view plain);

/// Returns whether a link to `href` is left out under marked's `sanitize` option.
///
/// It is if a percent escape in `href` is one that JavaScript's `decodeURIComponent` rejects. Otherwise `href` is
/// decoded, everything but ASCII letters, digits, `_` and `:` is removed, and the link is left out if the rest
/// starts with `javascript:`, `vbscript:` or `data:` in any case. Because of the removal, `/javascript:x` is left
/// out too.
bool sanitizeDropsLink(std::string_view href);

/// Returns the tree under `node` as text, for comparing trees in tests. An element is written as
/// `<tag a="v">children</tag>`, even one that has no end tag in HTML, such as `br`. An element with an empty tag is
/// written as its children alone. Nothing is escaped.
std::string debugString(const MdNode& node);

} // namespace Eco::Markdown

#endif // ECO_EXPLORATIONS_MARKDOWN_TREE_HPP
