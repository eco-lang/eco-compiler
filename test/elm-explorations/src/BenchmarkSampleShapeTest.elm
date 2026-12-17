module BenchmarkSampleShapeTest exposing (main)

{-| `Benchmark.LowLevel.sample` succeeds with a Float time in milliseconds
(plans/eco-0.3.0-elm-explorations-06-benchmark-kernel.md, test 2). Timings are checked for their
shape only (decision D4): no run is negative, 100000 runs of real work take some time, and take
at least as long as 1000 runs.

-}

-- CHECK: zero: True
-- CHECK: positive: True
-- CHECK: grows: True

import Benchmark.LowLevel as LowLevel
import Task


type Msg
    = Done


op : LowLevel.Operation
op =
    LowLevel.operation (\_ -> List.foldl (+) 0 (List.range 1 100))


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
