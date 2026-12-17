module BenchmarkSampleCountTest exposing (main)

{-| `Benchmark.LowLevel.sample n op` applies `op` exactly n times, and none for n = 0
(plans/eco-0.3.0-elm-explorations-06-benchmark-kernel.md, test 1). The measured function logs
"tick"; the CHECK-NEXT chain pins three ticks between the markers and none after `done-3`.

-}

-- CHECK: start-3: ()
-- CHECK-NEXT: tick: ()
-- CHECK-NEXT: tick: ()
-- CHECK-NEXT: tick: ()
-- CHECK-NEXT: done-3: ()
-- CHECK-NEXT: done-0: ()

import Benchmark.LowLevel as LowLevel
import Task


type Msg
    = Done


op : LowLevel.Operation
op =
    LowLevel.operation (\_ -> Debug.log "tick" ())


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
