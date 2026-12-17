module MarkdownAdjacentBlockquotesTest exposing (main)

{-| Two block quotes separated by a blank line (plans/eco-0.3.0-elm-explorations-07-markdown-kernel.md, step 11): marked merges them into one block quote; CommonMark ends a block quote at the blank line, so eco has two.
The DIVERGENCE line is the text `marked` gives inside the package's widget (test/scripts/marked-reference.js),
in the same form as the CHECK line.
-}

-- DIVERGENCE: marked gives <div><blockquote>\n<p>a</p>\n<p>b</p>\n</blockquote>\n</div>
-- CHECK: eco: <div><blockquote>\n<p>a</p>\n</blockquote>\n<blockquote>\n<p>b</p>\n</blockquote>\n</div>|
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
                ("eco: " ++ String.replace "\n" "\\n" (Dom.htmlToString (Markdown.toHtmlWith options [] "> a\n\n> b")) ++ "|")
                env.stdout
        )
