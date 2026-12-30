module MarkdownBackslashHardBreakTest exposing (main)

{-| A backslash at the end of a line is a hard line break natively and on the JVM, as in CommonMark.
`marked` 0.3 knows the hard break made of two spaces but not this one, and keeps the backslash.

The DIVERGENCE line is what `marked`, the package's JavaScript renderer, gives for the same text, in
the form of the CHECK line. test/scripts/marked-reference.js prints it without the outer `<div>`. In
the DIVERGENCE line `a\\nb` is `a`, the backslash, a newline written as `\n`, and `b`.

-}

-- DIVERGENCE: marked gives <div><p>a\\nb</p>\n</div>
-- CHECK: eco: <div><p>a<br>b</p>\n</div>|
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
                ("eco: " ++ String.replace "\n" "\\n" (Dom.htmlToString (Markdown.toHtmlWith options [] "a\\\nb")) ++ "|")
                env.stdout
        )
