module MarkdownRawHtmlTest exposing (main)

{-| Raw HTML with `sanitize = False`, as a block and inline. Eco renders Markdown to virtual-dom
nodes, which cannot hold raw markup, so it must keep the HTML as text, and `Dom.htmlToString`
escapes it. The `*block*` inside the HTML block must stay as written,
since md4c and commonmark-java, the parsers eco uses, do not parse Markdown there.

`marked` passes the HTML through as markup and renders the Markdown inside the block.

The DIVERGENCE line records what `marked`, the parser inside the package's JavaScript kernel,
gives for the same text, as test/scripts/marked-reference.js prints it. It is not an assertion.

-}

-- DIVERGENCE: marked gives <div><div class="x">\nraw <em>block</em>\n</div>\n\n<p>inline <b>bold</b></p>\n</div>
-- CHECK: eco: <div>&lt;div class=&quot;x&quot;&gt;\nraw *block*\n&lt;/div&gt;\n<p>inline &lt;b&gt;bold&lt;/b&gt;</p>\n</div>|
-- EXIT: 0

import Html.Dom as Dom
import Markdown
import Platform
import Stream
import System


{-| Options with GitHub-flavoured Markdown on, and tables and `sanitize` off.
-}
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
