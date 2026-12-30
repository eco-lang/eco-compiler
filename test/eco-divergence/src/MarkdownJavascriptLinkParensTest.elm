module MarkdownJavascriptLinkParensTest exposing (main)

{-| A `javascript:` link whose destination contains parentheses, under `sanitize`. CommonMark
allows balanced parentheses in a destination, so eco must drop the whole link and leave an empty
paragraph.

`marked` ends the destination at the first `)`. It drops the link too, but the second `)` stays
behind as text.

The DIVERGENCE line records what `marked`, the parser inside the package's JavaScript kernel,
gives for the same text, as test/scripts/marked-reference.js prints it. It is not an assertion.

-}

-- DIVERGENCE: marked gives <div><p>)</p>\n</div>
-- CHECK: eco: <div><p></p>\n</div>|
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
                ("eco: " ++ String.replace "\n" "\\n" (Dom.htmlToString (Markdown.toHtmlWith options [] "[t](javascript:alert(1))")) ++ "|")
                env.stdout
        )
