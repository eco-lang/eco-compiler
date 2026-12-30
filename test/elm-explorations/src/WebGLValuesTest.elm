module WebGLValuesTest exposing (main)

{-| A program can build elm-explorations/webgl values without drawing them, and must then compile
and run where there is no browser. This one builds, inside a `Platform.worker`, a mesh of each kind,
a list of settings, two shaders written as `[glsl| |]` literals, an entity for each mesh and a
`toHtmlWith` node.

It logs how many it built, and three settings, whose printing does not depend on a kernel. The
expected lines are meant to be those of stock Elm. The program never prints a Shader, an Entity, a
Mesh (because of its `Vec3`s) or the node, whose printing differs between JavaScript objects and
native values.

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


{-| The attributes of one vertex, as `vertexShader` declares them.
-}
type alias Vertex =
    { position : Vec3, color : Vec3 }


{-| The uniforms of an entity, as `vertexShader` declares them.
-}
type alias Uniforms =
    { perspective : Mat4 }


{-| Returns a vertex at `x`, `y` in the plane z = 0.
-}
v : Float -> Float -> Vertex
v x y =
    Vertex (vec3 x y 0) (vec3 1 x y)


{-| One mesh from each function that makes one, and an empty one.
-}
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


{-| A vertex shader that uses both attributes, the uniform and the varying.
-}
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


{-| A fragment shader that paints the varying colour.
-}
fragmentShader : Shader {} Uniforms { vcolor : Vec3 }
fragmentShader =
    [glsl|
        precision mediump float;
        varying vec3 vcolor;
        void main () {
            gl_FragColor = vec4(vcolor, 1.0);
        }
    |]


{-| Settings of nine kinds, all given to each entity.
-}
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


{-| The uniforms given to each entity.
-}
uniforms : Uniforms
uniforms =
    { perspective = Mat4.makePerspective 45 (4 / 3) 0.01 100 }


{-| One entity for each mesh.
-}
entities : List WebGL.Entity
entities =
    List.map (\mesh -> WebGL.entityWith settings vertexShader fragmentShader mesh uniforms) meshes


{-| A WebGL node that holds the entities. It is built and counted but never rendered.
-}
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


{-| Logs the counts and the three settings, then `done`.
-}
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
