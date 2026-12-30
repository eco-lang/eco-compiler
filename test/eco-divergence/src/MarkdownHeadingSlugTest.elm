module MarkdownHeadingSlugTest exposing (main)

{-| The `id` of a heading that has inline markup. Eco makes it from the heading's plain text, so
`Hello *World*` must give `hello-world`.

`marked` makes it from the raw source, where the closing `*` leaves a `-` at the end.

The DIVERGENCE line records what `marked`, the parser inside the package's JavaScript kernel,
gives for the same text, as test/scripts/marked-reference.js prints it. It is not an assertion.

-}

-- DIVERGENCE: marked gives <div><h1 id="hello-world-">Hello <em>World</em></h1>\n</div>
-- CHECK: eco: <div><h1 id="hello-world">Hello <em>World</em></h1>\n</div>|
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
                ("eco: " ++ String.replace "\n" "\\n" (Dom.htmlToString (Markdown.toHtmlWith options [] "# Hello *World*")) ++ "|")
                env.stdout
        )
