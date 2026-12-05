module Terminal.MakeSettingFlagsTest exposing (suite)

{-| Checks the compiler-setting flags of `eco make` (plans/native-options-tidy-up.md
step 5): `Terminal.Make.settingsChomper`, the flags `Terminal.Make.addSettingFlags`
declares, and the `-O` alias that `Chomp.expandShortFlags` rewrites with
`Terminal.Make.shortFlags`. Without these tests a flag could be declared but
never read, read with another meaning than its environment variable, or `-O`
could stop reaching `--opt-level`, with nothing else failing.

There is no fixture: each test chomps a literal command line, as `eco make`
does, after `expandShortFlags` and followed by `checkForUnknownFlags` over the
declared setting flags, and applies the changes it gives to `Config.default`.

What the tests establish:

  - `--opt-level=1`, `-O1`, `-O=1` and `-O 1` all set `native.optLevel` to 1,
    and `-O` at the end with no value fails as a flag with no value.
  - `--split-codegen`, `--parallel-opt`, `--mono-engine`, `--mono-lss`,
    `--inline-threshold` and `--borrow=rc` each set their settings.
  - The switches `--inline-report` and `--mono-lss-report` turn their reports on.
  - A value out of range (`--opt-level=4`) or not a word the setting knows
    (`--parallel-opt=fast`) fails as a bad value.
  - An unknown short flag (`-Z`) is still refused as unknown.
  - No setting flag given changes nothing.

Among what is not tested: the help text and the order of the declared flags.

-}

import Compiler.Config as Config
import Expect
import Terminal.Make as Make
import Terminal.Terminal.Chomp as Chomp
import Terminal.Terminal.Internal exposing (Error(..), FlagError(..), Flags(..))
import Test exposing (Test, describe, test)


{-| The setting-flag tests.
-}
suite : Test
suite =
    describe "eco make setting flags"
        [ describe "-O and --opt-level"
            [ test "--opt-level=1" <| \_ -> optLevelOf [ "--opt-level=1" ] |> Expect.equal (Ok 1)
            , test "-O1" <| \_ -> optLevelOf [ "-O1" ] |> Expect.equal (Ok 1)
            , test "-O=1" <| \_ -> optLevelOf [ "-O=1" ] |> Expect.equal (Ok 1)
            , test "-O 1, with a positional argument after" <| \_ -> optLevelOf [ "-O", "1", "Main.elm" ] |> Expect.equal (Ok 1)
            , test "a lone -O at the end has no value" <| \_ -> optLevelOf [ "Main.elm", "-O" ] |> Expect.equal (Err "no value: opt-level")
            , test "--opt-level=auto restores mode-dependent optimization" <| \_ -> optLevelOf [ "--opt-level=auto" ] |> Expect.equal (Ok -1)
            , test "--opt-level=4 is out of range" <| \_ -> optLevelOf [ "--opt-level=4" ] |> Expect.equal (Err "bad value: opt-level 4")
            , test "without a flag the default stays" <| \_ -> optLevelOf [ "Main.elm" ] |> Expect.equal (Ok Config.default.native.optLevel)
            ]
        , describe "the other settings"
            [ test "--object-cache=off" <|
                \_ -> settingsOf [ "--object-cache=off" ] |> Result.map (.native >> .cacheEnabled) |> Expect.equal (Ok False)
            , test "--object-cache=maybe is rejected" <|
                \_ -> settingsOf [ "--object-cache=maybe" ] |> Result.map (\_ -> ()) |> Expect.equal (Err "bad value: object-cache maybe")
            , test "--split-codegen=8" <|
                \_ -> settingsOf [ "--split-codegen=8" ] |> Result.map (.native >> .splitCodegen) |> Expect.equal (Ok 8)
            , test "--parallel-opt=dev" <|
                \_ -> settingsOf [ "--parallel-opt=dev" ] |> Result.map (.native >> .parallelOpt) |> Expect.equal (Ok Config.ParallelDev)
            , test "--parallel-opt=fast is a bad value" <|
                \_ -> settingsOf [ "--parallel-opt=fast" ] |> Result.map (\_ -> ()) |> Expect.equal (Err "bad value: parallel-opt fast")
            , test "--mono-engine=subst" <|
                \_ -> settingsOf [ "--mono-engine=subst" ] |> Result.map (.mono >> .engine) |> Expect.equal (Ok Config.EngineSubst)
            , test "--mono-lss=off" <|
                \_ -> settingsOf [ "--mono-lss=off" ] |> Result.map (.mono >> .lss >> .enabled) |> Expect.equal (Ok False)
            , test "--inline-threshold=20 sets all three budgets" <|
                \_ ->
                    settingsOf [ "--inline-threshold=20" ]
                        |> Result.map (\c -> ( c.inline.preMonoThreshold, c.inline.postMonoThreshold, c.inline.etaThreshold ))
                        |> Expect.equal (Ok ( 20, 20, 20 ))
            , test "--borrow=rc" <|
                \_ ->
                    settingsOf [ "--borrow=rc" ]
                        |> Result.map (\c -> ( c.borrow.enabled, c.borrow.reify ))
                        |> Expect.equal (Ok ( True, Config.RRc ))
            , test "--inline-report and --mono-lss-report are switches" <|
                \_ ->
                    settingsOf [ "--inline-report", "--mono-lss-report" ]
                        |> Result.map (\c -> ( c.inline.report, c.mono.lss.report ))
                        |> Expect.equal (Ok ( True, True ))
            , test "an unknown short flag is refused" <|
                \_ -> settingsOf [ "-Z" ] |> Result.map (\_ -> ()) |> Expect.equal (Err "unknown: -Z")
            ]
        ]


{-| The `native.optLevel` that `settingsOf strings` gives.
-}
optLevelOf : List String -> Result String Int
optLevelOf strings =
    settingsOf strings |> Result.map (.native >> .optLevel)


{-| Chomps `strings` as `eco make` chomps its setting flags, and applies the
changes they give to `Config.default`, or renders the failure.
-}
settingsOf : List String -> Result String Config.EcoConfig
settingsOf strings =
    Chomp.chomp Nothing
        (Chomp.expandShortFlags Make.shortFlags strings)
        [ \suggest _ -> ( suggest, Ok () ) ]
        (Make.settingsChomper
            |> Chomp.andThen
                (\value ->
                    Chomp.checkForUnknownFlags (Make.addSettingFlags FDone)
                        |> Chomp.map (\_ -> value)
                )
        )
        |> Tuple.second
        |> Result.map (\( _, sets ) -> List.foldl (\set c -> set c) Config.default sets)
        |> Result.mapError describeError


{-| Renders a chomp error as its kind followed by the flag name (and the bad
value, for a bad value), or, for an unknown flag, the unknown string.
-}
describeError : Error -> String
describeError error =
    case error of
        BadArgs _ ->
            "bad args"

        BadFlag (FlagWithValue name _) ->
            "with value: " ++ name

        BadFlag (FlagWithBadValue name value _) ->
            "bad value: " ++ name ++ " " ++ value

        BadFlag (FlagWithNoValue name _) ->
            "no value: " ++ name

        BadFlag (FlagUnknown string _) ->
            "unknown: " ++ string

        BadFlag (FlagRepeated name) ->
            "repeated: " ++ name
