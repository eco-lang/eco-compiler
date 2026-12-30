// Tests of the native kernel behind elm-explorations/markdown's `Markdown.toHtmlWith`.
//
// The kernel parses markdown with md4c, a CommonMark parser, but is meant to give the elements and newlines that
// marked 0.3, the parser inside the package's JavaScript kernel, would give. `MarkdownTree.hpp` names the main
// deliberate differences. No type or assertion in the kernel states that output, so a change to the tree builder, or a
// new version of md4c, can alter it without an error in the kernel. The expected texts are written out here. marked
// itself is not run.
//
// The kernel works in two steps, and the tests follow them. `renderMarkdown` turns markdown into a tree of C++
// objects without the Elm heap. Its trees are compared as `debugString` text, which escapes nothing and writes an end
// tag even for `br` and `img`. `Elm_Kernel_Markdown_toHtml` also copies the tree to the Elm heap as virtual-dom nodes.
// Its results are compared as the text of `writeHtml`, which escapes text and attribute values. The heap tests start
// from a fresh heap with the smallest nursery that `scaledHeapConfig` gives.
//
// What the tests establish:
// - `test_m2_table`: the tree of each input in `kCases`, under the options listed with it.
// - `test_smartypants`: the result of `smartypants` for nine strings.
// - `test_slug_and_sanitize`: `headingSlug` for three texts, and whether `sanitizeDropsLink` refuses each of seven
//   addresses.
// - `test_heap_copy`: the HTML of a small document with the caller's `class` attribute on the outer `div`, and of a
//   paragraph with `githubFlavored = Nothing` and no attributes.
// - `test_heap_copy_under_gc`: the HTML of 4000 paragraphs, copied while minor collections run.
//
// Among what is not tested: that raw HTML becomes text, except for inline HTML with `sanitize` on (`debugString`
// writes a text `<b>` and an element `b` alike, and the heap tests have no other raw HTML), a `Just` in
// `defaultHighlighting`, `breaks` through the Elm options record, a parse that fails, and very deep nesting.

#include "MarkdownTreeTest.hpp"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/Heap.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../runtime/src/allocator/KernelMaybe.hpp"
#include "../../runtime/src/allocator/RootedSlots.hpp"
#include "../../elm-kernel/src/ExportHelpers.hpp"
#include "../../elm-kernel/src/KernelExports.h"
#include "../../elm-kernel/src/virtual-dom/HtmlWriter.hpp"
#include "../../elm-explorations-kernel/src/ExplorationsKernelExports.h"
#include "../../elm-explorations-kernel/src/markdown/MarkdownTree.hpp"
#include "../allocator/TestHelpers.hpp"
#include "../TestSuite.hpp"
#include <string>
#include <string_view>
#include <vector>

using namespace Elm;
using namespace std::literals;
using Eco::Markdown::MdOptions;
namespace Ex = Elm::Kernel::Export;

namespace {

#if ENABLE_GC_STATS
/// Returns the number of minor collections run so far in this process, on every heap it has had. Only the difference
/// between two calls says something about one test.
uint64_t minorCount() { return Allocator::instance().getCombinedStats().minor_gc_count; }
#else
/// Returns 0, because this build does not count collections.
uint64_t minorCount() { return 0; }
#endif

/// One markdown input, the options to render it with, and the `debugString` text its tree must have.
struct Case {
    const char* name; ///< Names the case in a failure message.
    std::string_view input;
    MdOptions options; ///< Written below in the order gfm, tables, breaks, sanitize, smartypants.
    const char* want;
};

// ---- The tree of each construct ---------------------------------------------

/// The inputs of `test_m2_table`. Most are about one construct or one option. "paragraph" and "soft break"
/// are the same input with the same options.
const Case kCases[] = {
    {"paragraph", "a\nb"sv, {true, false, false, true, false},
     "<p>a\nb</p>\n"},
    {"heading", "# Hello *World*"sv, {true, false, false, true, false},
     "<h1 id=\"hello-world\">Hello <em>World</em></h1>\n"},
    {"heading levels", "###### six\n\nSetext\n==="sv, {true, false, false, true, false},
     "<h6 id=\"six\">six</h6>\n<h1 id=\"setext\">Setext</h1>\n"},
    {"thematic break", "***"sv, {true, false, false, true, false},
     "<hr></hr>\n"},
    {"block quote", "> a\n> > b"sv, {true, false, false, true, false},
     "<blockquote>\n<p>a</p>\n<blockquote>\n<p>b</p>\n</blockquote>\n</blockquote>\n"},
    {"tight list", "- a\n- b"sv, {true, false, false, true, false},
     "<ul>\n<li>a</li>\n<li>b</li>\n</ul>\n"},
    {"tight list nested", "- a\n  - b"sv, {true, false, false, true, false},
     "<ul>\n<li>a<ul>\n<li>b</li>\n</ul>\n</li>\n</ul>\n"},
    {"loose list", "- a\n\n- b"sv, {true, false, false, true, false},
     "<ul>\n<li><p>a</p>\n</li>\n<li><p>b</p>\n</li>\n</ul>\n"},
    {"ordered list", "3. a\n4. b"sv, {true, false, false, true, false},
     "<ol>\n<li>a</li>\n<li>b</li>\n</ol>\n"},
    {"code with info", "```elm extra\nx = 1\n```"sv, {true, false, false, true, false},
     "<pre><code class=\"lang-elm\">x = 1\n</code></pre>\n"},
    {"code without info", "    x\n    y"sv, {true, false, false, true, false},
     "<pre><code>x\ny\n</code></pre>"},
    {"html block sanitize", "<div>\n*a* & b\n</div>"sv, {true, false, false, true, false},
     "<p><div>\n<em>a</em> & b\n</div></p>\n"},
    {"html block raw", "<div>\n*a*\n</div>"sv, {true, false, false, false, false},
     "<div>\n*a*\n</div>\n"},
    {"table", "| a | b | c |\n|:--|:-:|--:|\n| 1 | 2 | 3 |"sv, {true, true, false, true, false},
     "<table>\n<thead>\n<tr>\n<th style=\"text-align:left\">a</th>\n<th style=\"text-align:center\">b</th>\n<th style=\"text-align:right\">c</th>\n</tr>\n</thead>\n<tbody>\n<tr>\n<td style=\"text-align:left\">1</td>\n<td style=\"text-align:center\">2</td>\n<td style=\"text-align:right\">3</td>\n</tr>\n</tbody>\n</table>\n"},
    {"table no body", "a|b\n-|-"sv, {true, true, false, true, false},
     "<table>\n<thead>\n<tr>\n<th>a</th>\n<th>b</th>\n</tr>\n</thead>\n<tbody>\n</tbody>\n</table>\n"},
    {"tables off", "a|b\n-|-"sv, {true, false, false, true, false},
     "<p>a|b\n-|-</p>\n"},
    {"inline", "*e* **s** `c` ~~d~~ ~~~x~~~"sv, {true, false, false, true, false},
     "<p><em>e</em> <strong>s</strong> <code>c</code> <del>d</del> ~~~x~~~</p>\n"},
    {"no gfm", "~~d~~"sv, {false, false, false, true, false},
     "<p>~~d~~</p>\n"},
    {"soft break", "a\nb"sv, {true, false, false, true, false},
     "<p>a\nb</p>\n"},
    {"breaks", "a\nb"sv, {true, false, true, true, false},
     "<p>a<br></br>b</p>\n"},
    {"hard break", "a  \nb\\\nc"sv, {true, false, false, true, false},
     "<p>a<br></br>b<br></br>c</p>\n"},
    {"link", "[t](/u \"T\") [u](/v) <http://x.y>"sv, {true, false, false, true, false},
     "<p><a href=\"/u\" title=\"T\">t</a> <a href=\"/v\">u</a> <a href=\"http://x.y\">http://x.y</a></p>\n"},
    {"sanitize link", "[t](javascript:alert(1)) [d](DATA:x) [ok](/x)"sv, {true, false, false, true, false},
     "<p>  <a href=\"/x\">ok</a></p>\n"},
    {"no sanitize link", "[t](javascript:x)"sv, {true, false, false, false, false},
     "<p><a href=\"javascript:x\">t</a></p>\n"},
    {"image", "![a *b*](s.png \"T\")"sv, {true, false, false, true, false},
     "<p><img src=\"s.png\" alt=\"a b\" title=\"T\"></img></p>\n"},
    {"inline html", "a <b>c</b>"sv, {true, false, false, true, false},
     "<p>a <b>c</b></p>\n"},
    {"entity", "&copy; &#65; &#x1F600; &#0; &bogus;"sv, {true, false, false, true, false},
     "<p>© A 😀 � &bogus;</p>\n"},
    {"nul", "a\0b"sv, {true, false, false, true, false},
     "<p>a�b</p>\n"},
    {"smartypants", "'a' \"b\" -- --- ... `'c'`"sv, {true, false, false, true, true},
     "<p>‘a’ “b” – — … <code>'c'</code></p>\n"},
    // The next two cases depend on eco's patches to its copy of md4c. Without them, a CDATA block ends at the first
    // line that holds a `>`, and a line indented by four or more columns that continues a paragraph can start an HTML
    // block.
    {"cdata block", "<![CDATA[\nx > y\n]]>\nz"sv, {true, false, false, false, false},
     "<![CDATA[\nx > y\n]]>\n<p>z</p>\n"},
    {"indented html continues a paragraph", "a\n    <!-- x -->"sv, {true, false, false, false, false},
     "<p>a\n<!-- x --></p>\n"},
    {"escapes", "\\*a\\* <&> \"q\""sv, {true, false, false, true, false},
     "<p>*a* <&> \"q\"</p>\n"},
};

/// Checks that `renderMarkdown` gives the expected tree for each entry of `kCases`. The first mismatch ends the test.
void test_m2_table() {
    for (const Case& c : kCases) {
        std::string got = Eco::Markdown::debugString(Eco::Markdown::renderMarkdown(c.input, c.options));
        if (got != c.want) TEST_FAIL(std::string(c.name) + ": got `" + got + "`, want `" + c.want + "`");
    }
}

// ---- Smartypants -------------------------------------------------------------

/// Checks `smartypants` on nine strings, which between them use each of its replacements. Besides the start of the
/// text, a double quote is tried as an opening one only after a space and after `(`, and a single quote only after `"`.
void test_smartypants() {
    // An input and the text it must become.
    struct Rule {
        std::string_view in;
        const char* want;
    };
    const Rule rules[] = {
        {"a---b", "a—b"},          // em dash
        {"a--b", "a–b"},           // en dash
        {"'a", "‘a"},              // opening single quote at the start
        {"(\"'a", "(“‘a"},    // opening quotes after ( and after a double quote
        {"it's", "it’s"},          // any other single quote
        {"\"a", "“a"},             // opening double quote at the start
        {"x \"a\"", "x “a”"}, // opening double quote after a space; closing double quote
        {"a...", "a…"},            // ellipsis
        {"----", "—-"},            // `---` is replaced first, and leaves a single dash
    };
    for (const Rule& r : rules) {
        std::string got = Eco::Markdown::smartypants(r.in);
        if (got != r.want) TEST_FAIL("smartypants `" + std::string(r.in) + "`: got `" + got + "`, want `" + r.want + "`");
    }
}

// ---- Heading ids and the sanitize link test -----------------------------------

/// Checks `headingSlug` on punctuation, on an underscore with digits, and on letters outside ASCII. Checks that
/// `sanitizeDropsLink` refuses five addresses, one of them a malformed percent escape, and accepts two. The `data:`
/// scheme is not tried here, but the "sanitize link" entry of `kCases` has it.
void test_slug_and_sanitize() {
    if (Eco::Markdown::headingSlug("Hello, World!") != "hello-world-") TEST_FAIL("slug punctuation");
    if (Eco::Markdown::headingSlug("a_b 9") != "a_b-9") TEST_FAIL("slug underscore and digits");
    if (Eco::Markdown::headingSlug("\xc3\xa9t\xc3\xa9") != "-t-") TEST_FAIL("slug non-ASCII");
    if (!Eco::Markdown::sanitizeDropsLink("JavaScript:x")) TEST_FAIL("sanitize javascript: (case)");
    if (!Eco::Markdown::sanitizeDropsLink("java%73cript:x")) TEST_FAIL("sanitize percent-encoded");
    if (!Eco::Markdown::sanitizeDropsLink(" vbscript:x")) TEST_FAIL("sanitize vbscript: after a space");
    if (!Eco::Markdown::sanitizeDropsLink("%E0%A4%A")) TEST_FAIL("sanitize malformed escape");
    // Refused although it is a path: characters other than ASCII letters, digits, `_` and `:` are removed before the
    // scheme is looked for, as in marked.
    if (!Eco::Markdown::sanitizeDropsLink("/javascript:x")) TEST_FAIL("sanitize drops /javascript: as marked");
    if (Eco::Markdown::sanitizeDropsLink("/x/javascript")) TEST_FAIL("sanitize keeps a path");
    if (Eco::Markdown::sanitizeDropsLink("https://x/%C3%A9")) TEST_FAIL("sanitize keeps a valid escape");
}

// ---- The heap copy -----------------------------------------------------------

/// Adds a `Markdown.Options` record to `slots` as one new slot, and returns the slot's index. May run a collection.
///
/// `defaultHighlighting` is `Nothing`. `githubFlavored` is `Nothing` if `gfm` is false, and `tables` is then ignored;
/// otherwise it is a `Just` with `breaks` false. The fields are written in the order in which the kernel reads them,
/// which is alphabetical.
size_t options(alloc::RootedSlots& slots, bool gfm, bool tables, bool sanitize, bool smartypants) {
    // Returns `p` as the value of a boxed field.
    auto boxed = [](HPointer p) {
        Unboxable u;
        u.p = p;
        return u;
    };
    // Returns the Elm Bool for `v`.
    auto b = [](bool v) { return v ? alloc::elmTrue() : alloc::elmFalse(); };
    HPointer gfmField = alloc::shortNothing();
    if (gfm) {
        gfmField = alloc::shortJust(alloc::record({boxed(b(false)), boxed(b(tables))}, u64{0}));
    }
    slots.push(alloc::record({boxed(alloc::shortNothing()), boxed(gfmField), boxed(b(sanitize)), boxed(b(smartypants))},
                             u64{0}));
    return slots.size() - 1;
}

/// Returns the HTML text of the node that the kernel makes from `markdown` (UTF-8). `opts` and `facts` are the
/// indexes in `slots` of the options record and of the List of attributes for the outer `div`. May run a collection.
std::string toHtml(alloc::RootedSlots& slots, size_t opts, size_t facts, const std::string& markdown) {
    HPointer s = alloc::allocStringFromUTF8(markdown);
    HPtr node = Elm_Kernel_Markdown_toHtml(HPtr::fromHPointer(slots[opts]), HPtr::fromHPointer(slots[facts]),
                                           HPtr::fromHPointer(s));
    std::string out;
    Elm::Kernel::VirtualDom::writeHtml(node.toBits(), out);
    return out;
}

/// Checks the HTML of two documents. The first has a heading, a paragraph with quotes, `&` and inline HTML, a table
/// and a list, with GitHub's extensions, `sanitize` and `smartypants` on and `class="md"` on the outer `div`. The
/// second is one paragraph with `githubFlavored = Nothing`, in which `~~` must stay as it is, and no attributes.
/// Whether a collection runs is not checked.
void test_heap_copy() {
    initAllocatorScaled(0);
    alloc::RootedSlots slots(16);
    size_t opts = options(slots, true, true, true, true);
    // The attributes of the outer `div`: [ class "md" ]. The slot that held the key takes the list.
    {
        size_t k = slots.size();
        slots.push(alloc::allocStringFromUTF8("class"));
        HPointer v = alloc::allocStringFromUTF8("md");
        HPtr fact = Elm_Kernel_VirtualDom_attribute(HPtr::fromHPointer(slots[k]), HPtr::fromHPointer(v));
        Unboxable head;
        head.p = fact.toHPointer();
        slots[k] = alloc::cons(head, alloc::listNil(), true);
    }
    size_t facts = slots.size() - 1;
    std::string got = toHtml(slots, opts, facts,
                             "# Title\n\n'quoted' text & <b>x</b>\n\n| a | b |\n|---|--:|\n| 1 | 2 |\n\n- one\n- ~~two~~\n");
    std::string want = "<div class=\"md\"><h1 id=\"title\">Title</h1>\n"
                       "<p>‘quoted’ text &amp; &lt;b&gt;x&lt;/b&gt;</p>\n"
                       "<table>\n<thead>\n<tr>\n<th>a</th>\n<th style=\"text-align:right\">b</th>\n</tr>\n</thead>\n"
                       "<tbody>\n<tr>\n<td>1</td>\n<td style=\"text-align:right\">2</td>\n</tr>\n</tbody>\n</table>\n"
                       "<ul>\n<li>one</li>\n<li><del>two</del></li>\n</ul>\n</div>";
    if (got != want) TEST_FAIL("document: got `" + got + "`, want `" + want + "`");

    size_t plain = options(slots, false, false, true, false);
    slots.push(alloc::listNil());
    got = toHtml(slots, plain, slots.size() - 1, "~~a~~ \"q\"");
    if (got != "<div><p>~~a~~ &quot;q&quot;</p>\n</div>") TEST_FAIL("githubFlavored = Nothing: got `" + got + "`");
}

/// Checks the HTML of 4000 paragraphs, each with a link that has two attributes and an emphasis, copied to the heap
/// in a small nursery.
///
/// The nodes that have no parent yet must be roots during the copy, because a collection can move them. The caller's
/// list of attributes must be too, but it is empty here, and a collection never moves the empty list. In builds with
/// `ENABLE_GC_STATS` the test also checks that at least two minor collections ran during the call. In other builds
/// nothing shows that any did.
void test_heap_copy_under_gc() {
    Allocator& a = initAllocatorScaled(0);
    alloc::RootedSlots slots(16);
    size_t opts = options(slots, true, false, true, false);
    slots.push(alloc::listNil());
    size_t facts = slots.size() - 1;
    constexpr int N = 4000;
    std::string doc, want = "<div>";
    for (int i = 0; i < N; ++i) {
        std::string n = std::to_string(i);
        doc += "[l" + n + "](/u" + n + " \"t" + n + "\") *e*\n\n";
        want += "<p><a href=\"/u" + n + "\" title=\"t" + n + "\">l" + n + "</a> <em>e</em></p>\n";
    }
    want += "</div>";
    allocateGarbageInts(a, 3000);
    const uint64_t m0 = minorCount();
    std::string got = toHtml(slots, opts, facts, doc);
#if ENABLE_GC_STATS
    if (minorCount() < m0 + 2) TEST_FAIL("toHtml ran " + std::to_string(minorCount() - m0) + " minor GCs, want >= 2");
#else
    (void)m0;
#endif
    if (got != want) {
        size_t at = 0;
        while (at < got.size() && at < want.size() && got[at] == want[at]) ++at;
        TEST_FAIL("large document differs at byte " + std::to_string(at) + ": got `" + got.substr(at, 80) +
                  "`, want `" + want.substr(at, 80) + "`");
    }
}

} // namespace

void registerMarkdownTreeTests(Testing::TestSuite& suite) {
    suite.add(Testing::UnitTest("MarkdownTree M1 the M2 table", test_m2_table));
    suite.add(Testing::UnitTest("MarkdownTree M2 smartypants", test_smartypants));
    suite.add(Testing::UnitTest("MarkdownTree M3 heading ids and sanitize", test_slug_and_sanitize));
    suite.add(Testing::UnitTest("MarkdownTree M4 heap copy", test_heap_copy));
    suite.add(Testing::UnitTest("MarkdownTree M5 heap copy under GC", test_heap_copy_under_gc));
}
