module WebGLToHtmlCanvasTest exposing (main)

{-| `WebGL.toHtml` natively and on the JVM is an empty `canvas` element with the caller's attributes
(plans/eco-0.3.0-elm-explorations-08-webgl-kernel.md, decision D2): nothing renders, so
`Html.Dom.htmlToString` writes `<canvas ...></canvas>`. In a browser Elm's WebGL.js draws the entities into
a live canvas, or, without a WebGL context, shows an "Enable WebGL" link instead.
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


type alias Vertex =
    { position : Vec3 }


vertexShader : Shader Vertex {} {}
vertexShader =
    [glsl| attribute vec3 position; void main () { gl_Position = vec4(position, 1.0); } |]


fragmentShader : Shader {} {} {}
fragmentShader =
    [glsl| precision mediump float; void main () { gl_FragColor = vec4(1.0, 1.0, 1.0, 1.0); } |]


entity : WebGL.Entity
entity =
    WebGL.entity vertexShader fragmentShader (WebGL.triangles [ ( Vertex (vec3 0 0 0), Vertex (vec3 1 1 0), Vertex (vec3 1 -1 0) ) ]) {}


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env -> Stream.logLine ("canvas: " ++ Dom.htmlToString (WebGL.toHtml [ width 400, height 300 ] [ entity ])) env.stdout)
