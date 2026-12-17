module SleepRun exposing (main)

{-| Sleeps 30 seconds, then logs `woke` (plans/eco-run-jit-15-tooling-and-release.md, Step 8).
The sleep is a scheduler timer, so the process is idle and alive while the crash-report tests
send it a signal or stop it in a debugger.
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
