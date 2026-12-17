module HelloRun exposing (main)

{-| eco-run's smallest program (plans/eco-run-jit-07-host-binary.md): one line on stdout.
-}

import Stream
import System


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\env -> Stream.logLine "Hello from eco-run" env.stdout)
