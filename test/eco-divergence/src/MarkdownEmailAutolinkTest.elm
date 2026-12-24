module MarkdownEmailAutolinkTest exposing (main)

{-| An email address written as `<me@example.com>` becomes a plain `mailto:` link natively and on
the JVM. `marked` writes each character of the address as a decimal or hexadecimal reference chosen
at random (its `mangle` option, which is on by default), so its output differs from run to run.

The DIVERGENCE line is what `marked`, the package's JavaScript renderer, gives for the same text, in
the form of the CHECK line. test/scripts/marked-reference.js prints it without the outer `<div>`.
The line shows one run.

-}

-- DIVERGENCE: marked gives <div><p><a href="&#109;&#x61;&#105;&#108;&#116;&#111;&#58;&#x6d;&#101;&#64;&#101;&#120;&#x61;&#109;&#x70;&#x6c;&#x65;&#46;&#99;&#111;&#x6d;">&#x6d;&#101;&#64;&#101;&#120;&#x61;&#109;&#x70;&#x6c;&#x65;&#46;&#99;&#111;&#x6d;</a></p>\n</div>
-- CHECK: eco: <div><p><a href="mailto:me@example.com">me@example.com</a></p>\n</div>|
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
                ("eco: " ++ String.replace "\n" "\\n" (Dom.htmlToString (Markdown.toHtmlWith options [] "<me@example.com>")) ++ "|")
                env.stdout
        )
