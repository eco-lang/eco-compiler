module MarkdownEntityTest exposing (main)

{-| eco's native and JVM renderers decode entity and numeric character references into the text
node, and writing the HTML escapes only what needs it: `&copy;` comes out as the character, `&amp;`
as `&amp;` again. `marked` leaves references as they are, for the browser to decode.

The DIVERGENCE line is what `marked`, the package's JavaScript renderer, gives for the same text, in
the form of the CHECK line. test/scripts/marked-reference.js prints it without the outer `<div>`.

-}

-- DIVERGENCE: marked gives <div><p>&copy; &amp; &#65;</p>\n</div>
-- CHECK: eco: <div><p>© &amp; A</p>\n</div>|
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
                ("eco: " ++ String.replace "\n" "\\n" (Dom.htmlToString (Markdown.toHtmlWith options [] "&copy; &amp; &#65;")) ++ "|")
                env.stdout
        )
