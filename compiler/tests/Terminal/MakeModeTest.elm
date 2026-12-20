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
  - `runLevel`: an optimized-mode build at the default level hands eco-run the
    code `-2` (`--optimize`) and a dev-mode or debug-mode build at its default
    level the code `-1` (no level); both tier (user ruling U8,
    plans/eco-run-tiering-10-switch-on.md). Every other level is handed over
    itself. Without it `eco run --optimize` could go back to plain `-O2`, plain
    `eco run` to untiered `-O0`, or an explicit `-O<n>` could start tiering.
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
        , describe "runLevel: the level eco run hands to eco-run"
            [ test "optimized mode at the default level asks for --optimize (code -2)" <|
                \_ -> Make.runLevel (Make.Prod { debugAllowed = False }) Config.defaultNative |> Expect.equal -2
            , test "optimized mode with Debug allowed asks for --optimize too" <|
                \_ -> Make.runLevel (Make.Prod { debugAllowed = True }) Config.defaultNative |> Expect.equal -2
            , test "optimized mode at -O1 passes 1" <|
                \_ -> Make.runLevel (Make.Prod { debugAllowed = False }) (nativeAt 1) |> Expect.equal 1
            , test "optimized mode at -O3 passes 3" <|
                \_ -> Make.runLevel (Make.Prod { debugAllowed = False }) (nativeAt 3) |> Expect.equal 3
            , test "dev mode at its level 0 sends no level (code -1)" <|
                \_ -> Make.runLevel Make.Dev (nativeAt 0) |> Expect.equal -1
            , test "dev mode at the dev defaults' own level sends no level" <|
                \_ -> Make.runLevel Make.Dev Config.devDefaults.native |> Expect.equal -1
            , test "debug mode at its level 0 sends no level" <|
                \_ -> Make.runLevel Make.Debug (nativeAt 0) |> Expect.equal -1
            , test "dev mode at -O1 passes 1" <|
                \_ -> Make.runLevel Make.Dev (nativeAt 1) |> Expect.equal 1
            , test "optimized mode at -O0 passes 0, not the dev code" <|
                \_ -> Make.runLevel (Make.Prod { debugAllowed = False }) (nativeAt 0) |> Expect.equal 0
            , test "dev mode at -O2 passes 2, not --optimize" <|
                \_ -> Make.runLevel Make.Dev (nativeAt 2) |> Expect.equal 2
            , test "debug mode at -O2 passes 2" <|
                \_ -> Make.runLevel Make.Debug (nativeAt 2) |> Expect.equal 2
            ]
        ]


{-| The default native settings at another level.
-}
nativeAt : Int -> Config.NativeConfig
nativeAt level =
    let
        native : Config.NativeConfig
        native =
            Config.defaultNative
    in
    { native | optLevel = level }


boolStr : Bool -> String
boolStr b =
    if b then
        "1"

    else
        "0"
