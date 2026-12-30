module MarkdownStrongEmphasisTest exposing (main)

{-| Text between triple asterisks, `***both***`, is both strong and emphasised, and the nesting
has to be chosen. Eco must put `strong` inside `em`, as CommonMark does (rule 14 of its
rules for emphasis).

`marked` puts `em` inside `strong`.

The DIVERGENCE line records what `marked`, the parser inside the package's JavaScript kernel,
gives for the same text, as test/scripts/marked-reference.js prints it. It is not an assertion.

-}

-- DIVERGENCE: marked gives <div><p><strong><em>both</em></strong></p>\n</div>
-- CHECK: eco: <div><p><em><strong>both</strong></em></p>\n</div>|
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
                ("eco: " ++ String.replace "\n" "\\n" (Dom.htmlToString (Markdown.toHtmlWith options [] "***both***")) ++ "|")
                env.stdout
        )
