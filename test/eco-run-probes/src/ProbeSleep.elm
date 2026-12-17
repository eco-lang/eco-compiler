module ProbeSleep exposing (main)

{-| Process probe for test/scripts/check-eco-run-process.sh: logs `ready`, then sleeps for a
minute, so the script can signal it while it waits. `woke` is not reached in the script.
-}

import Process
import Stream
import System
import Task


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env ->
            Stream.logLine "ready" env.stdout
                |> Task.andThen (\_ -> Process.sleep 60000)
                |> Task.andThen (\_ -> Stream.logLine "woke" env.stdout)
        )
