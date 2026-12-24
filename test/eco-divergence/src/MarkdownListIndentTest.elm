module MarkdownListIndentTest exposing (main)

{-| Three list items, the second indented by one space and the third by two. In CommonMark an item
is nested only when it is indented as far as the content of the item before it, which neither is
here, so eco must give one list of three items.

`marked` makes the second and third items a sublist of the first.

The DIVERGENCE line records what `marked`, the parser inside the package's JavaScript kernel,
gives for the same text, as test/scripts/marked-reference.js prints it. It is not an assertion.

-}

-- DIVERGENCE: marked gives <div><ul>\n<li>a<ul>\n<li>b</li>\n<li>c</li>\n</ul>\n</li>\n</ul>\n</div>
-- CHECK: eco: <div><ul>\n<li>a</li>\n<li>b</li>\n<li>c</li>\n</ul>\n</div>|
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
                ("eco: " ++ String.replace "\n" "\\n" (Dom.htmlToString (Markdown.toHtmlWith options [] "- a\n - b\n  - c")) ++ "|")
                env.stdout
        )
