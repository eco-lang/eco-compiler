module SystemEnvironmentStdioSharedTest exposing (main)

{-| The standard output that `System.environment` gives must be the same stream as the one in the
flags. The program writes to the two in turn, waiting for each write, and the four lines must come
out in the order they were made.
-}

-- CHECK: one
-- CHECK-NEXT: two
-- CHECK-NEXT: three
-- CHECK-NEXT: four
-- EXIT: 0

import Stream
import System
import Task


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\flags ->
            System.environment
                |> Task.andThen
                    (\env ->
                        Stream.writeLine "one" flags.stdout
                            |> Task.andThen (\_ -> Stream.writeLine "two" env.stdout)
                            |> Task.andThen (\_ -> Stream.writeLine "three" flags.stdout)
                            |> Task.andThen (\_ -> Stream.writeLine "four" env.stdout)
                    )
        )
