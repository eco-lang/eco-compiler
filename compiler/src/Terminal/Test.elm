module Terminal.Test exposing
    ( forward
    , Lookup(..), Decision(..), decide, binaryName
    )

{-| `eco test`: hands the command line over to `eco-test`, the test runner that
ships next to `eco` (`eco-test/`, plans/eco-0.3.0-elm-explorations-09-eco-test-front-end.md,
Design 8).

The hand-over is decided before `Terminal.Terminal.app` sees the arguments, by
`System.IO.runOrHandOver`, because starting a process is a command and the
compiler's commands are tasks. So `eco test --help` shows eco-test's help, and
every argument after `test` reaches eco-test unchanged.

`eco-test` is `$ECO_TEST_BIN` when that is set, and otherwise `eco-test` (with
`.exe` on Windows) in the directory that holds the running `eco`.


# Dispatch

@docs forward


# The Pure Part

@docs Lookup, Decision, decide, binaryName

-}

import System
import System.Exit as Exit
import System.IO as IO
import Task exposing (Task)
import Utils.Main as Utils


{-| The dispatch task of `eco`'s `main`: `Just ( eco-test, arguments )` when
the first argument is `test`, and `Nothing` for every other command line, which
`Terminal.Terminal.app` then runs.

When the first argument is `test` and `eco-test` is not found, it prints where
it looked to standard error and exits with code 1.

-}
forward : Task Never (Maybe ( String, List String ))
forward =
    Utils.envGetArgs
        |> Task.andThen
            (\args ->
                case args of
                    "test" :: _ ->
                        lookup |> Task.andThen (\found -> act (decide args found))

                    _ ->
                        Task.succeed Nothing
            )


{-| Carries out a decision: hands over, does nothing, or reports a missing
`eco-test` and exits with code 1.
-}
act : Decision -> Task Never (Maybe ( String, List String ))
act decision =
    case decision of
        NotTest ->
            Task.succeed Nothing

        HandOver program arguments ->
            Task.succeed (Just ( program, arguments ))

        Missing places ->
            IO.writeLn IO.stderr ("eco-test is not installed next to eco (looked in " ++ String.join ", " places ++ ")")
                |> Task.andThen (\() -> Exit.exitFailure)


{-| Where `eco-test` is: `$ECO_TEST_BIN` when that is set, else the directory
of the running program.
-}
lookup : Task Never Lookup
lookup =
    Utils.envLookupEnv "ECO_TEST_BIN"
        |> Task.andThen
            (\fromEnv ->
                case fromEnv of
                    Just path ->
                        probe path

                    Nothing ->
                        IO.environment
                            |> Task.andThen
                                (\env ->
                                    Utils.nodeGetDirname
                                        |> Task.andThen (\dir -> probe (Utils.fpCombine dir (binaryName env.platform)))
                                )
            )


{-| `Found path` when a file is at `path`, else `NotFound [ path ]`.
-}
probe : String -> Task Never Lookup
probe path =
    Utils.dirDoesFileExist path
        |> Task.map
            (\exists ->
                if exists then
                    Found path

                else
                    NotFound [ path ]
            )



-- ====== THE PURE PART ======


{-| Where the search for `eco-test` ended: the executable found, or the places
looked in.
-}
type Lookup
    = Found String
    | NotFound (List String)


{-| What `eco` does with its command line: run it itself (`NotTest`), hand it
over to `eco-test` with the arguments after `test` (`HandOver`), or report that
`eco-test` is missing (`Missing`, with the places looked in).
-}
type Decision
    = NotTest
    | HandOver String (List String)
    | Missing (List String)


{-| Decides what to do with the arguments `args` (without the program name),
given where `eco-test` was found. Only a first argument of exactly `test` is
the test command; the arguments after it are handed over unchanged, `--help`
included.
-}
decide : List String -> Lookup -> Decision
decide args found =
    case args of
        "test" :: rest ->
            case found of
                Found program ->
                    HandOver program rest

                NotFound places ->
                    Missing places

        _ ->
            NotTest


{-| The file name of `eco-test` on `platform`: `eco-test.exe` on Windows and
`eco-test` elsewhere.
-}
binaryName : System.Platform -> String
binaryName platform =
    case platform of
        System.Win32 ->
            "eco-test.exe"

        _ ->
            "eco-test"
