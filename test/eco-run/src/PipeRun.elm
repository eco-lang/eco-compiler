module PipeRun exposing (main)

{-| Writes about 2 MB on stdout, more than a pipe holds, so a reader that closes early makes a
write fail (plans/eco-run-jit-07-host-binary.md).
-}

import Stream
import System


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env -> Stream.logLine (String.join "\n" (List.repeat 20000 (String.repeat 100 "x"))) env.stdout)
