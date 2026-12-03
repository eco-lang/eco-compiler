module Compiler.ConfigNativeTest exposing (suite)

{-| Checks the `native` settings of `eco-config.json` (`Compiler.Config.NativeConfig`,
plans/native-options-tidy-up.md step 2.1) and the five settings the decoder
used to ignore (step 3.1). Without these tests a file could set the backend
settings and have them dropped, an out-of-range level could reach the driver,
or a native setting could enter the cache key and rebuild every module when
only the lowering changed.

The fixtures are short JSON documents written inline, decoded with
`Config.decoder`.

What the tests establish:

  - No `native` object gives `Config.defaultNative`; a full one sets all three
    settings; an unknown `parallelOpt` word keeps the default.
  - `Config.clamp` brings `optLevel` 7 to 3 and `splitCodegen` -2 to 0 with a
    warning each, and leaves the default without one; a file's `optLevel` 7 is
    clamped to 3 (a file cannot hold a negative number).
  - `Config.hash` is the same whatever the native settings.
  - `list.report`, `cse.report`, `mono.diffDump`, `mono.validate` and
    `mono.stagingReport` decode from the file.

-}

import Compiler.Config as Config
import Compiler.Json.Decode as D
import Expect
import Test exposing (Test, describe, test)


{-| The native-settings and newly decoded settings tests.
-}
suite : Test
suite =
    describe "Compiler.Config native settings"
        [ test "no native object gives the default" <|
            \_ ->
                decode "{}" |> Result.map .native |> Expect.equal (Ok Config.defaultNative)
        , test "a full native object sets all three" <|
            \_ ->
                decode """{ "native": { "optLevel": 1, "splitCodegen": 4, "parallelOpt": "dev" } }"""
                    |> Result.map .native
                    |> Expect.equal (Ok { native | optLevel = 1, splitCodegen = 4, parallelOpt = Config.ParallelDev })
        , test "every semantic native setting decodes without changing MLIR identity" <|
            \_ ->
                decode """{ "native": { "cacheEnabled": false, "cacheMaxBytes": 4096, "cacheDirectory": "cache", "splitMinFunctions": 7, "splitKeepLeafCapCopies": false, "splitImportLeafMaxOps": 8, "splitSoloInlineThreshold": 9, "splitLpt": true, "darwinUseClang": true } }"""
                    |> Result.map (\cfg -> ( cfg.native, Config.hash cfg ))
                    |> Expect.equal (Ok ( { native | cacheEnabled = False, cacheMaxBytes = 4096, cacheDirectory = "cache", splitMinFunctions = 7, splitKeepLeafCapCopies = False, splitImportLeafMaxOps = 8, splitSoloInlineThreshold = 9, splitLpt = True, darwinUseClang = True }, Config.hash default ))
        , test "native cache directories decode host path escapes exactly once" <|
            \_ ->
                decode """{ "native": { "cacheDirectory": "C:\\\\cache\\\\quoted\\"path" } }"""
                    |> Result.map (.native >> .cacheDirectory)
                    |> Expect.equal (Ok "C:\\cache\\quoted\"path")
        , test "clamp preserves auto and bounds object cache bytes at zero" <|
            \_ ->
                Config.clamp { default | native = { native | cacheMaxBytes = -1 } }
                    |> Tuple.mapBoth (\cfg -> ( cfg.native.optLevel, cfg.native.cacheMaxBytes )) List.length
                    |> Expect.equal ( ( -1, 0 ), 1 )
        , test "an unknown parallelOpt keeps the default" <|
            \_ ->
                decode """{ "native": { "parallelOpt": "fast" } }"""
                    |> Result.map (.native >> .parallelOpt)
                    |> Expect.equal (Ok Config.defaultNative.parallelOpt)
        , test "clamp brings optLevel and splitCodegen into range, with a warning each" <|
            \_ ->
                -- The file's numbers cannot be negative (Compiler.Json.Decode), so the record is built here.
                Config.clamp { default | native = { native | optLevel = 7, splitCodegen = -2, parallelOpt = Config.ParallelCgu } }
                    |> Tuple.mapBoth (.native >> (\nc -> ( nc.optLevel, nc.splitCodegen ))) List.length
                    |> Expect.equal ( ( 3, 0 ), 2 )
        , test "a file can explicitly restore automatic optimization" <|
            \_ ->
                decode """{ "native": { "optLevel": "auto" } }"""
                    |> Result.map (.native >> .optLevel)
                    |> Expect.equal (Ok -1)
        , test "an invalid automatic optimization spelling is rejected" <|
            \_ ->
                decode """{ "native": { "optLevel": "automatic" } }"""
                    |> Result.map (\_ -> ())
                    |> Result.toMaybe
                    |> Expect.equal Nothing
        , test "all negative native tuning counts are clamped independently" <|
            \_ ->
                Config.clamp { default | native = { native | splitMinFunctions = -1, splitImportLeafMaxOps = -2, splitSoloInlineThreshold = -3 } }
                    |> Tuple.mapBoth (\cfg -> [ cfg.native.splitMinFunctions, cfg.native.splitImportLeafMaxOps, cfg.native.splitSoloInlineThreshold ]) List.length
                    |> Expect.equal ( [ 0, 0, 0 ], 3 )
        , test "a file's optLevel above 3 is clamped" <|
            \_ ->
                decode """{ "native": { "optLevel": 7 } }"""
                    |> Result.map (Config.clamp >> Tuple.first >> .native >> .optLevel)
                    |> Expect.equal (Ok 3)
        , test "clamp leaves the default without a warning" <|
            \_ ->
                Config.clamp Config.default |> Tuple.second |> Expect.equal []
        , test "the native settings are not in the cache key" <|
            \_ ->
                Config.hash { default | native = { native | optLevel = 0, splitCodegen = 7, parallelOpt = Config.ParallelNone, cacheEnabled = False, cacheMaxBytes = 0, cacheDirectory = "cache", splitMinFunctions = 7, splitKeepLeafCapCopies = False, splitImportLeafMaxOps = 8, splitSoloInlineThreshold = 9, splitLpt = True, darwinUseClang = True } }
                    |> Expect.equal (Config.hash default)
        , test "the five settings the decoder used to ignore decode from the file" <|
            \_ ->
                decode """{ "list": { "report": true }, "cse": { "report": true }, "mono": { "diffDump": true, "validate": true, "stagingReport": true } }"""
                    |> Result.map (\c -> [ c.list.report, c.cse.report, c.mono.diffDump, c.mono.validate, c.mono.stagingReport ])
                    |> Expect.equal (Ok [ True, True, True, True, True ])
        ]


{-| `Config.default`, under a name record updates can use.
-}
default : Config.EcoConfig
default =
    Config.default


{-| Decodes the JSON text `src` with `Config.decoder`.
-}
decode : String -> Result String Config.EcoConfig
decode src =
    let
        decoder : D.Decoder () Config.EcoConfig
        decoder =
            Config.decoder
    in
    D.fromByteString decoder src
        |> Result.mapError (\_ -> "did not decode: " ++ src)


{-| Defaults under a name usable in record updates.
-}
native : Config.NativeConfig
native =
    Config.defaultNative
