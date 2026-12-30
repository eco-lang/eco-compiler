module WebGLToHtmlCanvasTest exposing (main)

{-| A native or JVM program has no WebGL context to draw into, so there `WebGL.toHtml` gives an
empty `canvas` element with the caller's attributes, and the entities are not drawn.

The program serialises a scene of one triangle with `Html.Dom.htmlToString` and checks that the
canvas has its `width` and `height` and no content.

-}

-- DIVERGENCE: Elm renders a live WebGL canvas (or an "Enable WebGL" link without a context); eco renders an empty canvas element
-- CHECK: canvas: <canvas width="400" height="300"></canvas>
-- EXIT: 0

import Html.Attributes exposing (height, width)
import Html.Dom as Dom
import Math.Vector3 exposing (Vec3, vec3)
import Platform
import Stream
import System
import WebGL exposing (Shader)


{-| The attributes of one vertex, which are its position alone.
-}
type alias Vertex =
    { position : Vec3 }


{-| A vertex shader that uses the position unchanged.
-}
vertexShader : Shader Vertex {} {}
vertexShader =
    [glsl| attribute vec3 position; void main () { gl_Position = vec4(position, 1.0); } |]


{-| A fragment shader that colours every pixel white.
-}
fragmentShader : Shader {} {} {}
fragmentShader =
    [glsl| precision mediump float; void main () { gl_FragColor = vec4(1.0, 1.0, 1.0, 1.0); } |]


{-| One triangle drawn with the two shaders.
-}
entity : WebGL.Entity
entity =
    WebGL.entity vertexShader fragmentShader (WebGL.triangles [ ( Vertex (vec3 0 0 0), Vertex (vec3 1 1 0), Vertex (vec3 1 -1 0) ) ]) {}


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env -> Stream.logLine ("canvas: " ++ Dom.htmlToString (WebGL.toHtml [ width 400, height 300 ] [ entity ])) env.stdout)
