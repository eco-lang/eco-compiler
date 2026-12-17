module ArgsRun exposing (main)

{-| Prints every guest argument, argv[0] included, one per line in brackets
(plans/eco-run-jit-07-host-binary.md).
-}

import Stream
import System


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env ->
            Stream.logLine (String.join "\n" (List.map (\a -> "[" ++ a ++ "]") env.args)) env.stdout
        )
