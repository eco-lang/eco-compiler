module MarkdownMultiWordFenceTest exposing (main)

{-| A fenced code block whose info string, the text after the opening fence, has two words. Eco
must render a code block and take the first word, `elm`, as its language.

`marked` accepts at most one word there, so it reads these lines as a paragraph holding a code
span.

The DIVERGENCE line records what `marked`, the parser inside the package's JavaScript kernel,
gives for the same text, as test/scripts/marked-reference.js prints it. It is not an assertion.

-}

-- DIVERGENCE: marked gives <div><p><code>elm extra\nx</code></p>\n</div>
-- CHECK: eco: <div><pre><code class="lang-elm">x\n</code></pre>\n</div>|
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
                ("eco: " ++ String.replace "\n" "\\n" (Dom.htmlToString (Markdown.toHtmlWith options [] "```elm extra\nx\n```")) ++ "|")
                env.stdout
        )
