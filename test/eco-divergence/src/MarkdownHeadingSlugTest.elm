module MarkdownHeadingSlugTest exposing (main)

{-| The id of a heading with inline markup (plans/eco-0.3.0-elm-explorations-07-markdown-kernel.md, step 11): marked derives the id from the heading's raw source (`*` included, so a trailing `-`); eco derives it from the heading's plain text (M2).
The DIVERGENCE line is the text `marked` gives inside the package's widget (test/scripts/marked-reference.js),
in the same form as the CHECK line.
-}

-- DIVERGENCE: marked gives <div><h1 id="hello-world-">Hello <em>World</em></h1>\n</div>
-- CHECK: eco: <div><h1 id="hello-world">Hello <em>World</em></h1>\n</div>|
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
                ("eco: " ++ String.replace "\n" "\\n" (Dom.htmlToString (Markdown.toHtmlWith options [] "# Hello *World*")) ++ "|")
                env.stdout
        )
