module WebGLValuesTest exposing (main)

{-| elm-explorations/webgl's values build and the program runs on every runner
(plans/eco-0.3.0-elm-explorations-08-webgl-kernel.md, test 4): meshes of every kind, settings of every
kind, two shaders written as `[glsl| |]` literals, entities over each mesh, and a `toHtmlWith` node, all
inside a `Platform.worker`. It logs how many it built and `Debug.toString` of three settings, whose
printing does not depend on a kernel; it never prints a Shader, an Entity, a Mesh (its `Vec3`s) or the
node, whose printing differs between JavaScript objects and native values. Recorded from stock Elm.
-}

-- CHECK: meshes: 9
-- CHECK-NEXT: entities: 9
-- CHECK-NEXT: html: 1
-- CHECK-NEXT: depthTest: DepthTest 513 True 0 1
-- CHECK-NEXT: blend: Blend 32774 1 771 32774 1 771 0 0 0 0
-- CHECK-NEXT: cullFace: CullFace 1029
-- CHECK-NEXT: done: True

import Html exposing (Html)
import Html.Attributes exposing (height, width)
import Math.Matrix4 as Mat4 exposing (Mat4)
import Math.Vector3 exposing (Vec3, vec3)
import WebGL exposing (Mesh, Shader)
import WebGL.Settings as Settings exposing (Setting)
import WebGL.Settings.Blend as Blend
import WebGL.Settings.DepthTest as DepthTest
import WebGL.Settings.StencilTest as StencilTest


type alias Vertex =
    { position : Vec3, color : Vec3 }


type alias Uniforms =
    { perspective : Mat4 }


v : Float -> Float -> Vertex
v x y =
    Vertex (vec3 x y 0) (vec3 1 x y)


meshes : List (Mesh Vertex)
meshes =
    [ WebGL.triangles [ ( v 0 0, v 1 1, v 1 -1 ) ]
    , WebGL.indexedTriangles [ v 0 0, v 1 0, v 1 1, v 0 1 ] [ ( 0, 1, 2 ), ( 0, 2, 3 ) ]
    , WebGL.lines [ ( v 0 0, v 1 1 ) ]
    , WebGL.points [ v 0 0, v 1 1 ]
    , WebGL.lineStrip [ v 0 0, v 1 1, v 2 0 ]
    , WebGL.lineLoop [ v 0 0, v 1 1, v 2 0 ]
    , WebGL.triangleStrip [ v 0 0, v 1 1, v 2 0, v 3 1 ]
    , WebGL.triangleFan [ v 0 0, v 1 1, v 2 0, v 3 1 ]
    , WebGL.triangles []
    ]


vertexShader : Shader Vertex Uniforms { vcolor : Vec3 }
vertexShader =
    [glsl|
        attribute vec3 position;
        attribute vec3 color;
        uniform mat4 perspective;
        varying vec3 vcolor;
        void main () {
            gl_Position = perspective * vec4(position, 1.0);
            vcolor = color;
        }
    |]


fragmentShader : Shader {} Uniforms { vcolor : Vec3 }
fragmentShader =
    [glsl|
        precision mediump float;
        varying vec3 vcolor;
        void main () {
            gl_FragColor = vec4(vcolor, 1.0);
        }
    |]


settings : List Setting
settings =
    [ DepthTest.default
    , Blend.add Blend.one Blend.oneMinusSrcAlpha
    , Settings.cullFace Settings.back
    , Settings.scissor 0 0 400 300
    , Settings.colorMask True True True False
    , Settings.polygonOffset 1 2
    , Settings.sampleCoverage 0.5 True
    , Settings.sampleAlphaToCoverage
    , StencilTest.test
        { ref = 1
        , mask = 255
        , test = StencilTest.always
        , fail = StencilTest.keep
        , zfail = StencilTest.keep
        , zpass = StencilTest.replace
        , writeMask = 255
        }
    ]


uniforms : Uniforms
uniforms =
    { perspective = Mat4.makePerspective 45 (4 / 3) 0.01 100 }


entities : List WebGL.Entity
entities =
    List.map (\mesh -> WebGL.entityWith settings vertexShader fragmentShader mesh uniforms) meshes


html : Html msg
html =
    WebGL.toHtmlWith [ WebGL.alpha True, WebGL.depth 1, WebGL.clearColor 0 0 0 1, WebGL.antialias ]
        [ width 400, height 300 ]
        entities


main : Program () () ()
main =
    Platform.worker
        { init = \_ -> ( report, Cmd.none )
        , update = \_ model -> ( model, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }


report : ()
report =
    let
        _ =
            Debug.log "meshes" (List.length meshes)

        _ =
            Debug.log "entities" (List.length entities)

        _ =
            Debug.log "html" (List.length [ html ])

        _ =
            Debug.log "depthTest" DepthTest.default

        _ =
            Debug.log "blend" (Blend.add Blend.one Blend.oneMinusSrcAlpha)

        _ =
            Debug.log "cullFace" (Settings.cullFace Settings.back)

        _ =
            Debug.log "done" True
    in
    ()
