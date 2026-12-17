module ShaderLiteralTest exposing (main)

{-| GLSL shader literals compile and run on every runner
(plans/eco-0.3.0-elm-explorations-08-webgl-kernel.md, test 6). Until that plan eco rejected every
`[glsl| |]` with `MONOMORPHIZATION ERROR ... unsupported: shader` (this was
`test/eco-divergence/MonomorphizationErrorAShaderTest`); a shader is now a call of the kernel
`Elm.Kernel.WebGL.shader`. `withShader`, annotated `Int -> Fn` with `Fn` an alias of `Int -> Int` and
written with one parameter, is a `let` around a local function whose body binds a shader it never uses
(the program of `SourceIR.CovPreMonoCases`); `shaders` holds shaders that are used, including one without
an annotation and one over several lines with quotes and a backslash in a comment. A shader is never
printed.
Recorded from stock Elm.
-}

-- CHECK: testValue: 3
-- CHECK-NEXT: shaders: 3
-- CHECK-NEXT: done: True

import WebGL exposing (Shader)
import Math.Vector3 exposing (Vec3)


type alias Fn =
    Int -> Int


withShader : Int -> Fn
withShader n =
    let
        h z =
            let
                s =
                    [glsl| attribute vec3 position; void main () { gl_Position = vec4(position, 1.0); } |]
            in
            z + n
    in
    h


testValue : Int
testValue =
    withShader 1 2


shaders : List (Shader { position : Vec3 } { scale : Float } {})
shaders =
    [ [glsl| attribute vec3 position; uniform float scale; void main () { gl_Position = vec4(position * scale, 1.0); } |]
    , [glsl|
attribute vec3 position;
uniform float scale;
// "quoted" 'text' and a \ backslash
void main () {
    gl_Position = vec4(position, scale);
}
|]
    , unannotated
    ]


unannotated =
    [glsl| attribute vec3 position; uniform float scale; void main () { gl_Position = vec4(position, scale); } |]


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
            Debug.log "testValue" testValue

        _ =
            Debug.log "shaders" (List.length shaders)

        _ =
            Debug.log "done" True
    in
    ()
