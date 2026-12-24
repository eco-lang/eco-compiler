module StreamIntNoBoxTest exposing (main)

{-| An Int that passes through an in-memory stream stays a raw machine number: in the call that
enqueues it, in the stream's queues, and in the result of the read. The same holds for the state and
the outputs of a custom transformation whose state is an Int. If a step on the way boxed the Ints,
the program would give the same results and only be slower.

The `BOXES` line is therefore the main check: it is the number of boxed Ints, Floats and Chars the
program may allocate. Only the JIT harness counts them. The other lines check the sums.

-}

-- BOXES: 0
-- CHECK: sum: 500500
-- CHECK: running: 1,3,6,10
-- EXIT: 0

import Stream
import Stream.Transformation as T
import StreamTestHelp
import System
import Task exposing (Task)


{-| Returns the sum of the Ints a stream gives until it closes.
-}
sumAll : Stream.Readable Int -> Task Stream.Error Int
sumAll r =
    Stream.readUntilClosed (\v acc -> Ok (acc + v)) 0 r


{-| The running sums of 1 to 4, from a custom transformation with an Int state that sends each new
state.
-}
running : Task Stream.Error (List Int)
running =
    T.custom (\acc v -> T.Send { state = acc + v, send = [ acc + v ] }) 0
        |> Task.andThen
            (\t ->
                Stream.fromList [ 1, 2, 3, 4 ]
                    |> Task.andThen (Stream.pipeThrough t)
                    |> Task.andThen (Stream.readUntilClosed (\v acc -> Ok (v :: acc)) [])
                    |> Task.map List.reverse
            )


main : Platform.Program System.Environment () ()
main =
    StreamTestHelp.program
        (\_ ->
            Task.map2
                (\s rs -> [ "sum: " ++ String.fromInt s, "running: " ++ String.join "," (List.map String.fromInt rs) ])
                (Stream.fromList (List.range 1 1000) |> Task.andThen sumAll)
                running
        )
