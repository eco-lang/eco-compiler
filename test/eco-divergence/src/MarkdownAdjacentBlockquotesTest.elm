module MarkdownAdjacentBlockquotesTest exposing (main)

{-| Two block quotes separated by a blank line stay two natively and on the JVM, because CommonMark
ends a block quote at a blank line. `marked` merges them into one.

The DIVERGENCE line is what `marked`, the package's JavaScript renderer, gives for the same text, in
the form of the CHECK line. test/scripts/marked-reference.js prints it without the outer `<div>`.

-}

-- DIVERGENCE: marked gives <div><blockquote>\n<p>a</p>\n<p>b</p>\n</blockquote>\n</div>
-- CHECK: eco: <div><blockquote>\n<p>a</p>\n</blockquote>\n<blockquote>\n<p>b</p>\n</blockquote>\n</div>|
-- EXIT: 0

import Html.Dom as Dom
import Markdown
import Platform
import Stream
import System


{-| GitHub-flavoured Markdown without tables. A plain newline in a paragraph is not made a
line break.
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
                ("eco: " ++ String.replace "\n" "\\n" (Dom.htmlToString (Markdown.toHtmlWith options [] "> a\n\n> b")) ++ "|")
                env.stdout
        )
