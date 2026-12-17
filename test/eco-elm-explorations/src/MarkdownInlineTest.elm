module MarkdownInlineTest exposing (main)

{-| Inline elements through `Markdown.toHtmlWith`, natively and on the JVM
(plans/eco-0.3.0-elm-explorations-07-markdown-kernel.md, M2): emphasis, strong, code spans, links with and
without titles, autolinks, reference links, images, hard and soft breaks, backslash escapes, and the
escaping of `<`, `&` and quotes by the writer. Each CHECK line is the text the package's `marked` gives
(test/scripts/marked-reference.js --compare), inside the `div`.
-}

-- SKIP-JS: markdown renders through marked inside a virtual-dom widget on the JS target, and Html.Dom serialises a widget as an empty div
-- CHECK: emphasis: <div><p><em>em</em> and <em>em</em></p>\n</div>|
-- CHECK-NEXT: strong: <div><p><strong>strong</strong> and <strong>strong</strong></p>\n</div>|
-- CHECK-NEXT: nested emphasis: <div><p><em>a <strong>b</strong> c</em></p>\n</div>|
-- CHECK-NEXT: code span: <div><p><code>code</code> and <code>a ` b</code></p>\n</div>|
-- CHECK-NEXT: code span escapes: <div><p><code>&lt;b&gt; &amp; &quot;q&quot;</code></p>\n</div>|
-- CHECK-NEXT: link: <div><p><a href="http://example.com">text</a></p>\n</div>|
-- CHECK-NEXT: link with title: <div><p><a href="http://example.com" title="Title">text</a></p>\n</div>|
-- CHECK-NEXT: link with emphasis: <div><p><a href="/u"><em>em</em> text</a></p>\n</div>|
-- CHECK-NEXT: autolink: <div><p><a href="http://example.com/a?b=c&amp;d=e">http://example.com/a?b=c&amp;d=e</a></p>\n</div>|
-- CHECK-NEXT: reference link: <div><p><a href="/url" title="T">a</a> and <a href="/url" title="T">r</a></p>\n</div>|
-- CHECK-NEXT: image: <div><p><img src="img.png" alt="alt"></p>\n</div>|
-- CHECK-NEXT: image with title: <div><p><img src="img.png" alt="alt text" title="T"></p>\n</div>|
-- CHECK-NEXT: hard break spaces: <div><p>a<br>b</p>\n</div>|
-- CHECK-NEXT: soft break: <div><p>a\nb</p>\n</div>|
-- CHECK-NEXT: backslash escapes: <div><p>*not em* _x_ # [y]</p>\n</div>|
-- CHECK-NEXT: text escaping: <div><p>1 &lt; 2 &amp; 3 &gt; 2 &quot;q&quot; &#039;s&#039;</p>\n</div>|
-- CHECK-NEXT: unicode: <div><p>café 中 😀</p>\n</div>|
-- CHECK-NEXT: intraword underscore: <div><p>snake_case_name</p>\n</div>|
-- EXIT: 0

import Html.Dom as Dom
import Markdown
import Platform
import Stream
import System


options : Maybe { tables : Bool, breaks : Bool } -> Maybe String -> Bool -> Bool -> Markdown.Options
options githubFlavored defaultHighlighting sanitize smartypants =
    { githubFlavored = githubFlavored
    , defaultHighlighting = defaultHighlighting
    , sanitize = sanitize
    , smartypants = smartypants
    }


cases : List ( String, Markdown.Options, String )
cases =
    [ ( "emphasis", options (Just { tables = False, breaks = False }) Nothing True False, "*em* and _em_" )
    , ( "strong", options (Just { tables = False, breaks = False }) Nothing True False, "**strong** and __strong__" )
    , ( "nested emphasis", options (Just { tables = False, breaks = False }) Nothing True False, "*a **b** c*" )
    , ( "code span", options (Just { tables = False, breaks = False }) Nothing True False, "`code` and `` a ` b ``" )
    , ( "code span escapes", options (Just { tables = False, breaks = False }) Nothing True False, "`<b> & \"q\"`" )
    , ( "link", options (Just { tables = False, breaks = False }) Nothing True False, "[text](http://example.com)" )
    , ( "link with title", options (Just { tables = False, breaks = False }) Nothing True False, "[text](http://example.com \"Title\")" )
    , ( "link with emphasis", options (Just { tables = False, breaks = False }) Nothing True False, "[*em* text](/u)" )
    , ( "autolink", options (Just { tables = False, breaks = False }) Nothing True False, "<http://example.com/a?b=c&d=e>" )
    , ( "reference link", options (Just { tables = False, breaks = False }) Nothing True False, "[a][r] and [r]\n\n[r]: /url \"T\"" )
    , ( "image", options (Just { tables = False, breaks = False }) Nothing True False, "![alt](img.png)" )
    , ( "image with title", options (Just { tables = False, breaks = False }) Nothing True False, "![alt text](img.png \"T\")" )
    , ( "hard break spaces", options (Just { tables = False, breaks = False }) Nothing True False, "a  \nb" )
    , ( "soft break", options (Just { tables = False, breaks = False }) Nothing True False, "a\nb" )
    , ( "backslash escapes", options (Just { tables = False, breaks = False }) Nothing True False, "\\*not em\\* \\_x\\_ \\# \\[y\\]" )
    , ( "text escaping", options (Just { tables = False, breaks = False }) Nothing True False, "1 < 2 & 3 > 2 \"q\" 's'" )
    , ( "unicode", options (Just { tables = False, breaks = False }) Nothing True False, "café 中 😀" )
    , ( "intraword underscore", options (Just { tables = False, breaks = False }) Nothing True False, "snake_case_name" )
    ]


{-| One line per case: the label, then the serialised node with each newline written as \n, then a bar
(so the CHECK line pins the whole text).
-}
render : ( String, Markdown.Options, String ) -> String
render ( label, opts, markdown ) =
    label ++ ": " ++ String.replace "\n" "\\n" (Dom.htmlToString (Markdown.toHtmlWith opts [] markdown)) ++ "|"


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env -> Stream.logLine (String.join "\n" (List.map render cases)) env.stdout)
