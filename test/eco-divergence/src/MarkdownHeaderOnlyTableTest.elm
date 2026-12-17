module MarkdownHeaderOnlyTableTest exposing (main)

{-| A table with a header row and no body row (plans/eco-0.3.0-elm-explorations-07-markdown-kernel.md, step 11): marked's table rule needs at least one body row and leaves the lines as a paragraph; GFM (md4c, commonmark-java) makes a table, and eco writes an empty `tbody`.
The DIVERGENCE line is the text `marked` gives inside the package's widget (test/scripts/marked-reference.js),
in the same form as the CHECK line.
-}

-- DIVERGENCE: marked gives <div><p>| a | b |\n|---|---|</p>\n</div>
-- CHECK: eco: <div><table>\n<thead>\n<tr>\n<th>a</th>\n<th>b</th>\n</tr>\n</thead>\n<tbody>\n</tbody>\n</table>\n</div>|
-- EXIT: 0

import Html.Dom as Dom
import Markdown
import Platform
import Stream
import System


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
