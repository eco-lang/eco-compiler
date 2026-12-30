module TensorTestHelp exposing (floats, ints, maybeT, run, show)

{-| The Tensor test programs that import this module print lines of text to have them checked, and
it does the printing. `show` reads a tensor through `Tensor.dtype`, `Tensor.shape` and
`Tensor.toList` and not through `Debug.toString`, so that a fault in how `Debug.toString` writes a
tensor cannot hide a wrong element. Elements are printed as `String.fromFloat` gives them.
-}

import Platform
import Stream
import System
import Tensor exposing (DType(..), Tensor)


{-| Creates a program that prints the lines to stdout and ends.
-}
run : List String -> Platform.Program System.Environment () ()
run lines =
    System.simpleProgram (\env -> Stream.logLine (String.join "\n" lines) env.stdout)


{-| Returns the integers in brackets, separated by commas without spaces.
-}
ints : List Int -> String
ints xs =
    "[" ++ String.join "," (List.map String.fromInt xs) ++ "]"


{-| Returns the numbers in brackets, separated by commas without spaces.
-}
floats : List Float -> String
floats xs =
    "[" ++ String.join "," (List.map String.fromFloat xs) ++ "]"


{-| Returns the name of the element type's constructor.
-}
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


{-| Returns the element type, shape and elements of a tensor, such as `F64 [2] [1,2.5]`.
-}
show : Tensor -> String
show t =
    dtypeName (Tensor.dtype t) ++ " " ++ ints (Tensor.shape t) ++ " " ++ floats (Tensor.toList t)


{-| Returns the tensor as `show` prints it after `Just`, or `Nothing`.
-}
maybeT : Maybe Tensor -> String
maybeT m =
    case m of
        Just t ->
            "Just " ++ show t

        Nothing ->
            "Nothing"
