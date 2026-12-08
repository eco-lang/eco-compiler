module StreamIntNoBoxTest exposing (main)

{-| Int values through in-memory streams (plans/primitive-boxing-elimination.md
step 7): `Stream.fromList` enqueues them raw (`enqueue_Int`), the stream's queues
keep them raw, and `read` hands them to Elm raw (its Task records the kind). A
custom transformation with an Int state (`custom_Int`) keeps its state raw and
its outputs raw. Nothing is boxed.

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


sumAll : Stream.Readable Int -> Task Stream.Error Int
sumAll r =
    Stream.readUntilClosed (\v acc -> Ok (acc + v)) 0 r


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
