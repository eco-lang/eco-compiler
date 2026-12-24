module WebGLJsWidgetTest exposing (main)

{-| `WebGL.toHtml` gives a different node on JavaScript than on the other hosts, and this test
pins down the JavaScript one. There the package's own kernel makes a custom virtual-dom node,
which `Html.Dom.htmlToString` writes as a `div` with the caller's attributes and no children.
Natively and on the JVM the node is an empty `canvas` element, which `WebGLSceneTest` checks.
-}

-- JS-ONLY: the JS target keeps the package's widget kernel; natively and on the JVM the node is a canvas element (WebGLSceneTest)
-- CHECK: js widget: <div width="400" height="300"></div>
-- EXIT: 0

import Html.Attributes exposing (height, width)
import Html.Dom as Dom
import Platform
import Stream
import System
import WebGL


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env -> Stream.logLine ("js widget: " ++ Dom.htmlToString (WebGL.toHtml [ width 400, height 300 ] [])) env.stdout)
