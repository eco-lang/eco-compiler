module MarkdownMultiWordFenceTest exposing (main)

{-| A fence whose info string has more than one word (plans/eco-0.3.0-elm-explorations-07-markdown-kernel.md, step 11): marked accepts only a one-word info string, so it reads the fence as a code span; CommonMark takes the first word as the language.
The DIVERGENCE line is the text `marked` gives inside the package's widget (test/scripts/marked-reference.js),
in the same form as the CHECK line.
-}

-- DIVERGENCE: marked gives <div><p><code>elm extra\nx</code></p>\n</div>
-- CHECK: eco: <div><pre><code class="lang-elm">x\n</code></pre>\n</div>|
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
                ("eco: " ++ String.replace "\n" "\\n" (Dom.htmlToString (Markdown.toHtmlWith options [] "```elm extra\nx\n```")) ++ "|")
                env.stdout
        )
