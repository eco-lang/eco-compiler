module MarkdownImageAltTest exposing (main)

{-| The `alt` text of an image whose description has markup. Eco must write the description's
plain text, as CommonMark recommends, so `a *b*` gives `a b`.

`marked` writes the description's raw source.

The DIVERGENCE line records what `marked`, the parser inside the package's JavaScript kernel,
gives for the same text, as test/scripts/marked-reference.js prints it. It is not an assertion.

-}

-- DIVERGENCE: marked gives <div><p><img src="u" alt="a *b*"></p>\n</div>
-- CHECK: eco: <div><p><img src="u" alt="a b"></p>\n</div>|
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
                ("eco: " ++ String.replace "\n" "\\n" (Dom.htmlToString (Markdown.toHtmlWith options [] "![a *b*](u)")) ++ "|")
                env.stdout
        )
