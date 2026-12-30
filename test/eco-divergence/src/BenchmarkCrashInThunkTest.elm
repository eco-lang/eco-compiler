module BenchmarkCrashInThunkTest exposing (main)

{-| A crash inside the function that `Benchmark.LowLevel.sample` measures ends the program natively
and on the JVM, where eco's `sample` does not catch it. Elm's `Benchmark.js` catches the exception
of this program's `Debug.todo` and fails the task with `UnknownError`.

The checks are that the crash's own message is printed, that `after`, which `update` logs when the
task finishes or fails, is not, and that the exit status is 1.

-}

-- DIVERGENCE: Elm's sample catches the exception and fails the task with UnknownError; eco ends the program
-- CHECK: before
-- CHECK: Debug.todo: boom
-- CHECK-NOT: after
-- EXIT: 1

import Benchmark.LowLevel as LowLevel
import Task


{-| The result of the measurement. It never arrives here, because the crash ends the program first.
-}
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
