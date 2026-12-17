module MarkdownJavascriptLinkParensTest exposing (main)

{-| A sanitized `javascript:` link whose destination has parentheses (plans/eco-0.3.0-elm-explorations-07-markdown-kernel.md, step 11): marked's link rule stops the destination at the first `)` and its sanitize test then drops the link, leaving the second `)` as text; CommonMark balances the parentheses, so eco drops the whole link.
The DIVERGENCE line is the text `marked` gives inside the package's widget (test/scripts/marked-reference.js),
in the same form as the CHECK line.
-}

-- DIVERGENCE: marked gives <div><p>)</p>\n</div>
-- CHECK: eco: <div><p></p>\n</div>|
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
                ("eco: " ++ String.replace "\n" "\\n" (Dom.htmlToString (Markdown.toHtmlWith options [] "[t](javascript:alert(1))")) ++ "|")
                env.stdout
        )
