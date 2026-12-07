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
                    |> Expect.equal (Ok { optLevel = Just 1, splitCodegen = 4, parallelOpt = Config.ParallelDev })
        , test "an unknown parallelOpt keeps the default" <|
            \_ ->
                decode """{ "native": { "parallelOpt": "fast" } }"""
                    |> Result.map (.native >> .parallelOpt)
                    |> Expect.equal (Ok Config.defaultNative.parallelOpt)
        , test "clamp brings optLevel and splitCodegen into range, with a warning each" <|
            \_ ->
                -- The file's numbers cannot be negative (Compiler.Json.Decode), so the record is built here.
                Config.clamp { default | native = { optLevel = Just 7, splitCodegen = -2, parallelOpt = Config.ParallelCgu } }
                    |> Tuple.mapBoth (.native >> (\nc -> ( nc.optLevel, nc.splitCodegen ))) List.length
                    |> Expect.equal ( ( Just 3, 0 ), 2 )
        , test "a file's optLevel above 3 is clamped" <|
            \_ ->
                decode """{ "native": { "optLevel": 7 } }"""
                    |> Result.map (Config.clamp >> Tuple.first >> .native >> .optLevel)
                    |> Expect.equal (Ok (Just 3))
        , test "resolveOptLevel picks 0 in dev, 2 with --optimize, and respects explicit overrides" <|
            \_ ->
                [ Config.resolveOptLevel False Nothing
                , Config.resolveOptLevel True Nothing
                , Config.resolveOptLevel False (Just 2)
                , Config.resolveOptLevel True (Just 0)
                ]
                    |> Expect.equal [ 0, 2, 2, 0 ]
        , test "clamp leaves the default without a warning" <|
            \_ ->
                Config.clamp Config.default |> Tuple.second |> Expect.equal []
        , test "the native settings are not in the cache key" <|
            \_ ->
                Config.hash { default | native = { optLevel = Just 0, splitCodegen = 7, parallelOpt = Config.ParallelNone } }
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
