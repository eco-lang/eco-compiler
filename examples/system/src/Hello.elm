module Hello exposing (main)

{-| Hello world: prints a greeting to stdout, to show the shape of a small `eco/system` program.

    eco make src/Hello.elm --output=hello && ./hello
    or: eco run src/Hello.elm

Both are run from the folder that holds `elm.json`. The first builds an executable and starts it;
`eco run` compiles and runs the program in one step and leaves no executable behind.

The program is made with `System.simpleProgram`: it is given a `System.Environment`, which holds
its standard streams, runs one task, and ends.

-}

import Stream
import System


{-| The program: a single task that writes the greeting to stdout.
-}
main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env -> Stream.logLine "Hello World!" env.stdout)
