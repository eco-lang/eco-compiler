module Builder.Eco.ConfigTest exposing (suite)

{-| Checks the settings that the environment and the `eco make` command line set
(`Builder.Eco.Config.subset` and `diagnostics`). Without these tests a setting
could lose its flag, a diagnostic could leave its `ECO_REPORT_` /
`ECO_VALIDATE_` grouping, a retired variable could still be read, or a value
could be accepted out of range.

There is no fixture: the tests of names read the lists of settings, and the
tests of values run a setting's `parse` on a literal value and apply the change
to `Config.default`.

What the tests establish:

  - Every setting of `subset` has a flag, every one of `diagnostics` has none,
    and every diagnostic's variable starts `ECO_REPORT_` or `ECO_VALIDATE_`.
  - No variable is read twice, and no variable of `retired` is read; each
    retired variable that names a replacement variable names one that is read.
  - `ECO_OPT_LEVEL` takes 0 and 3 and refuses 4, -1 and `two`;
    `ECO_SPLIT_CODEGEN` refuses -1; `ECO_PARALLEL_OPT` takes `Dev`, `none` and
    `cgu`, and refuses `o1`.
  - The switch `ECO_REPORT_GC` takes `1`, `TRUE`, `yes` and `on`, and `0`,
    `false`, `no` and `off`, and refuses `maybe`.
  - `ECO_REPORT_BORROW` and `ECO_VALIDATE_BORROW` also switch borrow inference
    on; `ECO_REPORT_CTOR` takes a path and `0` unsets it.

Among what is not tested: reading the environment itself, the warnings for
refused values, and parsing the command line.

-}

import Builder.Eco.Config as EcoConfig
import Compiler.Config as Config
import Expect
import Test exposing (Test, describe, test)


{-| The environment and command-line setting tests.
-}
suite : Test
suite =
    describe "Builder.Eco.Config settings"
        [ describe "names"
            [ test "every subset setting has a flag" <|
                \_ ->
                    List.filter (\s -> s.flag == Nothing) EcoConfig.subset
                        |> List.map .env
                        |> Expect.equal []
            , test "no diagnostic has a flag" <|
                \_ ->
                    List.filter (\s -> s.flag /= Nothing) EcoConfig.diagnostics
                        |> List.map .env
                        |> Expect.equal []
            , test "every diagnostic is ECO_REPORT_ or ECO_VALIDATE_" <|
                \_ ->
                    EcoConfig.diagnostics
                        |> List.map .env
                        |> List.filter (\v -> not (String.startsWith "ECO_REPORT_" v || String.startsWith "ECO_VALIDATE_" v))
                        |> Expect.equal []
            , test "no variable is read twice" <|
                \_ ->
                    let
                        vars =
                            List.map .env (EcoConfig.subset ++ EcoConfig.diagnostics)
                    in
                    List.filter (\v -> List.length (List.filter ((==) v) vars) > 1) vars
                        |> Expect.equal []
            , test "no retired variable is read" <|
                \_ ->
                    List.map Tuple.first EcoConfig.retired
                        |> List.filter (\v -> List.member v readVars)
                        |> Expect.equal []
            , test "a retired variable's replacement variable is read" <|
                \_ ->
                    EcoConfig.retired
                        |> List.filterMap (\( _, instead ) -> replacementVar instead)
                        |> List.filter (\v -> not (List.member v readVars))
                        |> Expect.equal []
            ]
        , describe "values"
            [ test "ECO_OPT_LEVEL takes 0 to 3" <|
                \_ ->
                    List.map (\v -> applyEnv "ECO_OPT_LEVEL" v |> Maybe.map (.native >> .optLevel)) [ "0", " 3 ", "4", "-1", "two" ]
                        |> Expect.equal [ Just 0, Just 3, Nothing, Nothing, Nothing ]
            , test "ECO_SPLIT_CODEGEN refuses a negative count" <|
                \_ ->
                    List.map (\v -> applyEnv "ECO_SPLIT_CODEGEN" v |> Maybe.map (.native >> .splitCodegen)) [ "0", "12", "-1" ]
                        |> Expect.equal [ Just 0, Just 12, Nothing ]
            , test "ECO_PARALLEL_OPT takes a word in any case" <|
                \_ ->
                    List.map (\v -> applyEnv "ECO_PARALLEL_OPT" v |> Maybe.map (.native >> .parallelOpt)) [ "Dev", "none", "cgu", "o1" ]
                        |> Expect.equal [ Just Config.ParallelDev, Just Config.ParallelNone, Just Config.ParallelCgu, Nothing ]
            , test "a switch takes the on and off words only" <|
                \_ ->
                    List.map (\v -> applyEnv "ECO_REPORT_GC" v |> Maybe.map (.gc >> .report)) [ "1", "TRUE", "yes", "on", "0", "false", "no", "off", "maybe" ]
                        |> Expect.equal [ Just True, Just True, Just True, Just True, Just False, Just False, Just False, Just False, Nothing ]
            , test "ECO_REPORT_BORROW and ECO_VALIDATE_BORROW switch borrow inference on" <|
                \_ ->
                    [ applyEnv "ECO_REPORT_BORROW" "1" |> Maybe.map (\c -> ( c.borrow.enabled, c.borrow.report ))
                    , applyEnv "ECO_VALIDATE_BORROW" "1" |> Maybe.map (\c -> ( c.borrow.enabled, c.borrow.validate ))
                    ]
                        |> Expect.equal [ Just ( True, True ), Just ( True, True ) ]
            , test "ECO_REPORT_CTOR takes a path and 0 unsets it" <|
                \_ ->
                    [ applyEnv "ECO_REPORT_CTOR" "out.tsv" |> Maybe.map (.repr >> .census)
                    , applyEnv "ECO_REPORT_CTOR" "0" |> Maybe.map (.repr >> .census)
                    ]
                        |> Expect.equal [ Just (Just "out.tsv"), Just Nothing ]
            ]
        ]


{-| The variables that the settings of `subset` and `diagnostics` read.
-}
readVars : List String
readVars =
    List.map .env (EcoConfig.subset ++ EcoConfig.diagnostics)


{-| Returns the variable a retired variable's advice names first, when the advice
starts `use ECO_...`, without any `=value` after it. Other advice names a key of
`eco-config.json` and gives `Nothing`.
-}
replacementVar : String -> Maybe String
replacementVar instead =
    case String.words instead of
        "use" :: var :: _ ->
            if String.startsWith "ECO_" var then
                Just (List.head (String.split "=" var) |> Maybe.withDefault var)

            else
                Nothing

        _ ->
            Nothing


{-| Returns `Config.default` changed as the setting read from `var` changes it for the
value `raw`, or `Nothing` when no setting reads `var` or the value is refused.
-}
applyEnv : String -> String -> Maybe Config.EcoConfig
applyEnv var raw =
    EcoConfig.subset
        ++ EcoConfig.diagnostics
        |> List.filter (\s -> s.env == var)
        |> List.head
        |> Maybe.andThen (\s -> s.parse raw)
        |> Maybe.map (\set -> set Config.default)
