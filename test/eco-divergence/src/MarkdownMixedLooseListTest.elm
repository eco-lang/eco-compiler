module MarkdownMixedLooseListTest exposing (main)

{-| An ordered list of two items in which only the first has a blank line inside it. In CommonMark
a list is loose or tight as a whole, so eco must wrap the text of both items in paragraphs.

`marked` decides item by item and leaves the second without a paragraph.

The DIVERGENCE line records what `marked`, the parser inside the package's JavaScript kernel,
gives for the same text, as test/scripts/marked-reference.js prints it. It is not an assertion.

-}

-- DIVERGENCE: marked gives <div><ol>\n<li><p>a</p>\n<p>b</p>\n</li>\n<li>c</li>\n</ol>\n</div>
-- CHECK: eco: <div><ol>\n<li><p>a</p>\n<p>b</p>\n</li>\n<li><p>c</p>\n</li>\n</ol>\n</div>|
-- EXIT: 0

import Html.Dom as Dom
import Markdown
import Platform
import Stream
import System


{-| Options with GitHub-flavoured Markdown on, tables off and `sanitize` on.
-}
options : Markdown.Options
options =
    { githubFlavored = Just { tables = False, breaks = False }
    , defaultHighlighting = Nothing
    , sanitize = True
    , smartypants = False
    }


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env ->
            Stream.logLine
                ("eco: " ++ String.replace "\n" "\\n" (Dom.htmlToString (Markdown.toHtmlWith options [] "1. a\n\n   b\n2. c")) ++ "|")
                env.stdout
        )
