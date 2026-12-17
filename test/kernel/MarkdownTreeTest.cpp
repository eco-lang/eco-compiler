// elm-explorations/markdown's kernel (plans/eco-0.3.0-elm-explorations-07-markdown-kernel.md).
//
// M1-M4: `renderMarkdown` (MarkdownTree.cpp) over one input per row of the plan's M2 table, compared through
// `debugString` (elements as tags, texts as they are, nothing escaped). The expected texts follow marked 0.3,
// the parser inside the package's JavaScript kernel, except where elm-divergence.md says eco differs (raw
// HTML is never markup; entities are decoded; the heading id comes from the plain text; an image's alt is
// its plain text; a header-only table has an empty body). M3: marked's seven smartypants rules. M5: the
// heap copy (Elm_Kernel_Markdown_toHtml) of a document under repeated minor collections, printed by
// HtmlWriter, which escapes text and attribute values. The JVM twin (Markdown.java) is held to the same
// outputs by the E2E tests.

#include "MarkdownTreeTest.hpp"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/Heap.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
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
uint64_t minorCount() { return Allocator::instance().getCombinedStats().minor_gc_count; }
#else
uint64_t minorCount() { return 0; }
#endif

struct Case {
    const char* name;
    std::string_view input;
    MdOptions options; // gfm, tables, breaks, sanitize, smartypants
    const char* want;
};

// ---- M1: the M2 table ------------------------------------------------------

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
    // The two md4c patches (elm-explorations-kernel/vendor/md4c/README.md): upstream ends a CDATA block at the
    // first `>` and starts an HTML block on an indented line that continues a paragraph.
    {"cdata block", "<![CDATA[\nx > y\n]]>\nz"sv, {true, false, false, false, false},
     "<![CDATA[\nx > y\n]]>\n<p>z</p>\n"},
    {"indented html continues a paragraph", "a\n    <!-- x -->"sv, {true, false, false, false, false},
     "<p>a\n<!-- x --></p>\n"},
    {"escapes", "\\*a\\* <&> \"q\""sv, {true, false, false, true, false},
     "<p>*a* <&> \"q\"</p>\n"},
};

void test_m2_table() {
    for (const Case& c : kCases) {
        std::string got = Eco::Markdown::debugString(Eco::Markdown::renderMarkdown(c.input, c.options));
        if (got != c.want) TEST_FAIL(std::string(c.name) + ": got `" + got + "`, want `" + c.want + "`");
    }
}

// ---- M2: smartypants ---------------------------------------------------------

void test_smartypants() {
    struct Rule {
        std::string_view in;
        const char* want;
    };
    const Rule rules[] = {
        {"a---b", "a—b"},          // em dash
        {"a--b", "a–b"},           // en dash
        {"'a", "‘a"},              // opening single quote at the start
        {"(\"'a", "(“‘a"},    // after ( and after a double quote
        {"it's", "it’s"},          // closing single quote
        {"\"a", "“a"},             // opening double quote at the start
        {"x \"a\"", "x “a”"}, // after white space; closing double quote
        {"a...", "a…"},            // ellipsis
        {"----", "—-"},            // em dash first, then the rest
    };
    for (const Rule& r : rules) {
        std::string got = Eco::Markdown::smartypants(r.in);
        if (got != r.want) TEST_FAIL("smartypants `" + std::string(r.in) + "`: got `" + got + "`, want `" + r.want + "`");
    }
}

// ---- M3: heading ids and the sanitize link test -------------------------------

void test_slug_and_sanitize() {
    if (Eco::Markdown::headingSlug("Hello, World!") != "hello-world-") TEST_FAIL("slug punctuation");
    if (Eco::Markdown::headingSlug("a_b 9") != "a_b-9") TEST_FAIL("slug underscore and digits");
    if (Eco::Markdown::headingSlug("\xc3\xa9t\xc3\xa9") != "-t-") TEST_FAIL("slug non-ASCII");
    if (!Eco::Markdown::sanitizeDropsLink("JavaScript:x")) TEST_FAIL("sanitize javascript: (case)");
    if (!Eco::Markdown::sanitizeDropsLink("java%73cript:x")) TEST_FAIL("sanitize percent-encoded");
    if (!Eco::Markdown::sanitizeDropsLink(" vbscript:x")) TEST_FAIL("sanitize vbscript: after a space");
    if (!Eco::Markdown::sanitizeDropsLink("%E0%A4%A")) TEST_FAIL("sanitize malformed escape");
    // marked removes every character but [A-Za-z0-9_:] before its test, so a path ending in such a name is
    // dropped too (marked-reference.js: `[a](/javascript:x)` gives `<p></p>`).
    if (!Eco::Markdown::sanitizeDropsLink("/javascript:x")) TEST_FAIL("sanitize drops /javascript: as marked");
    if (Eco::Markdown::sanitizeDropsLink("/x/javascript")) TEST_FAIL("sanitize keeps a path");
    if (Eco::Markdown::sanitizeDropsLink("https://x/%C3%A9")) TEST_FAIL("sanitize keeps a valid escape");
}

// ---- M5: the heap copy under collections ------------------------------------

// Builds `Options` (fields by index: defaultHighlighting, githubFlavored, sanitize, smartypants) in `slots`.
size_t options(alloc::RootedSlots& slots, bool gfm, bool tables, bool sanitize, bool smartypants) {
    auto boxed = [](HPointer p) {
        Unboxable u;
        u.p = p;
        return u;
    };
    auto b = [](bool v) { return v ? alloc::elmTrue() : alloc::elmFalse(); };
    HPointer gfmField = alloc::nothing();
    if (gfm) {
        HPointer flags = alloc::record({boxed(b(false)), boxed(b(tables))}, u64{0});
        gfmField = alloc::just(boxed(flags), true);
    }
    slots.push(alloc::record({boxed(alloc::nothing()), boxed(gfmField), boxed(b(sanitize)), boxed(b(smartypants))},
                             u64{0}));
    return slots.size() - 1;
}

std::string toHtml(alloc::RootedSlots& slots, size_t opts, size_t facts, const std::string& markdown) {
    HPointer s = alloc::allocStringFromUTF8(markdown);
    HPtr node = Elm_Kernel_Markdown_toHtml(HPtr::fromHPointer(slots[opts]), HPtr::fromHPointer(slots[facts]),
                                           HPtr::fromHPointer(s));
    std::string out;
    Elm::Kernel::VirtualDom::writeHtml(node.toBits(), out);
    return out;
}

void test_heap_copy() {
    initAllocatorScaled(0);
    alloc::RootedSlots slots(16);
    size_t opts = options(slots, true, true, true, true);
    // The caller's facts: [ class "md" ].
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

    // githubFlavored = Nothing: no strikethrough; the empty fact list.
    size_t plain = options(slots, false, false, true, false);
    slots.push(alloc::listNil());
    got = toHtml(slots, plain, slots.size() - 1, "~~a~~ \"q\"");
    if (got != "<div><p>~~a~~ &quot;q&quot;</p>\n</div>") TEST_FAIL("githubFlavored = Nothing: got `" + got + "`");
}

// Thousands of paragraphs, each a link with two attributes and an emphasis, in a 64 KB nursery: the copy
// collects many times, so every node not yet linked into its parent must be rooted.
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
