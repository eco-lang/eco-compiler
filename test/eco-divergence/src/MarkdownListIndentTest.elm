module MarkdownListIndentTest exposing (main)

{-| List items indented by one and two spaces (plans/eco-0.3.0-elm-explorations-07-markdown-kernel.md, step 11): marked nests the items indented by one and two spaces as a sublist; in CommonMark an item's content starts two columns in, so a line indented by fewer columns starts a sibling item, and eco keeps three sibling items.
The DIVERGENCE line is the text `marked` gives inside the package's widget (test/scripts/marked-reference.js),
in the same form as the CHECK line.
-}

-- DIVERGENCE: marked gives <div><ul>\n<li>a<ul>\n<li>b</li>\n<li>c</li>\n</ul>\n</li>\n</ul>\n</div>
-- CHECK: eco: <div><ul>\n<li>a</li>\n<li>b</li>\n<li>c</li>\n</ul>\n</div>|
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
                ("eco: " ++ String.replace "\n" "\\n" (Dom.htmlToString (Markdown.toHtmlWith options [] "- a\n - b\n  - c")) ++ "|")
                env.stdout
        )
