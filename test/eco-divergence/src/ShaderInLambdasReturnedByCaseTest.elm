module ShaderInLambdasReturnedByCaseTest exposing (..)

{-| Lambdas returned by `case` branches, each building a pair holding a GLSL shader.

From `Compiler.LocalOpt.Typed.ShaderCoverageTest`, an elm-test unit test. eco rejected it with
`MONOMORPHIZATION ERROR ... unsupported: shader` until a shader became a call of the kernel
`Elm.Kernel.WebGL.shader` (plans/eco-0.3.0-elm-explorations-08-webgl-kernel.md); it is now a plain
compile-and-run test, with no divergence from Elm. The shaders are written without importing `WebGL`:
the program builds because this project depends on elm-explorations/webgl.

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


testValue =
    Tuple.second (pick 0 1)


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
