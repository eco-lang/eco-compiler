module MarkdownRawHtmlTest exposing (main)

{-| Raw HTML with `sanitize = False` (plans/eco-0.3.0-elm-explorations-07-markdown-kernel.md, step 11): marked passes raw HTML through as markup, and renders markdown inside an HTML block. A tree node cannot hold raw markup and Html.Dom never writes unescaped text (VDOM_005), so eco keeps the HTML as text, which the writer escapes, block and inline alike (M4); md4c and commonmark-java also end the HTML block at the blank line without parsing markdown in it.
The DIVERGENCE line is the text `marked` gives inside the package's widget (test/scripts/marked-reference.js),
in the same form as the CHECK line.
-}

-- DIVERGENCE: marked gives <div><div class="x">\nraw <em>block</em>\n</div>\n\n<p>inline <b>bold</b></p>\n</div>
-- CHECK: eco: <div>&lt;div class=&quot;x&quot;&gt;\nraw *block*\n&lt;/div&gt;\n<p>inline &lt;b&gt;bold&lt;/b&gt;</p>\n</div>|
-- EXIT: 0

import Html.Dom as Dom
import Markdown
import Platform
import Stream
import System


options : Markdown.Options
options =
    { githubFlavored = Just { tables = False, breaks = False }
    , defaultHighlighting = Nothing
    , sanitize = False
    , smartypants = False
    }


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env ->
            Stream.logLine
                ("eco: " ++ String.replace "\n" "\\n" (Dom.htmlToString (Markdown.toHtmlWith options [] "<div class=\"x\">\nraw *block*\n</div>\n\ninline <b>bold</b>")) ++ "|")
                env.stdout
        )
