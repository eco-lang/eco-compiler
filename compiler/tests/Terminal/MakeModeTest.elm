module Terminal.MakeModeTest exposing (suite)

{-| Tests the build modes of `eco make` (plans/dev-and-optimized-modes.md,
phase 1): how `--debug` and `--optimize` resolve for each kind of output, which
defaults each mode starts from, and which cache folder each mode uses.

Without these tests, `--optimize --debug` could be refused again for native
output or accepted for JavaScript, a dev build could share the optimized
build's cache folder (so switching modes would recompile the project), or
JavaScript output could start using dev mode's defaults.

There is no fixture: outputs are made with `Terminal.Make.parseOutput` from
file names.

What the tests establish:

  - Every row of the flag table, for native, `.mlir`, `.js` and `.html` output,
    for `eco run`'s output `Run` (plans/eco-run-jit-09-cli.md), and for no
    `--output`: the `DesiredMode`, whether the pair is refused, and
    the `SettingsMode`.
  - Dev mode starts from `Config.devDefaults` and optimized mode from
    `Config.default`.
  - Jar output is always in optimized mode, and allows `--optimize --debug`.
  - Optimized mode keeps the build dir; dev mode uses `dev` inside it, with and
    without `--builddir`; `--builddir dev` is refused.

-}

import Compiler.Config as Config
import Expect
import Terminal.Make as Make
import Test exposing (Test, describe, test)


{-| The `--output` values of the tests, by kind.
-}
outputs : List ( String, Maybe Make.Output )
outputs =
    [ ( "native", Make.parseOutput "app" )
    , ( "mlir", Make.parseOutput "app.mlir" )
    , ( "js", Make.parseOutput "app.js" )
    , ( "html", Make.parseOutput "app.html" )
    , ( "run", Just (Make.Run []) )
    , ( "none", Nothing )
    ]


{-| Whether an output of the named kind is native code or MLIR, or `eco run`'s
`Run`, which builds as native code does.
-}
isNative : String -> Bool
isNative kind =
    kind == "native" || kind == "mlir" || kind == "run"


{-| One row of the flag table: `--debug`, `--optimize`, and the mode they give.
-}
flagRows : List ( Bool, Bool, Make.DesiredMode )
flagRows =
    [ ( False, False, Make.Dev )
    , ( True, False, Make.Debug )
    , ( False, True, Make.Prod { debugAllowed = False } )
    , ( True, True, Make.Prod { debugAllowed = True } )
    ]


{-| The build-mode tests.
-}
suite : Test
suite =
    describe "Terminal.Make build modes"
        [ describe "getMode"
            (List.map
                (\( debug, optimize, mode ) ->
                    test ("debug=" ++ boolStr debug ++ " optimize=" ++ boolStr optimize) <|
                        \_ -> Make.getMode debug optimize |> Expect.equal mode
                )
                flagRows
            )
        , describe "--optimize --debug is refused only for output that is not native or MLIR"
            (List.concatMap
                (\( kind, out ) ->
                    List.map
                        (\( debug, optimize, mode ) ->
                            test (kind ++ " debug=" ++ boolStr debug ++ " optimize=" ++ boolStr optimize) <|
                                \_ ->
                                    Make.optimizeAndDebugConflict out mode
                                        |> Expect.equal (debug && optimize && not (isNative kind))
                        )
                        flagRows
                )
                outputs
            )
        , describe "settingsMode: dev mode is native or MLIR output without --optimize"
            (List.concatMap
                (\( kind, out ) ->
                    List.map
                        (\( debug, optimize, mode ) ->
                            test (kind ++ " debug=" ++ boolStr debug ++ " optimize=" ++ boolStr optimize) <|
                                \_ ->
                                    Make.settingsMode out mode
                                        |> Expect.equal
                                            (if isNative kind && not optimize then
                                                Make.DevSettings

                                             else
                                                Make.OptimizedSettings
                                            )
                        )
                        flagRows
                )
                outputs
            )
        , describe "jar output: always optimized mode, and --optimize --debug is allowed"
            (List.map
                (\( debug, optimize, mode ) ->
                    test ("jar debug=" ++ boolStr debug ++ " optimize=" ++ boolStr optimize) <|
                        \_ ->
                            ( Make.settingsMode (Make.parseOutput "app.jar") mode
                            , Make.optimizeAndDebugConflict (Make.parseOutput "app.jar") mode
                            )
                                |> Expect.equal ( Make.OptimizedSettings, False )
                )
                flagRows
            )
        , test "dev mode starts from Config.devDefaults" <|
            \_ -> Make.modeDefaults Make.DevSettings |> Expect.equal Config.devDefaults
        , test "optimized mode starts from Config.default" <|
            \_ -> Make.modeDefaults Make.OptimizedSettings |> Expect.equal Config.default
        , describe "modeBuildDir"
            [ test "optimized, no --builddir" <|
                \_ -> Make.modeBuildDir Make.OptimizedSettings Nothing |> Expect.equal Nothing
            , test "optimized, --builddir b" <|
                \_ -> Make.modeBuildDir Make.OptimizedSettings (Just "b") |> Expect.equal (Just "b")
            , test "dev, no --builddir" <|
                \_ -> Make.modeBuildDir Make.DevSettings Nothing |> Expect.equal (Just "dev")
            , test "dev, --builddir b" <|
                \_ -> Make.modeBuildDir Make.DevSettings (Just "b") |> Expect.equal (Just "b/dev")
            , test "--builddir dev is refused" <|
                \_ -> Make.parseBuildDir "dev" |> Expect.equal Nothing
            , test "--builddir devx is accepted" <|
                \_ -> Make.parseBuildDir "devx" |> Expect.equal (Just "devx")
            , test "--builddir jit-cache is refused" <|
                \_ -> Make.parseBuildDir "jit-cache" |> Expect.equal Nothing
            ]
        ]


boolStr : Bool -> String
boolStr b =
    if b then
        "1"

    else
        "0"
