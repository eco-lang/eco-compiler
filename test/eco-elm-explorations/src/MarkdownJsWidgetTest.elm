module MarkdownJsWidgetTest exposing (main)

{-| On the JavaScript target, `Markdown.toHtml` is a widget that fills its `div` only when a
browser renders it. `Html.Dom.htmlToString` therefore writes an empty `div`, and the program
checks that this `div` has the caller's class. Natively and on the JVM the node is an ordinary
tree, which `MarkdownBlocksTest` and its neighbours test.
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
