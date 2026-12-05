module Builder.Eco.ConfigTest exposing (suite)

{-| Checks the settings that the environment and the `eco make` command line set
(`Builder.Eco.Config.subset` and `diagnostics`, plans/native-options-tidy-up.md
step 4). Without these tests a variable could be renamed without its flag, a
diagnostic could leave its `ECO_REPORT_` / `ECO_VALIDATE_` grouping, a retired
variable could still be read, or a value could be accepted out of range, with
nothing else failing. Reading the environment itself is IO and is not tested
here.

There is no fixture: each test runs a setting's `parse` on a literal value and
applies the change to `Config.default`.

What the tests establish:

  - Every setting of `subset` has a flag, every one of `diagnostics` has none,
    and every diagnostic's variable starts `ECO_REPORT_` or `ECO_VALIDATE_`.
  - No variable is read twice, and no variable of `retired` is read; each
    retired variable that names a replacement variable names one that is read.
  - `ECO_OPT_LEVEL` takes auto or 0 to 3 and refuses 4, -1 and `two`;
    `ECO_SPLIT_CODEGEN` refuses a negative count; `ECO_PARALLEL_OPT` takes
    `dev` in any case.
  - A switch takes `1`, `TRUE`, `yes` and `on`, and `0`, `false`, `no` and
    `off`, and refuses anything else.
  - `ECO_REPORT_BORROW` and `ECO_VALIDATE_BORROW` also switch borrow inference
    on; `ECO_REPORT_CTOR` takes a path and `0` unsets it.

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
            , test "PR native environment settings are retired with actionable replacements" <|
                \_ ->
                    [ ( "ECO_MLIR_SPLIT", "set native.splitCodegen=1 to disable splitting in eco-config.json" )
                    , ( "ECO_OBJ_CACHE", "use ECO_OBJECT_CACHE" )
                    , ( "ECO_OBJ_CACHE_DIR", "set native.cacheDirectory in eco-config.json" )
                    , ( "ECO_OBJ_CACHE_MAX_SIZE", "set native.cacheMaxBytes in eco-config.json" )
                    , ( "ECO_SPLIT_MIN_FUNCS", "set native.splitMinFunctions in eco-config.json" )
                    , ( "ECO_SPLIT_LPT", "set native.splitLpt in eco-config.json" )
                    , ( "ECO_SPLIT_KEEP_LEAF_CAP_COPIES", "set native.splitKeepLeafCapCopies in eco-config.json" )
                    , ( "ECO_SPLIT_IMPORT_LEAF_MAX_OPS", "set native.splitImportLeafMaxOps in eco-config.json" )
                    , ( "ECO_SPLIT_SOLO_INLINE_THRESHOLD", "set native.splitSoloInlineThreshold in eco-config.json" )
                    , ( "ECO_DARWIN_USE_CLANG", "set native.darwinUseClang in eco-config.json" )
                    ]
                        |> List.filter (\entry -> not (List.member entry EcoConfig.retired))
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
                    List.map (\v -> applyEnv "ECO_OPT_LEVEL" v |> Maybe.map (.native >> .optLevel)) [ "0", " 3 ", "4", "-1", "two", " Auto " ]
                        |> Expect.equal [ Just 0, Just 3, Nothing, Nothing, Nothing, Just -1 ]
            , test "CLI overrides environment which overrides project configuration" <|
                \_ ->
                    let
                        file =
                            { default | native = { native | optLevel = 1, cacheEnabled = False } }

                        apply value cfg =
                            EcoConfig.subset
                                |> List.filter (\setting -> setting.env == "ECO_OPT_LEVEL")
                                |> List.head
                                |> Maybe.andThen (\setting -> setting.parse value)
                                |> Maybe.map (\set -> set cfg)
                                |> Maybe.withDefault cfg
                    in
                    file
                        |> apply "3"
                        |> apply "auto"
                        |> .native
                        |> (\settings -> ( settings.optLevel, settings.cacheEnabled ))
                        |> Expect.equal ( -1, False )
            , test "native object cache accepts only boolean words" <|
                \_ ->
                    [ applyEnv "ECO_OBJECT_CACHE" "off" |> Maybe.map (.native >> .cacheEnabled)
                    , applyEnv "ECO_OBJECT_CACHE" "on" |> Maybe.map (.native >> .cacheEnabled)
                    , applyEnv "ECO_OBJECT_CACHE" "maybe" |> Maybe.map (.native >> .cacheEnabled)
                    ]
                        |> Expect.equal [ Just False, Just True, Nothing ]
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


{-| Every variable `subset` and `diagnostics` read.
-}
readVars : List String
readVars =
    List.map .env (EcoConfig.subset ++ EcoConfig.diagnostics)


{-| The variable a retired variable's replacement text names, when it is
`use ECO_...` (the rest names a key of `eco-config.json`).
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


{-| `Config.default` changed as the setting read from `var` changes it for the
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


default : Config.EcoConfig
default =
    Config.default


native : Config.NativeConfig
native =
    Config.defaultNative
