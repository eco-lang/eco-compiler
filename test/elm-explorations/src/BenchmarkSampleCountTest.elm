module BenchmarkSampleCountTest exposing (main)

{-| `Benchmark.LowLevel.sample n op` applies `op` exactly `n` times, and not at all for `n` = 0. A
wrong count would only make the reported timings wrong.

The measured function logs `tick`. The `CHECK-NEXT` lines require three ticks between `start-3`
and `done-3`, and none between `done-3` and `done-0`.

-}

-- CHECK: start-3: ()
-- CHECK-NEXT: tick: ()
-- CHECK-NEXT: tick: ()
-- CHECK-NEXT: tick: ()
-- CHECK-NEXT: done-3: ()
-- CHECK-NEXT: done-0: ()

import Benchmark.LowLevel as LowLevel
import Task


{-| The end of `run`, whether it succeeded or failed.
-}
type Msg
    = Done


{-| An operation that logs `tick` each time it is applied.
-}
op : LowLevel.Operation
op =
    LowLevel.operation (\_ -> Debug.log "tick" ())


{-| Samples `op` 3 times and then 0 times, logging a marker before and after.
-}
run : Task.Task LowLevel.Error ()
run =
    Task.succeed ()
        |> Task.andThen (\_ -> Task.succeed (Debug.log "start-3" ()))
        |> Task.andThen (\_ -> LowLevel.sample 3 op)
        |> Task.andThen (\_ -> Task.succeed (Debug.log "done-3" ()))
        |> Task.andThen (\_ -> LowLevel.sample 0 op)
        |> Task.andThen (\_ -> Task.succeed (Debug.log "done-0" ()))


main : Program () () Msg
main =
    Platform.worker
        { init = \_ -> ( (), Task.attempt (\_ -> Done) run )
        , update = \_ model -> ( model, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
