module WebGLSceneTest exposing (main)

{-| A program that builds a WebGL scene links and prints its view natively and on the JVM, where
nothing is rendered.

The scene is one triangle with `Vec3` attributes, a vertex and a fragment shader written as GLSL
literals, uniforms with a perspective and a rotation `Mat4`, and an entity with three settings. On
these hosts `WebGL.toHtml` and `WebGL.toHtmlWith` give an empty `canvas` element with the caller's
attributes and do not read the options or the entities, so what `Html.Dom.htmlToString` writes shows
only the canvas. The checks cover a canvas made with options, one made with `toHtml`, one nested in
other Html, and one with no attributes.

-}

-- SKIP-JS: the JS target renders WebGL.toHtml as a virtual-dom widget, which Html.Dom prints as a div (WebGLJsWidgetTest)
-- CHECK: scene: <canvas width="400" height="300" style="display:block;"></canvas>
-- CHECK-NEXT: default options: <canvas id="gl"></canvas>
-- CHECK-NEXT: nested: <main><canvas width="1" height="2"></canvas>after</main>
-- CHECK-NEXT: no attributes: <canvas></canvas>
-- EXIT: 0

import Html
import Html.Attributes exposing (height, id, style, width)
import Html.Dom as Dom
import Math.Matrix4 as Mat4 exposing (Mat4)
import Math.Vector3 as Vec3 exposing (Vec3, vec3)
import Platform
import Stream
import System
import WebGL exposing (Mesh, Shader)
import WebGL.Settings as Settings
import WebGL.Settings.Blend as Blend
import WebGL.Settings.DepthTest as DepthTest


{-| The attributes of one vertex.
-}
type alias Vertex =
    { position : Vec3, color : Vec3 }


{-| The uniforms of both shaders together. The vertex shader reads the matrices and the fragment
shader reads `shade`.
-}
type alias Uniforms =
    { perspective : Mat4, rotation : Mat4, shade : Float }


{-| A mesh of one triangle whose corners are red, green and blue.
-}
mesh : Mesh Vertex
mesh =
    WebGL.triangles
        [ ( Vertex (vec3 0 0 0) (vec3 1 0 0)
          , Vertex (vec3 1 1 0) (vec3 0 1 0)
          , Vertex (vec3 1 -1 0) (vec3 0 0 1)
          )
        ]


{-| A shader that applies the rotation and then the perspective to a vertex, and passes its colour
on.
-}
vertexShader : Shader Vertex Uniforms { vcolor : Vec3 }
vertexShader =
    [glsl|
        attribute vec3 position;
        attribute vec3 color;
        uniform mat4 perspective;
        uniform mat4 rotation;
        varying vec3 vcolor;
        void main () {
            gl_Position = perspective * rotation * vec4(position, 1.0);
            vcolor = color;
        }
    |]


{-| A shader that multiplies the interpolated colour by `shade`.
-}
fragmentShader : Shader {} Uniforms { vcolor : Vec3 }
fragmentShader =
    [glsl|
        precision mediump float;
        uniform float shade;
        varying vec3 vcolor;
        void main () {
            gl_FragColor = shade * vec4(vcolor, 1.0);
        }
    |]


{-| A 45 degree perspective at 4:3, a rotation of half a radian about the y axis, and a shade of
0.8.
-}
uniforms : Uniforms
uniforms =
    { perspective = Mat4.makePerspective 45 (400 / 300) 0.01 100
    , rotation = Mat4.makeRotate 0.5 (vec3 0 1 0)
    , shade = 0.8
    }


{-| The triangle with a depth test, alpha blending and back-face culling.
-}
scene : WebGL.Entity
scene =
    WebGL.entityWith
        [ DepthTest.default, Blend.add Blend.srcAlpha Blend.oneMinusSrcAlpha, Settings.cullFace Settings.back ]
        vertexShader
        fragmentShader
        mesh
        uniforms


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env ->
            Stream.logLine
                (String.join "\n"
                    [ "scene: "
                        ++ Dom.htmlToString
                            (WebGL.toHtmlWith [ WebGL.alpha True, WebGL.depth 1, WebGL.clearColor 0 0 0 1 ]
                                [ width 400, height 300, style "display" "block" ]
                                [ scene ]
                            )
                    , "default options: " ++ Dom.htmlToString (WebGL.toHtml [ id "gl" ] [ scene, scene ])
                    , "nested: " ++ Dom.htmlToString (Html.main_ [] [ WebGL.toHtml [ width 1, height 2 ] [], Html.text "after" ])
                    , "no attributes: " ++ Dom.htmlToString (WebGL.toHtml [] [])
                    ]
                )
                env.stdout
        )
