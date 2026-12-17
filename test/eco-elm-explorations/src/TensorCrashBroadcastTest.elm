module TensorCrashBroadcastTest exposing (main)

{-| Element-wise arithmetic on shapes that do not broadcast (plans/eco-0.3.0-elm-explorations-04-tensor-experimental-api.md, Design 5): the program ends with
status 1 and a message naming the operation and both operands.
-}

-- CHECK: before
-- CHECK: Tensor.add: shapes [2,3] and [4] do not broadcast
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
                |> Task.andThen (\_ -> Stream.logLine ("after " ++ String.fromFloat (Tensor.sum (Tensor.add (t F64 [ 2, 3 ] [ 1, 2, 3, 4, 5, 6 ]) (t F64 [ 4 ] [ 1, 2, 3, 4 ])))) env.stdout)
        )
