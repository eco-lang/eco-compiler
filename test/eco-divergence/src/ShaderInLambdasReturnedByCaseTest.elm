module ShaderInLambdasReturnedByCaseTest exposing (..)

{-| Lambdas returned by the branches of a `case`, each building a pair that holds a GLSL shader.
On the typed path (native and JVM output) a shader is compiled to a call of the kernel
`Elm.Kernel.WebGL.shader`; this program checks that one in such a place compiles, and that the
number paired with it comes out right. The shader itself is not looked at.

The module does not import `WebGL`: it builds because the project depends on
elm-explorations/webgl.

`pick` and `testValue` are the program of `Compiler.LocalOpt.Typed.ShaderCoverageTest`, a compiler
unit test that stops after the typed optimizer; here it is compiled and run. Its result does not
diverge from Elm's.

-}

-- CHECK: testValue: 2

import Basics exposing (..)
import Char exposing (Char)
import Html exposing (text)
import List exposing ((::))
import Maybe exposing (Maybe(..))
import Platform.Cmd as Cmd exposing (Cmd)
import Platform.Sub as Sub exposing (Sub)
import String exposing (String)
import Tuple


{-| The number from the pair that `pick 0` builds for 1, which is 2.
-}
testValue =
    Tuple.second (pick 0 1)


{-| Returns a function that pairs a shader with its argument, plus one when `n` is 0.
-}
pick n =
    case n of
        0 ->
            \p ->
                let
                    k =
                        p + 1
                in
                ( [glsl| attribute vec3 position; void main () { gl_Position = vec4(position, 1.0); } |], k )

        _ ->
            \q ->
                ( [glsl| attribute vec3 position; void main () { gl_Position = vec4(position, 1.0); } |], q )


main =
    let
        _ =
            Debug.log "testValue" testValue
    in
    Html.text "done"
