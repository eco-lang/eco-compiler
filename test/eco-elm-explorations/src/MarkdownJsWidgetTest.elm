module MarkdownJsWidgetTest exposing (main)

{-| On the JS target the package's own kernel stays in place
(plans/eco-0.3.0-elm-explorations-07-markdown-kernel.md, M8): `Markdown.toHtml` is a virtual-dom widget
that renders with `marked` into its `div` only in a browser, so `Html.Dom.htmlToString` writes the empty
`div` with the caller's attributes. Natively and on the JVM the node is an ordinary tree
(MarkdownBlocksTest and the others).
-}

-- JS-ONLY: the JS target keeps the package's widget kernel; natively and on the JVM the node is a real tree (MarkdownBlocksTest)
-- CHECK: js widget: <div class="md"></div>
-- EXIT: 0

import Html.Attributes exposing (class)
import Html.Dom as Dom
import Markdown
import Platform
import Stream
import System


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env -> Stream.logLine ("js widget: " ++ Dom.htmlToString (Markdown.toHtml [ class "md" ] "# Hi")) env.stdout)
