module TensorCrashBooleanTest exposing (main)

{-| A misuse of tensor arithmetic must end the program with a message that says what was wrong,
not go on with a meaningless result. Here `Tensor.sub` is given two `Boolean` tensors, which have
no arithmetic. The assertions check the message, the exit status 1, and that the line with the
result is not printed.
-}

-- CHECK: before
-- CHECK: Tensor.sub: Boolean tensors have no arithmetic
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
                |> Task.andThen (\_ -> Stream.logLine ("after " ++ String.fromFloat (Tensor.sum (Tensor.sub (t Boolean [ 2 ] [ 1, 0 ]) (t Boolean [ 2 ] [ 1, 1 ])))) env.stdout)
        )
