module TensorCrashDtypeTest exposing (main)

{-| Element-wise arithmetic on tensors of different element types (plans/eco-0.3.0-elm-explorations-04-tensor-experimental-api.md, Design 5): the program ends with
status 1 and a message naming the operation and both operands (or the element type).
-}

-- CHECK: before
-- CHECK: Tensor.mul: dtypes F64 and I32 differ
-- CHECK-NOT: after
-- EXIT: 1

import Stream
import System
import Task
import Tensor exposing (DType(..), Tensor)


t : DType -> List Int -> List Float -> Tensor
t d s xs =
    Maybe.withDefault (Tensor.fromFloatList []) (Tensor.fromList d s xs)


main =
    System.simpleProgram
        (\env ->
            Stream.logLine "before" env.stdout
                |> Task.andThen (\_ -> Stream.logLine ("after " ++ String.fromFloat (Tensor.sum (Tensor.mul (t F64 [ 2 ] [ 1, 2 ]) (t I32 [ 2 ] [ 1, 2 ])))) env.stdout)
        )
