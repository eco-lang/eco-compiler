module ExitCode125Test exposing (main)

{-| A program may end with status 125, which is also the status eco-run gives for its own failures.
A test runner that went by the number alone would report this program as an eco-run failure, so it
has to tell the two apart: test/aot\_e2e\_main.cpp does so by the file that eco-run writes when the
program starts.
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
