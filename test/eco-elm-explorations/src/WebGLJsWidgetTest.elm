module WebGLJsWidgetTest exposing (main)

{-| On the JS target the package's own kernel stays in place
(plans/eco-0.3.0-elm-explorations-08-webgl-kernel.md, W4): `WebGL.toHtml` is a virtual-dom widget, which
eco/system's `Html.Dom.htmlToString` writes as a `div` with the caller's attributes and no children.
Natively and on the JVM it is an empty `canvas` element (WebGLSceneTest).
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
