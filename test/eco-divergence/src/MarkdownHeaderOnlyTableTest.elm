module MarkdownHeaderOnlyTableTest exposing (main)

{-| A table of a header row and a delimiter row, with no body row and no line break at the end.
Eco must render it as a table with an empty `tbody`; the expected output is the whole HTML.
GitHub-flavoured Markdown makes a table of these lines, and so do the parsers eco uses, md4c and
commonmark-java.

`marked` needs a line break after the delimiter row before it sees a table, so it leaves these
lines as a paragraph.

The DIVERGENCE line records what `marked`, the parser inside the package's JavaScript kernel,
gives for the same text, as test/scripts/marked-reference.js prints it. It is not an assertion.

-}

-- DIVERGENCE: marked gives <div><p>| a | b |\n|---|---|</p>\n</div>
-- CHECK: eco: <div><table>\n<thead>\n<tr>\n<th>a</th>\n<th>b</th>\n</tr>\n</thead>\n<tbody>\n</tbody>\n</table>\n</div>|
-- EXIT: 0

import Html.Dom as Dom
import Markdown
import Platform
import Stream
import System


{-| Options with GitHub-flavoured Markdown and its tables on, and `sanitize` on.
-}
options : Markdown.Options
options =
    { githubFlavored = Just { tables = True, breaks = False }
    , defaultHighlighting = Nothing
    , sanitize = True
    , smartypants = False
    }


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env ->
            Stream.logLine
                ("eco: " ++ String.replace "\n" "\\n" (Dom.htmlToString (Markdown.toHtmlWith options [] "| a | b |\n|---|---|")) ++ "|")
                env.stdout
        )
