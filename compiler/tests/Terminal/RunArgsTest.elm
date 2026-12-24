module Terminal.RunArgsTest exposing (suite)

{-| Checks the command line of `eco run`: `Terminal.Run.parse`, which splits the
arguments at the first `--` and parses the part before it with the chompers of
`eco make`, and `Terminal.Run.errorNote`, which points at `--` when an argument
was probably meant for the program. Without these tests a program argument could
be taken for one of eco's flags, `-O` could stop reaching the optimization level,
or a flag that only `eco make` has, such as `--output`, could be accepted by
`eco run`, with nothing else failing.

There is no fixture: each test parses a literal command line. `FlagsData`
holds functions, so the tests compare fields, never whole records; settings are
applied to `Config.default`, whose optimization level is 2.

What the tests establish:

  - One `.elm` file gives neither `--debug` nor `--optimize` (dev mode) and the
    output `Make.Run []`.
  - Arguments after `--` reach `Make.Run` untouched, and an `-O3` among them does
    not set the level; `-O1` before `--` does.
  - `--debug` with `--optimize`, `--no-cache` and repeated `--local-package` are
    read.
  - `--builddir=dev` is a bad value.
  - `--output` and `--report` are unknown flags. For `--output` there is a note
    about `--`.
  - `--split-codegen` and `--parallel-opt` are accepted and keep their values.
  - No file, two files, a file only after `--` and a file that is not `.elm`
    are argument errors. Two files get the note and no file gets none; the note
    is not checked for the other two.

Among what is not tested: `--config`, `--stats`, and the text of the note.

-}

import Compiler.Config as Config
import Compiler.Elm.Package as Pkg
import Expect
import Terminal.Make as Make
import Terminal.Run as Run
import Terminal.Terminal.Internal exposing (Error(..), FlagError(..))
import Test exposing (Test, describe, test)


{-| The `eco run` command-line tests.
-}
suite : Test
suite =
    describe "eco run command line"
        [ test "one file, dev" <|
            \_ ->
                parsed [ "src/Main.elm" ]
                    |> Result.map (\( path, f ) -> ( path, ( f.debug, f.optimize ), f.output ))
                    |> Expect.equal (Ok ( "src/Main.elm", ( False, False ), Just (Make.Run []) ))
        , test "guest flags untouched" <|
            \_ ->
                parsed [ "src/Main.elm", "--optimize", "--", "--optimize", "-O3", "x" ]
                    |> Result.map (\( _, f ) -> ( f.optimize, f.output, (settingsOf f).native.optLevel ))
                    |> Expect.equal (Ok ( True, Just (Make.Run [ "--optimize", "-O3", "x" ]), 2 ))
        , test "-O before --" <|
            \_ ->
                parsed [ "-O1", "src/Main.elm" ]
                    |> Result.map (\( _, f ) -> (settingsOf f).native.optLevel)
                    |> Expect.equal (Ok 1)
        , test "--debug --optimize" <|
            \_ ->
                parsed [ "src/Main.elm", "--debug", "--optimize" ]
                    |> Result.map (\( _, f ) -> ( f.debug, f.optimize ))
                    |> Expect.equal (Ok ( True, True ))
        , test "--no-cache" <|
            \_ ->
                parsed [ "src/Main.elm", "--no-cache" ]
                    |> Result.map (\( _, f ) -> f.noCache)
                    |> Expect.equal (Ok True)
        , test "repeatable local package" <|
            \_ ->
                parsed [ "src/Main.elm", "--local-package=eco/kernel=../k", "--local-package", "eco/system=../s" ]
                    |> Result.map (\( _, f ) -> List.map (Tuple.mapFirst Pkg.toChars) f.localPackage)
                    |> Expect.equal (Ok [ ( "eco/kernel", "../k" ), ( "eco/system", "../s" ) ])
        , test "--builddir=dev refused" <|
            \_ ->
                case Run.parse [ "src/Main.elm", "--builddir=dev" ] of
                    Err (BadFlag (FlagWithBadValue "builddir" "dev" _)) ->
                        Expect.pass

                    other ->
                        Expect.fail ("expected a bad builddir value, got " ++ describeResult other)
        , test "--output refused" <|
            \_ ->
                case Run.parse [ "src/Main.elm", "--output=x" ] of
                    Err ((BadFlag (FlagUnknown "--output=x" _)) as err) ->
                        Run.errorNote err |> List.isEmpty |> Expect.equal False

                    other ->
                        Expect.fail ("expected --output=x to be unknown, got " ++ describeResult other)
        , test "--report refused" <|
            \_ ->
                case Run.parse [ "src/Main.elm", "--report=json" ] of
                    Err (BadFlag (FlagUnknown _ _)) ->
                        Expect.pass

                    other ->
                        Expect.fail ("expected --report to be unknown, got " ++ describeResult other)
        , test "split settings accepted" <|
            \_ ->
                parsed [ "src/Main.elm", "--split-codegen=8", "--parallel-opt=dev" ]
                    |> Result.map (\( _, f ) -> ( (settingsOf f).native.splitCodegen, (settingsOf f).native.parallelOpt ))
                    |> Expect.equal (Ok ( 8, Config.ParallelDev ))
        , test "no file" <|
            \_ ->
                case Run.parse [] of
                    Err ((BadArgs _) as err) ->
                        Run.errorNote err |> Expect.equal []

                    other ->
                        Expect.fail ("expected an argument error, got " ++ describeResult other)
        , test "two files" <|
            \_ ->
                case Run.parse [ "a.elm", "b.elm" ] of
                    Err ((BadArgs _) as err) ->
                        Run.errorNote err |> List.isEmpty |> Expect.equal False

                    other ->
                        Expect.fail ("expected an argument error, got " ++ describeResult other)
        , test "only guest args" <|
            \_ -> Run.parse [ "--", "x.elm" ] |> isArgError |> Expect.equal True
        , test "not an elm file" <|
            \_ -> Run.parse [ "Main.js" ] |> isArgError |> Expect.equal True
        ]


{-| Returns the path and the flags' fields that `Run.parse` gives, or its error
as `describeResult` words it.
-}
parsed : List String -> Result String ( String, Make.FlagsData )
parsed strings =
    case Run.parse strings of
        Ok ( path, Make.Flags f ) ->
            Ok ( path, f )

        Err err ->
            Err (describeResult (Err err))


{-| Returns `Config.default` with the settings of the flags applied.
-}
settingsOf : Make.FlagsData -> Config.EcoConfig
settingsOf f =
    List.foldl (\set c -> set c) Config.default f.settings


{-| Returns whether the result is an argument error.
-}
isArgError : Result Error a -> Bool
isArgError result =
    case result of
        Err (BadArgs _) ->
            True

        _ ->
            False


{-| Returns a short description of a parse result, for failure messages.
-}
describeResult : Result Error a -> String
describeResult result =
    case result of
        Ok _ ->
            "Ok"

        Err (BadArgs errs) ->
            "BadArgs (" ++ String.fromInt (List.length errs) ++ ")"

        Err (BadFlag (FlagWithValue name _)) ->
            "with value: " ++ name

        Err (BadFlag (FlagWithBadValue name value _)) ->
            "bad value: " ++ name ++ " " ++ value

        Err (BadFlag (FlagWithNoValue name _)) ->
            "no value: " ++ name

        Err (BadFlag (FlagUnknown string _)) ->
            "unknown: " ++ string

        Err (BadFlag (FlagRepeated name)) ->
            "repeated: " ++ name
