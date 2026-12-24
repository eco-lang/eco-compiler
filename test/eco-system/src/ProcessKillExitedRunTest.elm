module ProcessKillExitedRunTest exposing (main)

{-| Checks `Process.kill` on a `ChildProcess.run` whose child has already exited while a process
that child started still holds the output pipes open. Nothing waits for the killed task, so the run
must stop keeping the program alive at once. A kill that did nothing once the child's exit had been
seen would leave the run collecting output until the pipes closed, here about 6 seconds later.
Instead the kill stops the collecting, as an expired `runDuration` does.

The run is `sh -c "sleep 6 & exit 0"`. It is killed after 300 ms, by when `sh` is meant to have
exited and only the background `sleep` holds the pipes. `onEmptyEventLoop` then tells how long the
program stayed alive after the kill: `prompt` is True for less than 3 seconds. The run's own result
must not be logged.

-}

-- LINUX-ONLY: uses sh and a background job holding the run's pipes
-- SKIP-JVM: the JDK drains and closes a child's pipes when it exits within milliseconds, so the run completes before the kill (design_docs/theory/backend/jvm-backend.md, "Child pipes after its exit")
-- CHECK: prompt: True
-- CHECK-NOT: run completed
-- EXIT: 0

import ChildProcess as P
import Process
import System
import Task
import Time


{-| The steps of the measurement. `Killed` carries the time just after the kill, `Empty` says that
the event loop is empty, and `Ended` carries the time just after that.
-}
type Msg
    = Killed Time.Posix
    | Empty
    | Ended Time.Posix


main : Platform.Program System.Environment Int Msg
main =
    Platform.worker
        { init =
            \_ ->
                ( 0
                , Process.spawn
                    (P.run "sh"
                        [ "-c", "sleep 6 & exit 0" ]
                        { shell = P.NoShell
                        , workingDirectory = P.InheritWorkingDirectory
                        , environmentVariables = P.InheritEnvironmentVariables
                        , maximumBytesWrittenToStreams = 0
                        , runDuration = P.NoLimit
                        }
                        |> Task.map (\_ -> "ok")
                        |> Task.onError (\_ -> Task.succeed "err")
                        |> Task.map (\r -> Debug.log "run completed" r)
                    )
                    |> Task.andThen (\pid -> Process.sleep 300 |> Task.andThen (\_ -> Process.kill pid))
                    |> Task.andThen (\_ -> Time.now)
                    |> Task.perform Killed
                )
        , update =
            \msg t1 ->
                case msg of
                    Killed t ->
                        ( Time.posixToMillis t, Cmd.none )

                    Empty ->
                        ( t1, Task.perform Ended Time.now )

                    Ended t ->
                        let
                            _ =
                                Debug.log "prompt" (t1 > 0 && Time.posixToMillis t - t1 < 3000)
                        in
                        ( t1, Cmd.none )
        , subscriptions = \_ -> System.onEmptyEventLoop Empty
        }
