module TensorCrashMatmulTest exposing (main)

{-| A misuse of tensor arithmetic must end the program with a message that says what was wrong,
not go on with a meaningless result. Here `Tensor.matmul` is given two `[2,3]` matrices, whose
inner dimensions differ. The assertions check the message, the exit status 1, and that the line
with the result is not printed.
-}

-- CHECK: before
-- CHECK: Tensor.matmul: shapes [2,3] and [2,3] do not match
-- CHECK-NOT: after
-- EXIT: 1

import Stream
import System
import Task
import Tensor exposing (DType(..), Tensor)


{-| Returns the tensor `Tensor.fromList` makes, or an empty `F64` tensor when it refuses the
arguments.
-}
t : DType -> List Int -> List Float -> Tensor
t d s xs =
    Maybe.withDefault (Tensor.fromFloatList []) (Tensor.fromList d s xs)


main =
    System.simpleProgram
        (\env ->
            Stream.logLine "before" env.stdout
                |> Task.andThen (\_ -> Stream.logLine ("after " ++ String.fromFloat (Tensor.sum (Tensor.matmul (t F64 [ 2, 3 ] [ 1, 2, 3, 4, 5, 6 ]) (t F64 [ 2, 3 ] [ 1, 2, 3, 4, 5, 6 ])))) env.stdout)
        )
