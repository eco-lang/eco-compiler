module SystemExitTaskAfterWriteTest exposing (main)

{-| Output whose write has succeeded must not be lost when `System.exitWithCodeTask` ends the
program at once. The eco compiler relies on this.

The program writes 50,000 lines to standard output in one write, then a line to standard error, and
exits with status 3. The last of those lines and the line on standard error must be there.

-}

-- CHECK: line 1
-- CHECK: line 50000
-- CHECK: done
-- EXIT: 3

import Stream
import System
import Task


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env ->
            List.range 1 50000
                |> List.map (\i -> "line " ++ String.fromInt i)
                |> String.join "\n"
                |> (\text -> Stream.writeLine text env.stdout)
                |> Task.andThen (\_ -> Stream.writeLine "done" env.stderr)
                |> Task.andThen (\_ -> System.exitWithCodeTask 3)
        )
