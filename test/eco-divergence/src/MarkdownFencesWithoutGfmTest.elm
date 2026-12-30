module MarkdownFencesWithoutGfmTest exposing (main)

{-| A fenced code block is recognised natively and on the JVM even with `githubFlavored = Nothing`,
because fences are part of CommonMark, which eco's renderers there follow. `marked` knows fences
only in its GitHub-flavoured mode, and here reads the fence as a code span.

The DIVERGENCE line is what `marked`, the package's JavaScript renderer, gives for the same text, in
the form of the CHECK line. test/scripts/marked-reference.js prints it without the outer `<div>`.

-}

-- DIVERGENCE: marked gives <div><p><code>code</code></p>\n</div>
-- CHECK: eco: <div><pre><code>code\n</code></pre></div>|
-- EXIT: 0

import Html.Dom as Dom
import Markdown
import Platform
import Stream
import System


{-| Plain Markdown, with the GitHub-flavoured mode off, which is what this test is about.
-}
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
