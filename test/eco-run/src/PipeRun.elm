module PipeRun exposing (main)

{-| About 2 MB on stdout, more than a pipe usually holds, so that a reader which closes early makes
a write fail. test/eco-run/run-eco-run-tests.sh checks that eco-run still exits with status 0.
-}

import Stream
import System


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env -> Stream.logLine (String.join "\n" (List.repeat 20000 (String.repeat 100 "x"))) env.stdout)
