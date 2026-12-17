module BenchmarkCrashInThunkTest exposing (main)

{-| A crash inside the function `Benchmark.LowLevel.sample` measures ends the program natively and on
the JVM (plans/eco-0.3.0-elm-explorations-06-benchmark-kernel.md, B3). Benchmark.js catches the
exception and fails the Task with `UnknownError`; eco's kernels catch nothing, so `after` is never
logged and the exit status is 1, with the crash's own message.

-}

-- DIVERGENCE: Elm's sample catches the exception and fails the task with UnknownError; eco ends the program
-- CHECK: before
-- CHECK: Debug.todo: boom
-- CHECK-NOT: after
-- EXIT: 1

import Benchmark.LowLevel as LowLevel
import Task


type Msg
    = Sampled (Result LowLevel.Error Float)


main : Program () () Msg
main =
    Platform.worker
        { init =
            \_ ->
                let
                    _ =
                        Debug.log "before" ()
                in
                ( (), Task.attempt Sampled (LowLevel.sample 1 (LowLevel.operation (\_ -> Debug.todo "boom"))) )
        , update =
            \_ model ->
                let
                    _ =
                        Debug.log "after" ()
                in
                ( model, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
