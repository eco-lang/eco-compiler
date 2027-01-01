module Compiler.ConfigCompilerSwitchesTest exposing (suite)

{-| Checks three compiler switches of `Compiler.Config`: `stringTemplates`, which
follows `spanIntrinsics` unless the file sets it, `valueEqTypes`, and
`cafMemo.hoist.constData`.
`Config.hash` is the cache key, so a switch missing from it would let a build
reuse artifacts compiled under the other setting, and a needless token would
rebuild them.

The fixtures are short JSON documents written inline.

What the tests establish:

  - `Config.default` has `stringTemplates = Nothing`, `stringTemplatesOn` is
    `True` for it because `spanIntrinsics` is on, and `valueEqTypes` is off. Its
    hash has no `stmpl` or `veqty` token, and an empty file decodes to it.
  - `stringTemplates` follows `spanIntrinsics` when the file does not set it,
    and has a hash token only when its effective value differs from
    `spanIntrinsics`: `stmpl=1` when on with spans off, `stmpl=0` when off with
    spans on.
  - `valueEqTypes` is read from the file. On, it has the token `veqty=1`; set
    off, it leaves the default's hash.
  - `cafMemo.hoist.constData` has a token of its own, `cafhC=0`, when it is off while
    `cafMemo.hoist.enabled` is on. The hashes of both modes' defaults do not have it, and
    neither has that of `enabled` on alone.
  - The JVM profile turns `stringTemplates` on, with `spanIntrinsics` off, and
    `valueEqTypes` on, and its hash has both tokens.

-}

import Compiler.Config as Config
import Compiler.Json.Decode as D
import Expect
import Test exposing (Test, describe, test)


{-| Returns the configuration that `text` decodes to, or the default when it does
not decode. A test that expects the default therefore does not show that the text
decoded.
-}
decode : String -> Config.EcoConfig
decode text =
    D.fromByteString Config.decoder text
        |> Result.withDefault Config.default


{-| Tells whether `token` is one of the `|`-separated tokens of `cfg`'s hash.
-}
hasToken : String -> Config.EcoConfig -> Bool
hasToken token cfg =
    List.member token (String.split "|" (Config.hash cfg))


{-| Tells whether any hash token of `cfg` starts with `prefix`.
-}
hasTokenPrefix : String -> Config.EcoConfig -> Bool
hasTokenPrefix prefix cfg =
    List.any (String.startsWith prefix) (String.split "|" (Config.hash cfg))


{-| The switch tests.
-}
suite : Test
suite =
    describe "Compiler.Config phase-5 switches"
        [ describe "the default is unchanged"
            [ test "stringTemplates is unset and on through spanIntrinsics" <|
                \_ ->
                    ( Config.default.stringTemplates, Config.stringTemplatesOn Config.default, Config.default.spanIntrinsics )
                        |> Expect.equal ( Nothing, True, True )
            , test "valueEqTypes is off" <|
                \_ -> Config.default.valueEqTypes |> Expect.equal False
            , test "the default hash has no stmpl or veqty token" <|
                \_ ->
                    ( hasTokenPrefix "stmpl=" Config.default, hasTokenPrefix "veqty=" Config.default )
                        |> Expect.equal ( False, False )
            , test "an empty file decodes to the default" <|
                \_ -> decode "{}" |> Expect.equal Config.default
            ]
        , describe "names.bodiesOnDemand"
            [ test "unset in both modes, and read from the file, with no effect on the hash" <|
                \_ ->
                    let
                        read : String -> ( Maybe Bool, Bool )
                        read text =
                            let
                                cfg =
                                    decode text
                            in
                            ( cfg.names.bodiesOnDemand, Config.hash cfg == Config.hash Config.default )
                    in
                    ( ( Config.default.names.bodiesOnDemand, Config.devDefaults.names.bodiesOnDemand )
                    , List.map read [ """{ "names": {} }""", """{ "names": { "bodiesOnDemand": true } }""", """{ "names": { "bodiesOnDemand": false } }""" ]
                    )
                        |> Expect.equal ( ( Nothing, Nothing ), [ ( Nothing, True ), ( Just True, True ), ( Just False, True ) ] )
            ]
        , describe "stringTemplates"
            [ test "set on with spans on: on, and the default's hash" <|
                \_ ->
                    let
                        cfg =
                            decode """{ "stringTemplates": true }"""
                    in
                    ( Config.stringTemplatesOn cfg, Config.hash cfg == Config.hash Config.default )
                        |> Expect.equal ( True, True )
            , test "unset with spans off: off, no stmpl token" <|
                \_ ->
                    let
                        cfg =
                            decode """{ "spanIntrinsics": false }"""
                    in
                    ( Config.stringTemplatesOn cfg, hasToken "span=0" cfg, hasTokenPrefix "stmpl=" cfg )
                        |> Expect.equal ( False, True, False )
            , test "set on with spans off: on, token stmpl=1" <|
                \_ ->
                    let
                        cfg =
                            decode """{ "spanIntrinsics": false, "stringTemplates": true }"""
                    in
                    ( Config.stringTemplatesOn cfg, hasToken "stmpl=1" cfg, hasToken "span=0" cfg )
                        |> Expect.equal ( True, True, True )
            , test "set on with spans off has a hash of its own" <|
                \_ ->
                    Config.hash (decode """{ "spanIntrinsics": false, "stringTemplates": true }""")
                        |> Expect.notEqual (Config.hash (decode """{ "spanIntrinsics": false }"""))
            , test "set off with spans on: off, token stmpl=0" <|
                \_ ->
                    let
                        cfg =
                            decode """{ "stringTemplates": false }"""
                    in
                    ( Config.stringTemplatesOn cfg, hasToken "stmpl=0" cfg )
                        |> Expect.equal ( False, True )
            , test "set off with spans off: the hash of spans off alone" <|
                \_ ->
                    Config.hash (decode """{ "spanIntrinsics": false, "stringTemplates": false }""")
                        |> Expect.equal (Config.hash (decode """{ "spanIntrinsics": false }"""))
            ]
        , describe "valueEqTypes"
            [ test "on: token veqty=1" <|
                \_ ->
                    let
                        cfg =
                            decode """{ "valueEqTypes": true }"""
                    in
                    ( cfg.valueEqTypes, hasToken "veqty=1" cfg )
                        |> Expect.equal ( True, True )
            , test "set off: the default's hash" <|
                \_ ->
                    Config.hash (decode """{ "valueEqTypes": false }""")
                        |> Expect.equal (Config.hash Config.default)
            ]
        , describe "cafMemo.hoist.constData"
            [ test "off while enabled is on: token cafhC=0" <|
                \_ ->
                    let
                        cfg =
                            decode """{ "cafMemo": { "hoist": { "enabled": true, "constData": false } } }"""
                    in
                    ( cfg.cafMemo.hoist.constData, hasToken "cafh=1" cfg, hasToken "cafhC=0" cfg )
                        |> Expect.equal ( False, True, True )
            , test "no token in the defaults, nor with enabled on alone" <|
                \_ ->
                    [ Config.default, Config.devDefaults, decode """{ "cafMemo": { "hoist": { "enabled": true } } }""" ]
                        |> List.map (hasTokenPrefix "cafhC=")
                        |> Expect.equal [ False, False, False ]
            ]
        , describe "the JVM profile"
            [ test "turns stringTemplates on, with spans off" <|
                \_ ->
                    ( Config.stringTemplatesOn (Config.forJvm Config.default), (Config.forJvm Config.default).spanIntrinsics )
                        |> Expect.equal ( True, False )
            , test "its hash has stmpl=1" <|
                \_ -> hasToken "stmpl=1" (Config.forJvm Config.default) |> Expect.equal True
            , test "turns valueEqTypes on, token veqty=1" <|
                \_ ->
                    ( (Config.forJvm Config.default).valueEqTypes, hasToken "veqty=1" (Config.forJvm Config.default) )
                        |> Expect.equal ( True, True )
            ]
        ]
