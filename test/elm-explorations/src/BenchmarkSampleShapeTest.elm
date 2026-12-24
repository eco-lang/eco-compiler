module BenchmarkSampleShapeTest exposing (main)

{-| `Benchmark.LowLevel.sample` succeeds with a Float, the elapsed time in milliseconds.

Timings vary from run to run, so only their shape is checked: 0 runs take no negative time, 100000
runs of real work take some time, and they take at least as long as 1000 runs. That the unit is
milliseconds is not checked.

-}

-- CHECK: zero: True
-- CHECK: positive: True
-- CHECK: grows: True

import Benchmark.LowLevel as LowLevel
import Task


{-| The end of `run`, whether it succeeded or failed.
-}
type Msg
    = Done


{-| An operation with real work to time: it sums the numbers from 1 to 100.
-}
op : LowLevel.Operation
op =
    LowLevel.operation (\_ -> List.foldl (+) 0 (List.range 1 100))


{-| Samples `op` 0, 1000 and 100000 times and logs the three comparisons. A sample that fails
leaves them unlogged.
-}
run : Task.Task LowLevel.Error ()
run =
    LowLevel.sample 0 op
        |> Task.andThen
            (\t0 ->
                LowLevel.sample 1000 op
                    |> Task.andThen
                        (\t1000 ->
                            LowLevel.sample 100000 op
                                |> Task.map
                                    (\t100000 ->
                                        let
                                            _ =
                                                Debug.log "zero" (t0 >= 0)

                                            _ =
                                                Debug.log "positive" (t100000 > 0)

                                            _ =
                                                Debug.log "grows" (t100000 >= t1000)
                                        in
                                        ()
                                    )
                        )
            )


main : Program () () Msg
main =
    Platform.worker
        { init = \_ -> ( (), Task.attempt (\_ -> Done) run )
        , update = \_ model -> ( model, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
