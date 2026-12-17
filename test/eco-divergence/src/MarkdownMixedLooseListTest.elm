module MarkdownMixedLooseListTest exposing (main)

{-| A list where only one item has a blank line inside it (plans/eco-0.3.0-elm-explorations-07-markdown-kernel.md, step 11): marked decides looseness per item (the last item stays tight); CommonMark decides it for the whole list, so every item gets paragraphs.
The DIVERGENCE line is the text `marked` gives inside the package's widget (test/scripts/marked-reference.js),
in the same form as the CHECK line.
-}

-- DIVERGENCE: marked gives <div><ol>\n<li><p>a</p>\n<p>b</p>\n</li>\n<li>c</li>\n</ol>\n</div>
-- CHECK: eco: <div><ol>\n<li><p>a</p>\n<p>b</p>\n</li>\n<li><p>c</p>\n</li>\n</ol>\n</div>|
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
