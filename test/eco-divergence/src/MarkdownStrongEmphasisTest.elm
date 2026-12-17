module MarkdownStrongEmphasisTest exposing (main)

{-| `***both***` (plans/eco-0.3.0-elm-explorations-07-markdown-kernel.md, step 11): marked nests strong outside emphasis; CommonMark (rule 14) nests emphasis outside strong.
The DIVERGENCE line is the text `marked` gives inside the package's widget (test/scripts/marked-reference.js),
in the same form as the CHECK line.
-}

-- DIVERGENCE: marked gives <div><p><strong><em>both</em></strong></p>\n</div>
-- CHECK: eco: <div><p><em><strong>both</strong></em></p>\n</div>|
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
                ("eco: " ++ String.replace "\n" "\\n" (Dom.htmlToString (Markdown.toHtmlWith options [] "***both***")) ++ "|")
                env.stdout
        )
