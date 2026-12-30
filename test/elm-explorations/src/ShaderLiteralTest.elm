module ShaderLiteralTest exposing (main)

{-| GLSL shader literals (`[glsl| |]`) compile and link on every runner. Natively and
on the JVM a literal becomes a call of the kernel `Elm.Kernel.WebGL.shader`.

`withShader` binds a shader it never uses, inside a local function; the compiler's own tests have
the same definition in `SourceIR.CovPreMonoCases`. `shaders` holds shaders that are used.

The output is the result of `withShader` and the number of shaders, never a shader itself. The
GLSL code is not run. The expected output is stock Elm's.

-}

-- CHECK: testValue: 3
-- CHECK-NEXT: shaders: 3
-- CHECK-NEXT: done: True

import WebGL exposing (Shader)
import Math.Vector3 exposing (Vec3)


{-| A function type behind an alias, so that `withShader`'s annotation shows one arrow fewer than
it has.
-}
type alias Fn =
    Int -> Int


{-| Returns a function that adds `n`. It is written with one parameter although its type, through
`Fn`, takes two, and the local function it returns binds a shader it never uses.
-}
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


{-| The sum 3, from `withShader` applied to both arguments.
-}
testValue : Int
testValue =
    withShader 1 2


{-| Three shaders: one on a single line, one over several lines with quotes and a backslash in a
comment, and `unannotated`.
-}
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


{-| A shader without a type annotation, on purpose: its type comes from the literal alone.
-}
unannotated =
    [glsl| attribute vec3 position; uniform float scale; void main () { gl_Position = vec4(position, scale); } |]


main : Program () () ()
main =
    Platform.worker
        { init = \_ -> ( report, Cmd.none )
        , update = \_ model -> ( model, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }


{-| Logs the two results and a last line that shows the program got to the end.
-}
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
