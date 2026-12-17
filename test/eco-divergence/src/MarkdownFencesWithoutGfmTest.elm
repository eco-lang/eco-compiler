module MarkdownFencesWithoutGfmTest exposing (main)

{-| A fenced code block with `githubFlavored = Nothing` (plans/eco-0.3.0-elm-explorations-07-markdown-kernel.md, step 11): marked knows fences only in its GFM mode and reads the fence as a code span; CommonMark (md4c, commonmark-java) always has fenced code blocks.
The DIVERGENCE line is the text `marked` gives inside the package's widget (test/scripts/marked-reference.js),
in the same form as the CHECK line.
-}

-- DIVERGENCE: marked gives <div><p><code>code</code></p>\n</div>
-- CHECK: eco: <div><pre><code>code\n</code></pre></div>|
-- EXIT: 0

import Html.Dom as Dom
import Markdown
import Platform
import Stream
import System


options : Markdown.Options
options =
    { githubFlavored = Nothing
    , defaultHighlighting = Nothing
    , sanitize = True
    , smartypants = False
    }


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env ->
            Stream.logLine
                ("eco: " ++ String.replace "\n" "\\n" (Dom.htmlToString (Markdown.toHtmlWith options [] "```\ncode\n```")) ++ "|")
                env.stdout
        )
