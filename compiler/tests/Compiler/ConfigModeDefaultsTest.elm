module Compiler.ConfigModeDefaultsTest exposing (suite)

{-| Tests that a build mode's defaults are a layer under the file, the
environment and the command line: `Config.decoderWith base` fills the keys
`eco-config.json` leaves out from `base`, and a setting that the file, an
`ECO_*` variable or a flag names overrides `base` for that setting alone.

Without these tests, a dev-mode default could be lost whenever a project has an
`eco-config.json` (if omitted keys came from `Config.default`), or override the
file's own settings (if dev mode were applied after decoding).

The layering tests use a test-only base, `testBase`, that differs from
`Config.default` in a top-level switch, a nested block, a doubly nested block,
the engine, `borrow.reify` and `native.optLevel`. The fixtures are short JSON
documents written inline.

What the tests establish:

  - An empty document decodes to `testBase`. A document that sets other keys
    of the same blocks keeps the values in which `testBase` differs, including
    `mono.engine` and `borrow.reify`.
  - A key the document sets wins over `testBase`, but an unrecognized engine
    or `reify` word keeps `testBase`'s value.
  - `Config.decoder` and `decoderWith Config.default` agree on an empty
    document.
  - `ECO_OPT_LEVEL` applied to `testBase` changes `native.optLevel` alone.
  - Dev mode's defaults are `Config.default` with `native.optLevel` 0, the
    nine switches of `frontEndSwitches` off and `incremental` on, and nothing
    else, so `inline.postMono` stays on. The cache key differs between the modes.
  - `incremental` has no part in the cache key, since a build with it off must not
    throw away the list of modules of a build with it on. The file sets it, and
    `ECO_INCREMENTAL` or the flag sets it both ways.
  - For those switches and `native.optLevel`, a value from the file wins over
    either mode's default. So does one from the environment or the command
    line, tested for `mono.lss.enabled` and `native.optLevel`.

-}

import Builder.Eco.Config as EcoConfig
import Compiler.Config as Config
import Compiler.Json.Decode as D
import Expect
import Test exposing (Test, describe, test)


{-| A base that differs from `Config.default` at several depths.
-}
testBase : Config.EcoConfig
testBase =
    let
        d =
            Config.default

        inline =
            d.inline

        mono =
            d.mono

        lss =
            mono.lss

        borrow =
            d.borrow

        native =
            d.native
    in
    { d
        | aggPromote = not d.aggPromote
        , inline = { inline | etaExpand = not inline.etaExpand, postMonoThreshold = 3 }
        , mono = { mono | engine = Config.EngineSubst, lss = { lss | enabled = not lss.enabled } }
        , borrow = { borrow | reify = Config.RRc }
        , native = { native | optLevel = 0 }
    }


{-| Returns what `Config.decoderWith base` reads from the JSON text `src`, or an
error message quoting `src`.
-}
decodeWith : Config.EcoConfig -> String -> Result String Config.EcoConfig
decodeWith base src =
    let
        decoder : D.Decoder () Config.EcoConfig
        decoder =
            Config.decoderWith base
    in
    D.fromByteString decoder src
        |> Result.mapError (\_ -> "eco-config did not decode: " ++ src)


{-| Returns `cfg` changed by the setting whose variable is `var`, given the value
`raw`, or `Nothing` when `subset` has no such setting or the value is refused. A
flag that takes a value is the same `Setting` as its variable.
-}
applySetting : String -> String -> Config.EcoConfig -> Maybe Config.EcoConfig
applySetting var raw cfg =
    EcoConfig.subset
        |> List.filter (\s -> s.env == var)
        |> List.head
        |> Maybe.andThen (\s -> s.parse raw)
        |> Maybe.map (\set -> set cfg)


{-| The layering tests, then the tests of dev mode's defaults.
-}
suite : Test
suite =
    describe "Config mode defaults"
        [ test "the base differs from Config.default" <|
            \_ -> testBase |> Expect.notEqual Config.default
        , test "an empty document decodes to the base" <|
            \_ -> decodeWith testBase "{}" |> Expect.equal (Ok testBase)
        , test "Config.decoder is decoderWith Config.default" <|
            \_ -> decodeWith Config.default "{}" |> Expect.equal (Ok Config.default)
        , test "keys a block leaves out keep the base's values" <|
            \_ ->
                decodeWith testBase
                    """{ "inline": { "preMonoThreshold": 7 }, "mono": { "lss": { "maxSetSize": 5 } }, "borrow": { "enabled": true }, "native": { "splitCodegen": 4 } }"""
                    |> Result.map
                        (\c ->
                            ( ( c.aggPromote, c.inline.etaExpand, c.inline.postMonoThreshold )
                            , ( c.mono.engine, c.mono.lss.enabled, c.borrow.reify )
                            , c.native.optLevel
                            )
                        )
                    |> Expect.equal
                        (Ok
                            ( ( testBase.aggPromote, testBase.inline.etaExpand, 3 )
                            , ( Config.EngineSubst, testBase.mono.lss.enabled, Config.RRc )
                            , 0
                            )
                        )
        , test "keys the document sets win over the base" <|
            \_ ->
                decodeWith testBase
                    ("""{ "aggPromote": """
                        ++ boolJson Config.default.aggPromote
                        ++ """, "inline": { "etaExpand": """
                        ++ boolJson Config.default.inline.etaExpand
                        ++ """ }, "mono": { "engine": "solver", "lss": { "enabled": """
                        ++ boolJson Config.default.mono.lss.enabled
                        ++ """ } }, "borrow": { "reify": "off" }, "native": { "optLevel": 2 } }"""
                    )
                    |> Result.map
                        (\c ->
                            ( ( c.aggPromote, c.inline.etaExpand, c.mono.engine )
                            , ( c.mono.lss.enabled, c.borrow.reify, c.native.optLevel )
                            )
                        )
                    |> Expect.equal
                        (Ok
                            ( ( Config.default.aggPromote, Config.default.inline.etaExpand, Config.EngineSolver )
                            , ( Config.default.mono.lss.enabled, Config.ROff, 2 )
                            )
                        )
        , test "an unrecognized engine or reify keeps the base's" <|
            \_ ->
                decodeWith testBase """{ "mono": { "engine": "nope" }, "borrow": { "reify": "nope" } }"""
                    |> Result.map (\c -> ( c.mono.engine, c.borrow.reify ))
                    |> Expect.equal (Ok ( Config.EngineSubst, Config.RRc ))
        , test "an environment or command-line setting changes that setting alone" <|
            \_ ->
                applySetting "ECO_OPT_LEVEL" "2" testBase
                    |> Expect.equal (Just (withOptLevel 2 testBase))
        , describe "dev mode's defaults"
            [ test "dev mode lowers at -O0, optimized mode at -O2" <|
                \_ ->
                    ( Config.devDefaults.native.optLevel, Config.default.native.optLevel )
                        |> Expect.equal ( 0, 2 )
            , test "dev mode turns the optimization-only front-end passes off, optimized mode on" <|
                \_ ->
                    ( frontEndSwitches Config.devDefaults, frontEndSwitches Config.default )
                        |> Expect.equal ( List.repeat 9 False, List.repeat 9 True )
            , test "dev mode keeps the post-mono inliner on" <|
                \_ -> Config.devDefaults.inline.postMono |> Expect.equal Config.default.inline.postMono
            , test "dev mode differs from optimized mode only in these settings" <|
                \_ ->
                    Config.devDefaults
                        |> withOptLevel Config.default.native.optLevel
                        |> withFrontEndSwitches True
                        |> withIncremental False
                        |> Expect.equal Config.default
            , test "the cache keys of the two modes differ" <|
                \_ -> Config.hash Config.devDefaults |> Expect.notEqual (Config.hash Config.default)
            , test "dev mode keeps caches for the next build, optimized mode does not" <|
                \_ ->
                    ( Config.devDefaults.incremental, Config.default.incremental )
                        |> Expect.equal ( True, False )
            , test "incremental has no part in the cache key" <|
                \_ ->
                    [ Config.default, Config.devDefaults ]
                        |> List.map (\cfg -> Config.hash (withIncremental True cfg) == Config.hash (withIncremental False cfg))
                        |> Expect.equal [ True, True ]
            , test "a file's incremental wins in either mode" <|
                \_ ->
                    [ decodeWith Config.default """{ "incremental": true }"""
                    , decodeWith Config.devDefaults """{ "incremental": false }"""
                    ]
                        |> List.map (Result.map .incremental)
                        |> Expect.equal [ Ok True, Ok False ]
            , test "ECO_INCREMENTAL or --incremental wins in either mode" <|
                \_ ->
                    [ applySetting "ECO_INCREMENTAL" "1" Config.default
                    , applySetting "ECO_INCREMENTAL" "on" Config.default
                    , applySetting "ECO_INCREMENTAL" "0" Config.devDefaults
                    , applySetting "ECO_INCREMENTAL" "off" Config.devDefaults
                    ]
                        |> List.map (Maybe.map .incremental)
                        |> Expect.equal [ Just True, Just True, Just False, Just False ]
            , test "a file's switches win in dev mode" <|
                \_ ->
                    decodeWith Config.devDefaults
                        """{ "mono": { "lss": { "enabled": true } }, "inline": { "etaExpand": true }, "bytesFusion": { "enabled": true }, "aggPromote": true, "ctorInline": true, "sretResults": true, "psplitParams": true, "sretFresh": true, "cafMemo": { "hoist": { "constData": true } } }"""
                        |> Result.map frontEndSwitches
                        |> Expect.equal (Ok (List.repeat 9 True))
            , test "a file's switches win in optimized mode" <|
                \_ ->
                    decodeWith Config.default
                        """{ "mono": { "lss": { "enabled": false } }, "inline": { "etaExpand": false }, "bytesFusion": { "enabled": false }, "aggPromote": false, "ctorInline": false, "sretResults": false, "psplitParams": false, "sretFresh": false, "cafMemo": { "hoist": { "constData": false } } }"""
                        |> Result.map frontEndSwitches
                        |> Expect.equal (Ok (List.repeat 9 False))
            , test "a file that sets other keys keeps dev mode's switches" <|
                \_ ->
                    decodeWith Config.devDefaults """{ "mono": { "lss": { "maxSetSize": 5 } }, "inline": { "postMonoThreshold": 3 }, "bytesFusion": {} }"""
                        |> Result.map frontEndSwitches
                        |> Expect.equal (Ok (List.repeat 9 False))
            , test "ECO_MONO_LSS or --mono-lss wins in either mode" <|
                \_ ->
                    [ applySetting "ECO_MONO_LSS" "on" Config.devDefaults
                    , applySetting "ECO_MONO_LSS" "off" Config.default
                    ]
                        |> List.map (Maybe.map (.mono >> .lss >> .enabled))
                        |> Expect.equal [ Just True, Just False ]
            , test "without eco-config.json settings, dev mode keeps -O0" <|
                \_ ->
                    decodeWith Config.devDefaults """{ "native": { "splitCodegen": 4 } }"""
                        |> Result.map (.native >> .optLevel)
                        |> Expect.equal (Ok 0)
            , test "a file's optLevel wins in dev mode" <|
                \_ ->
                    decodeWith Config.devDefaults """{ "native": { "optLevel": 2 } }"""
                        |> Result.map (.native >> .optLevel)
                        |> Expect.equal (Ok 2)
            , test "a file's optLevel 0 wins in optimized mode" <|
                \_ ->
                    decodeWith Config.default """{ "native": { "optLevel": 0 } }"""
                        |> Result.map (.native >> .optLevel)
                        |> Expect.equal (Ok 0)
            , test "ECO_OPT_LEVEL or -O wins in either mode" <|
                \_ ->
                    [ applySetting "ECO_OPT_LEVEL" "3" Config.devDefaults
                    , applySetting "ECO_OPT_LEVEL" "0" Config.default
                    ]
                        |> List.map (Maybe.map (.native >> .optLevel))
                        |> Expect.equal [ Just 3, Just 0 ]
            ]
        ]


{-| Returns `cfg` with `native.optLevel` set to `level`.
-}
withOptLevel : Int -> Config.EcoConfig -> Config.EcoConfig
withOptLevel level cfg =
    let
        native =
            cfg.native
    in
    { cfg | native = { native | optLevel = level } }


{-| Returns `cfg` with `incremental` set to `on`.
-}
withIncremental : Bool -> Config.EcoConfig -> Config.EcoConfig
withIncremental on cfg =
    { cfg | incremental = on }


{-| Returns the nine front-end optimization switches that dev mode turns off, in a
fixed order.
-}
frontEndSwitches : Config.EcoConfig -> List Bool
frontEndSwitches cfg =
    [ cfg.mono.lss.enabled
    , cfg.inline.etaExpand
    , cfg.bytesFusion.enabled
    , cfg.aggPromote
    , cfg.ctorInline
    , cfg.sretResults
    , cfg.psplitParams
    , cfg.sretFresh
    , cfg.cafMemo.hoist.constData
    ]


{-| Returns `cfg` with the nine settings of `frontEndSwitches` all set to `on`.
-}
withFrontEndSwitches : Bool -> Config.EcoConfig -> Config.EcoConfig
withFrontEndSwitches on cfg =
    let
        mono =
            cfg.mono

        lss =
            mono.lss

        inline =
            cfg.inline

        bytesFusion =
            cfg.bytesFusion

        cafMemo =
            cfg.cafMemo

        hoist =
            cafMemo.hoist
    in
    { cfg
        | mono = { mono | lss = { lss | enabled = on } }
        , inline = { inline | etaExpand = on }
        , bytesFusion = { bytesFusion | enabled = on }
        , aggPromote = on
        , ctorInline = on
        , sretResults = on
        , psplitParams = on
        , sretFresh = on
        , cafMemo = { cafMemo | hoist = { hoist | constData = on } }
    }


{-| Returns `b` as JSON writes it.
-}
boolJson : Bool -> String
boolJson b =
    if b then
        "true"

    else
        "false"
