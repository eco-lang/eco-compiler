module MarkdownBlocksTest exposing (main)

{-| Natively and on the JVM, `Markdown.toHtmlWith` does not run `marked`, the JavaScript parser
that elm-explorations/markdown contains. The parsers eco uses there, md4c and commonmark-java,
could differ from it without any error.

Each case here is a text with one or more block elements: paragraphs, headings with their ids, a
thematic break, block quotes, lists, and fenced and indented code. The CHECK line is what
`Html.Dom.htmlToString` must give for it, and it is the HTML that `marked` gives for the same text
inside a `div`. The script test/scripts/marked-reference.js compares the two.

Cases where eco differs from `marked` are in test/eco-divergence.

-}

-- SKIP-JS: markdown renders through marked inside a virtual-dom widget on the JS target, and Html.Dom serialises a widget as an empty div
-- CHECK: paragraph: <div><p>Hello world</p>\n</div>|
-- CHECK-NEXT: two paragraphs: <div><p>first</p>\n<p>second</p>\n</div>|
-- CHECK-NEXT: h1: <div><h1 id="one">One</h1>\n</div>|
-- CHECK-NEXT: h2: <div><h2 id="two">Two</h2>\n</div>|
-- CHECK-NEXT: h3: <div><h3 id="three">Three</h3>\n</div>|
-- CHECK-NEXT: h4: <div><h4 id="four">Four</h4>\n</div>|
-- CHECK-NEXT: h5: <div><h5 id="five">Five</h5>\n</div>|
-- CHECK-NEXT: h6: <div><h6 id="six">Six</h6>\n</div>|
-- CHECK-NEXT: setext: <div><h1 id="title">Title</h1>\n<h2 id="sub">Sub</h2>\n</div>|
-- CHECK-NEXT: hr: <div><p>a</p>\n<hr>\n<p>b</p>\n</div>|
-- CHECK-NEXT: blockquote: <div><blockquote>\n<p>quoted\ntext</p>\n</blockquote>\n</div>|
-- CHECK-NEXT: lazy continuation: <div><blockquote>\n<p>a\nb</p>\n</blockquote>\n</div>|
-- CHECK-NEXT: nested blockquote: <div><blockquote>\n<p>a</p>\n<blockquote>\n<p>b</p>\n</blockquote>\n</blockquote>\n</div>|
-- CHECK-NEXT: tight list: <div><ul>\n<li>a</li>\n<li>b</li>\n<li>c</li>\n</ul>\n</div>|
-- CHECK-NEXT: loose list: <div><ul>\n<li><p>a</p>\n</li>\n<li><p>b</p>\n</li>\n</ul>\n</div>|
-- CHECK-NEXT: ordered list: <div><ol>\n<li>one</li>\n<li>two</li>\n</ol>\n</div>|
-- CHECK-NEXT: ordered from 3: <div><ol>\n<li>three</li>\n<li>four</li>\n</ol>\n</div>|
-- CHECK-NEXT: nested list: <div><ul>\n<li>a<ul>\n<li>b</li>\n<li>c</li>\n</ul>\n</li>\n<li>d</li>\n</ul>\n</div>|
-- CHECK-NEXT: fenced with info: <div><pre><code class="lang-elm">main = text &quot;hi&quot;\n</code></pre>\n</div>|
-- CHECK-NEXT: fenced without info: <div><pre><code>plain\n</code></pre></div>|
-- CHECK-NEXT: tilde fence: <div><pre><code>x\n</code></pre></div>|
-- CHECK-NEXT: indented code: <div><pre><code>code line\nsecond\n</code></pre></div>|
-- CHECK-NEXT: code escapes: <div><pre><code>&lt;a href=&quot;x&quot;&gt; &amp; &#039;b&#039;\n</code></pre></div>|
-- CHECK-NEXT: blocks in sequence: <div><h1 id="t">T</h1>\n<p>para</p>\n<blockquote>\n<p>q</p>\n</blockquote>\n<ul>\n<li>i</li>\n</ul>\n<pre><code>c\n</code></pre><p>end</p>\n</div>|
-- EXIT: 0

import Html.Dom as Dom
import Markdown
import Platform
import Stream
import System


{-| Builds `Markdown.Options` from its fields. The last two arguments are `sanitize` and
`smartypants`.
-}
options : Maybe { tables : Bool, breaks : Bool } -> Maybe String -> Bool -> Bool -> Markdown.Options
options githubFlavored defaultHighlighting sanitize smartypants =
    { githubFlavored = githubFlavored
    , defaultHighlighting = defaultHighlighting
    , sanitize = sanitize
    , smartypants = smartypants
    }


{-| The cases, each a label, the options and the markdown text.
-}
cases : List ( String, Markdown.Options, String )
cases =
    [ ( "paragraph", options (Just { tables = False, breaks = False }) Nothing True False, "Hello world" )
    , ( "two paragraphs", options (Just { tables = False, breaks = False }) Nothing True False, "first\n\nsecond" )
    , ( "h1", options (Just { tables = False, breaks = False }) Nothing True False, "# One" )
    , ( "h2", options (Just { tables = False, breaks = False }) Nothing True False, "## Two" )
    , ( "h3", options (Just { tables = False, breaks = False }) Nothing True False, "### Three" )
    , ( "h4", options (Just { tables = False, breaks = False }) Nothing True False, "#### Four" )
    , ( "h5", options (Just { tables = False, breaks = False }) Nothing True False, "##### Five" )
    , ( "h6", options (Just { tables = False, breaks = False }) Nothing True False, "###### Six" )
    , ( "setext", options (Just { tables = False, breaks = False }) Nothing True False, "Title\n=====\n\nSub\n---" )
    , ( "hr", options (Just { tables = False, breaks = False }) Nothing True False, "a\n\n---\n\nb" )
    , ( "blockquote", options (Just { tables = False, breaks = False }) Nothing True False, "> quoted\n> text" )
    , ( "lazy continuation", options (Just { tables = False, breaks = False }) Nothing True False, "> a\nb" )
    , ( "nested blockquote", options (Just { tables = False, breaks = False }) Nothing True False, "> a\n>\n> > b" )
    , ( "tight list", options (Just { tables = False, breaks = False }) Nothing True False, "- a\n- b\n- c" )
    , ( "loose list", options (Just { tables = False, breaks = False }) Nothing True False, "- a\n\n- b" )
    , ( "ordered list", options (Just { tables = False, breaks = False }) Nothing True False, "1. one\n2. two" )
    , ( "ordered from 3", options (Just { tables = False, breaks = False }) Nothing True False, "3. three\n4. four" )
    , ( "nested list", options (Just { tables = False, breaks = False }) Nothing True False, "- a\n  - b\n  - c\n- d" )
    , ( "fenced with info", options (Just { tables = False, breaks = False }) Nothing True False, "```elm\nmain = text \"hi\"\n```" )
    , ( "fenced without info", options (Just { tables = False, breaks = False }) Nothing True False, "```\nplain\n```" )
    , ( "tilde fence", options (Just { tables = False, breaks = False }) Nothing True False, "~~~\nx\n~~~" )
    , ( "indented code", options (Just { tables = False, breaks = False }) Nothing True False, "    code line\n    second" )
    , ( "code escapes", options (Just { tables = False, breaks = False }) Nothing True False, "```\n<a href=\"x\"> & 'b'\n```" )
    , ( "blocks in sequence", options (Just { tables = False, breaks = False }) Nothing True False, "# T\n\npara\n\n> q\n\n- i\n\n```\nc\n```\n\nend" )
    ]


{-| Returns the output line of a case: its label and the serialised node, with each newline
written as `\n`. The bar at the end lets the CHECK line show where the text ends.
-}
render : ( String, Markdown.Options, String ) -> String
render ( label, opts, markdown ) =
    label ++ ": " ++ String.replace "\n" "\\n" (Dom.htmlToString (Markdown.toHtmlWith opts [] markdown)) ++ "|"


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env -> Stream.logLine (String.join "\n" (List.map render cases)) env.stdout)
