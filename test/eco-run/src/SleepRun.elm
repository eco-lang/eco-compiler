module SleepRun exposing (main)

{-| A program that sleeps for 30 seconds and then logs `woke`. The crash-report tests of
test/eco-run/run-eco-run-tests.sh need a process that is alive and idle while they send it a signal
or stop it in a debugger.
-}

import Process
import Stream
import System
import Task


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env ->
            Process.sleep 30000
                |> Task.andThen (\_ -> Stream.logLine "woke" env.stdout)
        )
