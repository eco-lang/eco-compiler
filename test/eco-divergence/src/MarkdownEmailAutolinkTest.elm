module MarkdownEmailAutolinkTest exposing (main)

{-| An email autolink (plans/eco-0.3.0-elm-explorations-07-markdown-kernel.md, step 11): marked writes the address with every character as a random mix of decimal and hexadecimal references (its "mangle" option, on by default), which differs on every run; eco writes the plain `mailto:` link.
The DIVERGENCE line is the text `marked` gives inside the package's widget (test/scripts/marked-reference.js),
in the same form as the CHECK line.
-}

-- DIVERGENCE: marked gives <div><p><a href="&#109;&#x61;&#105;&#108;&#116;&#111;&#58;&#x6d;&#101;&#64;&#101;&#120;&#x61;&#109;&#x70;&#x6c;&#x65;&#46;&#99;&#111;&#x6d;">&#x6d;&#101;&#64;&#101;&#120;&#x61;&#109;&#x70;&#x6c;&#x65;&#46;&#99;&#111;&#x6d;</a></p>\n</div>
-- CHECK: eco: <div><p><a href="mailto:me@example.com">me@example.com</a></p>\n</div>|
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
                ("eco: " ++ String.replace "\n" "\\n" (Dom.htmlToString (Markdown.toHtmlWith options [] "<me@example.com>")) ++ "|")
                env.stdout
        )
