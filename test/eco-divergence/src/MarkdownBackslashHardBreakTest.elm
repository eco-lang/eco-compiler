module MarkdownBackslashHardBreakTest exposing (main)

{-| A backslash at the end of a line (plans/eco-0.3.0-elm-explorations-07-markdown-kernel.md, step 11): marked 0.3 knows only the two-space hard break and keeps the backslash; CommonMark makes it a hard break.
The DIVERGENCE line is the text `marked` gives inside the package's widget (test/scripts/marked-reference.js),
in the same form as the CHECK line.
-}

-- DIVERGENCE: marked gives <div><p>a\\nb</p>\n</div>
-- CHECK: eco: <div><p>a<br>b</p>\n</div>|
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
                ("eco: " ++ String.replace "\n" "\\n" (Dom.htmlToString (Markdown.toHtmlWith options [] "a\\\nb")) ++ "|")
                env.stdout
        )
