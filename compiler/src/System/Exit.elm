module System.Exit exposing
    ( ExitCode(..)
    , exitWith, exitSuccess, exitFailure
    )

{-| Lets a task end the compiler's own process with an exit code, the number a
process hands back when it ends to say whether it succeeded. By convention 0
means success and any other number means failure.

The process ends at once, without waiting for work still in progress, as
`System.exitWithCode` of eco/system describes. The tasks here therefore never
succeed, and their type lets them stand where a task of any result is expected.


# Exit Codes

@docs ExitCode


# Exiting the Process

@docs exitWith, exitSuccess, exitFailure

-}

import System
import System.Crash exposing (crash)
import Task exposing (Task)


{-| The outcome a process reports when it ends.

`ExitSuccess` stands for exit code 0.

`ExitFailure` carries the exit code. Nothing stops the code from being 0, and
`exitWith` then reports success.

-}
type ExitCode
    = ExitSuccess
    | ExitFailure Int


{-| Creates a task that ends the process with `exitCode`.

If `System.exitWithCodeTask` completes instead of ending the process, as it does
when a native program is embedded in a host application, the program crashes.

-}
exitWith : ExitCode -> Task Never a
exitWith exitCode =
    let
        code : Int
        code =
            case exitCode of
                ExitSuccess ->
                    0

                ExitFailure int ->
                    int
    in
    System.exitWithCodeTask code
        |> Task.map (\_ -> crash "exitWith: process should have exited")


{-| A task that ends the process with exit code 1, which reports failure.
-}
exitFailure : Task Never a
exitFailure =
    exitWith (ExitFailure 1)


{-| A task that ends the process with exit code 0, which reports success.
-}
exitSuccess : Task Never a
exitSuccess =
    exitWith ExitSuccess
