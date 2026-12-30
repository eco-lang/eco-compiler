module ExitRun exposing (main)

{-| A program whose exit status is chosen by its arguments, for the tests that eco-run passes on
the status of the program it runs. It prints a line, then ends: `now <n>` exits with `n` at once
through `System.exitWithCodeTask`, `set <n>` sets the exit code and lets the program finish, and
anything else sets 2.
-}

import Stream
import System
import Task


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env ->
            Stream.logLine "exiting" env.stdout
                |> Task.andThen
                    (\_ ->
                        case List.drop 1 env.args of
                            [ "now", code ] ->
                                System.exitWithCodeTask (Maybe.withDefault 2 (String.toInt code))

                            [ "set", code ] ->
                                System.setExitCode (Maybe.withDefault 2 (String.toInt code))

                            _ ->
                                System.setExitCode 2
                    )
        )
