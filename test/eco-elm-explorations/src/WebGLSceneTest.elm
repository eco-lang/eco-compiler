module WebGLSceneTest exposing (main)

{-| A whole WebGL scene builds and its view prints natively and on the JVM
(plans/eco-0.3.0-elm-explorations-08-webgl-kernel.md, test 1): a triangle mesh of `Vec3` attributes, a
vertex and a fragment shader written as `[glsl| |]` literals, uniforms with a `Mat4` perspective and
rotation, and an entity with several settings (`DepthTest.default`, `Blend.add`, `cullFace back`). Nothing
renders (decision D2): `toHtmlWith` is an empty `canvas` element with the caller's attributes, the options
and entities unread, so `Html.Dom.htmlToString` writes the canvas alone. The view is built twice, once
with `toHtml`, and inside other Html.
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


type alias Vertex =
    { position : Vec3, color : Vec3 }


type alias Uniforms =
    { perspective : Mat4, rotation : Mat4, shade : Float }


mesh : Mesh Vertex
mesh =
    WebGL.triangles
        [ ( Vertex (vec3 0 0 0) (vec3 1 0 0)
          , Vertex (vec3 1 1 0) (vec3 0 1 0)
          , Vertex (vec3 1 -1 0) (vec3 0 0 1)
          )
        ]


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


uniforms : Uniforms
uniforms =
    { perspective = Mat4.makePerspective 45 (400 / 300) 0.01 100
    , rotation = Mat4.makeRotate 0.5 (vec3 0 1 0)
    , shade = 0.8
    }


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
