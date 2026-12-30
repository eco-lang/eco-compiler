module Terminal.MakeModeTest exposing (suite)

{-| Tests the build modes of `eco make` and `eco run`: how `--debug` and
`--optimize` resolve for each kind of output, which defaults each mode starts
from, which cache folder each mode uses, and which level `eco run` hands over.

Without these tests, `--optimize --debug` could be refused for native output or
accepted for JavaScript, a dev build could share the optimized build's cache
folder (so switching modes would recompile the project), or JavaScript output
could start using dev mode's defaults.

There is no fixture: outputs are made with `Terminal.Make.parseOutput` from
file names, and `eco run`'s with the constructor `Run`.

What the tests establish:

  - The `DesiredMode` of each of the four combinations of the two flags. Then for
    each combination, with native, `.mlir`, `.js` and `.html` output, `eco run`'s
    output `Run`, and no `--output`: whether it is refused, and the
    `SettingsMode`.
  - Dev mode starts from `Config.devDefaults` and optimized mode from
    `Config.default`.
  - Jar output is always in optimized mode, and allows `--optimize --debug`.
  - A native, MLIR or jar build keeps caches for the next build by default only
    without `--optimize`, and `eco run` always. For a jar that differs from what its
    mode's defaults say. A build's settings start from its mode's defaults with that
    value. With the wrong one, a build of everything would pay for caches that nothing
    reads, or each `eco run` would compile the whole program again.
  - `runLevel`: an optimized-mode build at the default level hands eco-run, the
    program that runs the MLIR, the code `-2` (`--optimize`), and a dev-mode or
    debug-mode build at its default level the code `-1` (no level). With either,
    eco-run by default _tiers_: it starts the program at `-O0` and compiles its
    hot parts again at `-O2`. Other levels are handed over as they are, and
    eco-run does not tier by itself at such a level. With the wrong number,
    `eco run --optimize` could run at plain `-O2`, `eco run` at untiered `-O0`,
    or an explicit level such as `-O1` could tier.
  - Optimized mode keeps the build dir; dev mode uses `dev` inside it, with and
    without `--builddir`. `--builddir` refuses `dev` and `jit-cache`, the folder
    of eco-run's cache, but accepts `devx`.

Among what is not tested: the output `/dev/null`.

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


{-| Tells whether an output of the named kind is native code or MLIR, or `eco run`'s
`Run`, which builds as native code does.
-}
isNative : String -> Bool
isNative kind =
    kind == "native" || kind == "mlir" || kind == "run"


{-| The four combinations of `--debug` and `--optimize`, each with the mode it gives.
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
        , describe "incrementalByDefault: off with --optimize, but always on for eco run"
            (List.concatMap
                (\( kind, out ) ->
                    List.map
                        (\( debug, optimize, mode ) ->
                            test (kind ++ " debug=" ++ boolStr debug ++ " optimize=" ++ boolStr optimize) <|
                                \_ ->
                                    Make.incrementalByDefault out mode
                                        |> Expect.equal (kind == "run" || not optimize)
                        )
                        flagRows
                )
                (( "jar", Make.parseOutput "app.jar" ) :: outputs)
            )
        , describe "startSettings: the mode's defaults, with incremental as incrementalByDefault has it"
            (List.concatMap
                (\( kind, out ) ->
                    List.map
                        (\( debug, optimize, mode ) ->
                            test (kind ++ " debug=" ++ boolStr debug ++ " optimize=" ++ boolStr optimize) <|
                                \_ ->
                                    let
                                        defaults : Config.EcoConfig
                                        defaults =
                                            Make.modeDefaults (Make.settingsMode out mode)
                                    in
                                    Make.startSettings out mode (Make.settingsMode out mode)
                                        |> Expect.equal { defaults | incremental = Make.incrementalByDefault out mode }
                        )
                        flagRows
                )
                (( "jar", Make.parseOutput "app.jar" ) :: outputs)
            )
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


{-| Returns the default native settings with `level` as their `optLevel`.
-}
nativeAt : Int -> Config.NativeConfig
nativeAt level =
    let
        native : Config.NativeConfig
        native =
            Config.defaultNative
    in
    { native | optLevel = level }


{-| Returns `"1"` for a flag that is given and `"0"` for one that is not, for test
names.
-}
boolStr : Bool -> String
boolStr b =
    if b then
        "1"

    else
        "0"
