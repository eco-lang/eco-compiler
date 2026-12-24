module HelloRun exposing (main)

{-| One line on stdout, for the tests of eco-run's own options and reports, which need some program
that works.
-}

import Stream
import System


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\env -> Stream.logLine "Hello from eco-run" env.stdout)
