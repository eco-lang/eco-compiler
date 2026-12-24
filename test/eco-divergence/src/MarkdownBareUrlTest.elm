module MarkdownBareUrlTest exposing (main)

{-| A bare URL stays plain text natively and on the JVM, where eco's renderers leave out the
extension that links bare addresses; a URL is made a link by writing it as `<...>`. `marked` links a
bare URL in its GitHub-flavoured mode.

The DIVERGENCE line is what `marked`, the package's JavaScript renderer, gives for the same text, in
the form of the CHECK line. test/scripts/marked-reference.js prints it without the outer `<div>`.

-}

-- DIVERGENCE: marked gives <div><p>see <a href="http://example.com">http://example.com</a> now</p>\n</div>
-- CHECK: eco: <div><p>see http://example.com now</p>\n</div>|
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
                ("eco: " ++ String.replace "\n" "\\n" (Dom.htmlToString (Markdown.toHtmlWith options [] "see http://example.com now")) ++ "|")
                env.stdout
        )
