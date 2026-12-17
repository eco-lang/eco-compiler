module TensorTestHelp exposing (floats, ints, maybeT, run, show)

{-| Shared printing for the Tensor tests (plans/eco-0.3.0-elm-explorations-04-tensor-experimental-api.md):
a tensor through the API (`dtype`, `shape`, `toList`), not through `Debug.toString`, so that a
printer difference cannot hide an element difference. Floats print with `String.fromFloat`.
-}

import Platform
import Stream
import System
import Tensor exposing (DType(..), Tensor)


run : List String -> Platform.Program System.Environment () ()
run lines =
    System.simpleProgram (\env -> Stream.logLine (String.join "\n" lines) env.stdout)


ints : List Int -> String
ints xs =
    "[" ++ String.join "," (List.map String.fromInt xs) ++ "]"


floats : List Float -> String
floats xs =
    "[" ++ String.join "," (List.map String.fromFloat xs) ++ "]"


dtypeName : DType -> String
dtypeName t =
    case t of
        F64 ->
            "F64"

        F32 ->
            "F32"

        I64 ->
            "I64"

        I32 ->
            "I32"

        U8 ->
            "U8"

        Boolean ->
            "Boolean"


show : Tensor -> String
show t =
    dtypeName (Tensor.dtype t) ++ " " ++ ints (Tensor.shape t) ++ " " ++ floats (Tensor.toList t)


maybeT : Maybe Tensor -> String
maybeT m =
    case m of
        Just t ->
            "Just " ++ show t

        Nothing ->
            "Nothing"
