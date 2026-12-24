module ArgsRun exposing (main)

{-| Prints every argument in `env.args`, the program name first, one per line in brackets.
test/eco-run/run-eco-run-tests.sh compares the lines with the arguments it passed, so an argument
that is empty or has a space in it shows as itself.
-}

import Stream
import System


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env ->
            Stream.logLine (String.join "\n" (List.map (\a -> "[" ++ a ++ "]") env.args)) env.stdout
        )
