module MarkdownEntityTest exposing (main)

{-| Entity and numeric character references (plans/eco-0.3.0-elm-explorations-07-markdown-kernel.md, step 11): marked leaves references as they are in the output (the browser decodes them); eco decodes them into the text node, which the writer escapes only where needed (`&amp;` stays, `&copy;` is written as the character).
The DIVERGENCE line is the text `marked` gives inside the package's widget (test/scripts/marked-reference.js),
in the same form as the CHECK line.
-}

-- DIVERGENCE: marked gives <div><p>&copy; &amp; &#65;</p>\n</div>
-- CHECK: eco: <div><p>© &amp; A</p>\n</div>|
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
                ("eco: " ++ String.replace "\n" "\\n" (Dom.htmlToString (Markdown.toHtmlWith options [] "&copy; &amp; &#65;")) ++ "|")
                env.stdout
        )
