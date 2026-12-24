module SystemExitTaskCodeTest exposing (main)

{-| `System.exitWithCodeTask 7`, run in the middle of a chain of tasks, must end the program at once
with status 7. The write after it must not run.
-}

-- CHECK: before exit
-- CHECK-NOT: after exit
-- EXIT: 7

import Stream
import System
import Task


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env ->
            Stream.writeLine "before exit" env.stdout
                |> Task.andThen (\_ -> System.exitWithCodeTask 7)
                |> Task.andThen (\_ -> Stream.writeLine "after exit" env.stdout)
        )
