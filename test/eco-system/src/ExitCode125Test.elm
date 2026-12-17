module ExitCode125Test exposing (main)

{-| A program may end with exit status 125, the status `eco-run` gives its own start-up
failures (plans/eco-run-jit.md 3.3). Every harness must report it as the program's status:
the eco-run engines tell the two apart by the ready file (plans/eco-run-jit-10-parity-gate.md).
-}

-- CHECK: exiting with 125
-- EXIT: 125

import Stream
import System
import Task


main : Platform.Program System.Environment () ()
main =
    Platform.worker
        { init = \env -> ( (), Task.perform identity (Stream.logLine "exiting with 125" env.stdout) )
        , update = \_ model -> ( model, System.exitWithCode 125 )
        , subscriptions = \_ -> Sub.none
        }
