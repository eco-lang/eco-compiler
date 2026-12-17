module MarkdownBareUrlTest exposing (main)

{-| A bare URL (plans/eco-0.3.0-elm-explorations-07-markdown-kernel.md, step 11): marked's GFM mode autolinks a bare URL; eco enables no permissive autolinks on either backend (M4), so only `<...>` autolinks are links.
The DIVERGENCE line is the text `marked` gives inside the package's widget (test/scripts/marked-reference.js),
in the same form as the CHECK line.
-}

-- DIVERGENCE: marked gives <div><p>see <a href="http://example.com">http://example.com</a> now</p>\n</div>
-- CHECK: eco: <div><p>see http://example.com now</p>\n</div>|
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
                ("eco: " ++ String.replace "\n" "\\n" (Dom.htmlToString (Markdown.toHtmlWith options [] "see http://example.com now")) ++ "|")
                env.stdout
        )
