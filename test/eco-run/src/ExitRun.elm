module ExitRun exposing (main)

{-| Prints a line, then ends by its arguments (plans/eco-run-jit-07-host-binary.md): `now <n>`
exits with `n` at once through `System.exitWithCodeTask`; `set <n>` sets the exit code and returns;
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
