module Terminal.Test exposing
    ( forward
    , Lookup(..), Decision(..), decide, binaryName
    )

{-| The tests of a project are run by a separate program, `eco-test`, so
`eco test` only has to find that program and hand the command line over to it.
This module does the finding and decides whether to hand over.

The child process must share `eco`'s standard input, output and error. Of the ways
to start a process, `ChildProcess.spawn` can share them, but it is a command, and
the work of `eco` is a task, which cannot perform one. (`ChildProcess.run` is a
task, but it collects the child's output instead.) So the hand-over is left to
`System.IO.runOrHandOver`, and this module gives the task that it performs first,
`forward`. The arguments after `test` are not looked at here, so
`eco test --help` asks eco-test for its help.

`eco-test` is the file `$ECO_TEST_BIN` names when that is set, even to an empty
string. Otherwise it is `eco-test` (with `.exe` on Windows) in the directory that
holds the running `eco`.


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


{-| A task that decides whether this run of `eco` is handed over, for
`System.IO.runOrHandOver`. It gives the path of `eco-test` and the arguments after
`test` when the first argument is `test`, and `Nothing` for every other command
line.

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


{-| Turns a decision into the result of `forward`, or reports a missing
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


{-| A task that looks for `eco-test` in one place: the path in `$ECO_TEST_BIN`
when that is set, and otherwise the directory of the running program.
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


{-| Returns `Found path` when there is a file at `path`, and `NotFound [ path ]`
otherwise. It does not check that the file can be executed.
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


{-| The outcome of the search for `eco-test`.

`Found` carries the path of the file found.

`NotFound` carries the paths looked at.

-}
type Lookup
    = Found String
    | NotFound (List String)


{-| What is to be done with a command line.

`NotTest` means that it is not the test command, so `eco` runs it itself.

`HandOver` means that the program it carries, `eco-test`, is to be run with the
arguments it carries, those after `test`.

`Missing` means that it is the test command but `eco-test` was not found. It
carries the paths looked at.

-}
type Decision
    = NotTest
    | HandOver String (List String)
    | Missing (List String)


{-| Decides what to do with the arguments `args` (without the program name),
given the outcome `found` of the search for `eco-test`. Only a first argument of
exactly `test` is the test command; the arguments after it are handed over
unchanged, `--help` included.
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


{-| Returns the file name of `eco-test` on `platform`: `eco-test.exe` on Windows
and `eco-test` elsewhere.
-}
binaryName : System.Platform -> String
binaryName platform =
    case platform of
        System.Win32 ->
            "eco-test.exe"

        _ ->
            "eco-test"
