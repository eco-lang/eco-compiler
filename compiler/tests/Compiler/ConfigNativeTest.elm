module Compiler.ConfigNativeTest exposing (suite)

{-| Checks the `native` settings of `eco-config.json`
(`Compiler.Config.NativeConfig`) and five report and validation settings.
Without these tests a file could set them and have them dropped, an
out-of-range level could reach the backend, or a native setting could enter the
cache key and rebuild every module when only the lowering changed.

The fixtures are short JSON documents written inline, decoded with
`Config.decoder`, and records where a document cannot give the value.

What the tests establish:

  - No `native` object gives `Config.defaultNative`; a full one sets all three
    settings; an unknown `parallelOpt` word keeps the default.
  - `Config.clamp` brings `optLevel` 7 to 3 and `splitCodegen` -2 to 0 with a
    warning each, and leaves the default without one; a file's `optLevel` 7 is
    clamped to 3.
  - `Config.hash` is the same for the default and for a configuration that
    changes all three native settings.
  - `list.report`, `cse.report`, `mono.diffDump`, `mono.validate` and
    `mono.stagingReport` decode from the file.

-}

import Compiler.Config as Config
import Compiler.Json.Decode as D
import Expect
import Test exposing (Test, describe, test)


{-| The tests of the native settings and of the five report and validation
settings.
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
                    |> Expect.equal (Ok { optLevel = 1, splitCodegen = 4, parallelOpt = Config.ParallelDev })
        , test "an unknown parallelOpt keeps the default" <|
            \_ ->
                decode """{ "native": { "parallelOpt": "fast" } }"""
                    |> Result.map (.native >> .parallelOpt)
                    |> Expect.equal (Ok Config.defaultNative.parallelOpt)
        , test "clamp brings optLevel and splitCodegen into range, with a warning each" <|
            \_ ->
                -- The file's numbers cannot be negative (Compiler.Json.Decode), so the record is built here.
                Config.clamp { default | native = { optLevel = 7, splitCodegen = -2, parallelOpt = Config.ParallelCgu } }
                    |> Tuple.mapBoth (.native >> (\nc -> ( nc.optLevel, nc.splitCodegen ))) List.length
                    |> Expect.equal ( ( 3, 0 ), 2 )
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
                Config.hash { default | native = { optLevel = 0, splitCodegen = 7, parallelOpt = Config.ParallelNone } }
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


{-| Returns what `Config.decoder` reads from the JSON text `src`, or an error
message quoting `src`.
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
