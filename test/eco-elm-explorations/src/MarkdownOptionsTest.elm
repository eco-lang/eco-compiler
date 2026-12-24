module MarkdownOptionsTest exposing (main)

{-| Each field of `Markdown.Options` changes how a text is read or written, except
`defaultHighlighting`, which has no effect on the output here. Natively and on the JVM the options
are read by a kernel of eco's own, which could ignore one or confuse two of them.

The cases cover:

  - `githubFlavored`: tables, line breaks and strikethrough, each on and off;
  - `smartypants`: dashes, single and double quotes and the ellipsis, and that a code span is left
    alone;
  - `sanitize`: links to `javascript:` and `vbscript:`, and an HTML block;
  - `defaultHighlighting`: a fenced block with and without a language.

The CHECK line of a case is the HTML that `marked`, the package's JavaScript parser, gives for the
same text and options inside a `div`. The script test/scripts/marked-reference.js compares the
two.

-}

-- SKIP-JS: markdown renders through marked inside a virtual-dom widget on the JS target, and Html.Dom serialises a widget as an empty div
-- CHECK: tables off: <div><p>a|b\n-|-\n1|2</p>\n</div>|
-- CHECK-NEXT: table: <div><table>\n<thead>\n<tr>\n<th>a</th>\n<th>b</th>\n</tr>\n</thead>\n<tbody>\n<tr>\n<td>1</td>\n<td>2</td>\n</tr>\n<tr>\n<td>3</td>\n<td>4</td>\n</tr>\n</tbody>\n</table>\n</div>|
-- CHECK-NEXT: table aligned: <div><table>\n<thead>\n<tr>\n<th style="text-align:left">l</th>\n<th style="text-align:center">c</th>\n<th style="text-align:right">r</th>\n<th>n</th>\n</tr>\n</thead>\n<tbody>\n<tr>\n<td style="text-align:left">1</td>\n<td style="text-align:center">2</td>\n<td style="text-align:right">3</td>\n<td>4</td>\n</tr>\n</tbody>\n</table>\n</div>|
-- CHECK-NEXT: table without outer pipes: <div><table>\n<thead>\n<tr>\n<th>a</th>\n<th>b</th>\n</tr>\n</thead>\n<tbody>\n<tr>\n<td>x</td>\n<td><em>y</em></td>\n</tr>\n</tbody>\n</table>\n</div>|
-- CHECK-NEXT: breaks off: <div><p>a\nb</p>\n</div>|
-- CHECK-NEXT: breaks on: <div><p>a<br>b<br>c</p>\n</div>|
-- CHECK-NEXT: strikethrough: <div><p><del>gone</del> kept</p>\n</div>|
-- CHECK-NEXT: no gfm strikethrough: <div><p>~~kept~~</p>\n</div>|
-- CHECK-NEXT: no gfm paragraph: <div><p><em>plain</em> commonmark</p>\n</div>|
-- CHECK-NEXT: smartypants em dash: <div><p>a — b</p>\n</div>|
-- CHECK-NEXT: smartypants en dash: <div><p>1–2</p>\n</div>|
-- CHECK-NEXT: smartypants opening single: <div><p>‘tis</p>\n</div>|
-- CHECK-NEXT: smartypants closing single: <div><p>it’s</p>\n</div>|
-- CHECK-NEXT: smartypants opening double: <div><p>say “hi</p>\n</div>|
-- CHECK-NEXT: smartypants closing double: <div><p>hi” there</p>\n</div>|
-- CHECK-NEXT: smartypants ellipsis: <div><p>wait…</p>\n</div>|
-- CHECK-NEXT: smartypants not in code: <div><p><code>&quot;a&quot; -- b...</code></p>\n</div>|
-- CHECK-NEXT: smartypants off: <div><p>&quot;a&quot; -- b...</p>\n</div>|
-- CHECK-NEXT: sanitize javascript: <div><p></p>\n</div>|
-- CHECK-NEXT: sanitize vbscript: <div><p></p>\n</div>|
-- CHECK-NEXT: sanitize keeps http: <div><p><a href="http://e.com">x</a></p>\n</div>|
-- CHECK-NEXT: no sanitize javascript: <div><p><a href="javascript:alert">x</a></p>\n</div>|
-- CHECK-NEXT: sanitize html block: <div><p>&lt;div&gt;\n<em>a</em> &amp; b\n&lt;/div&gt;</p>\n</div>|
-- CHECK-NEXT: highlighting: <div><pre><code class="lang-elm">x = 1\n</code></pre>\n</div>|
-- CHECK-NEXT: highlighting plain: <div><pre><code>x = 1\n</code></pre></div>|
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
    [ ( "tables off", options (Just { tables = False, breaks = False }) Nothing True False, "a|b\n-|-\n1|2" )
    , ( "table", options (Just { tables = True, breaks = False }) Nothing True False, "| a | b |\n|---|---|\n| 1 | 2 |\n| 3 | 4 |" )
    , ( "table aligned", options (Just { tables = True, breaks = False }) Nothing True False, "| l | c | r | n |\n|:--|:-:|--:|---|\n| 1 | 2 | 3 | 4 |" )
    , ( "table without outer pipes", options (Just { tables = True, breaks = False }) Nothing True False, "a | b\n--|--\nx | *y*" )
    , ( "breaks off", options (Just { tables = False, breaks = False }) Nothing True False, "a\nb" )
    , ( "breaks on", options (Just { tables = False, breaks = True }) Nothing True False, "a\nb\nc" )
    , ( "strikethrough", options (Just { tables = False, breaks = False }) Nothing True False, "~~gone~~ kept" )
    , ( "no gfm strikethrough", options Nothing Nothing True False, "~~kept~~" )
    , ( "no gfm paragraph", options Nothing Nothing True False, "*plain* commonmark" )
    , ( "smartypants em dash", options (Just { tables = False, breaks = False }) Nothing True True, "a --- b" )
    , ( "smartypants en dash", options (Just { tables = False, breaks = False }) Nothing True True, "1--2" )
    , ( "smartypants opening single", options (Just { tables = False, breaks = False }) Nothing True True, "'tis" )
    , ( "smartypants closing single", options (Just { tables = False, breaks = False }) Nothing True True, "it's" )
    , ( "smartypants opening double", options (Just { tables = False, breaks = False }) Nothing True True, "say \"hi" )
    , ( "smartypants closing double", options (Just { tables = False, breaks = False }) Nothing True True, "hi\" there" )
    , ( "smartypants ellipsis", options (Just { tables = False, breaks = False }) Nothing True True, "wait..." )
    , ( "smartypants not in code", options (Just { tables = False, breaks = False }) Nothing True True, "`\"a\" -- b...`" )
    , ( "smartypants off", options (Just { tables = False, breaks = False }) Nothing True False, "\"a\" -- b..." )
    , ( "sanitize javascript", options (Just { tables = False, breaks = False }) Nothing True False, "[x](javascript:alert)" )
    , ( "sanitize vbscript", options (Just { tables = False, breaks = False }) Nothing True False, "[x](VBScript:y)" )
    , ( "sanitize keeps http", options (Just { tables = False, breaks = False }) Nothing True False, "[x](http://e.com)" )
    , ( "no sanitize javascript", options (Just { tables = False, breaks = False }) Nothing False False, "[x](javascript:alert)" )
    , ( "sanitize html block", options (Just { tables = False, breaks = False }) Nothing True False, "<div>\n*a* & b\n</div>" )
    , ( "highlighting", options (Just { tables = False, breaks = False }) (Just "elm") True False, "```elm\nx = 1\n```" )
    , ( "highlighting plain", options (Just { tables = False, breaks = False }) (Just "elm") True False, "```\nx = 1\n```" )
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
