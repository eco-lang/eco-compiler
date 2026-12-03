module Builder.Deps.DetailsCodecTest exposing (suite)

{-| Unit tests for `Builder.Deps.Details` serialization, sectioned
`typed-artifacts.dat` decoding, and content hashing used for touch-only
invalidation.
-}

import Builder.Deps.Details as Details
import Builder.Elm.Outline as Outline
import Builder.File as File
import Bytes
import Bytes.Decode as BD
import Bytes.Encode as BE
import Compiler.Elm.Package as Pkg
import Compiler.Elm.Version as V
import Compiler.IR.Canonical.Interface as I
import Compiler.IR.Optimized as Opt
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Data.Map as EveryDict
import Data.NonEmptyList as NE
import Data.Set as EverySet
import Dict
import Expect
import Test exposing (Test, describe, test)
import Time


sampleLocal : Details.Local
sampleLocal =
    Details.Local
        { path = "src/Main.elm"
        , time = File.Time (Time.millisToPosix 1700000000123)
        , contentHash = Details.contentHash "module Main exposing (main)\nmain = 1\n"
        , deps = [ "Basics", "Types" ]
        , hasMain = True
        , lastChange = 2
        , lastCompile = 5
        }


sampleTypedCache : Details.TypedArtifactCache
sampleTypedCache =
    let
        fp : Dict.Dict Pkg.Name V.Version
        fp =
            Dict.singleton Pkg.core V.one

        toComp : Dict.Dict Pkg.Name V.Version -> List ( ( String, String ), ( Int, Int, Int ) )
        toComp d =
            Dict.toList d |> List.map (Tuple.mapSecond V.toComparable)

        fps =
            EverySet.insert toComp fp EverySet.empty

        iface : I.Interface
        iface =
            I.Interface
                { home = Pkg.core
                , values = Dict.empty
                , unions = Dict.empty
                , aliases = Dict.empty
                , binops = Dict.empty
                }

        ifaces =
            Dict.singleton "Basics" (I.Public iface)
    in
    Details.TypedArtifactCache fps ifaces TOpt.emptyGlobalGraph TypeEnv.emptyGlobalTypeEnv


suite : Test
suite =
    describe "Builder.Deps.Details codecs and content hashing"
        [ describe "Local codec"
            [ test "round-trips Local including contentHash" <|
                \_ ->
                    let
                        encoded =
                            BE.encode (Details.localEncoder sampleLocal)
                    in
                    BD.decode Details.localDecoder encoded
                        |> Expect.equal (Just sampleLocal)
            ]
        , describe "Details v2 codec"
            [ test "round-trips Details without embedding extras and decodes as ArtifactsCached" <|
                \_ ->
                    let
                        sampleDetails : Details.Details
                        sampleDetails =
                            Details.Details
                                { time = File.Time (Time.millisToPosix 1700000000999)
                                , outlineHash = Details.outlineHashFromString "{\"type\":\"application\"}"
                                , outline = Details.ValidApp (NE.Nonempty (Outline.RelativeSrcDir "src") [])
                                , buildID = 7
                                , locals = Dict.singleton "Main" sampleLocal
                                , foreigns = Dict.singleton "Basics" (Details.Foreign Pkg.core [])
                                , extras = Details.ArtifactsFresh EveryDict.empty Opt.empty
                                , deps = Dict.singleton Pkg.core V.one
                                , hasTypedOpt = True
                                , configHash = "cfg-hash-1"
                                , localFingerprint = "eco/kernel=1:2"
                                }

                        expectedDecoded : Details.Details
                        expectedDecoded =
                            let
                                (Details.Details d) =
                                    sampleDetails
                            in
                            Details.Details { d | extras = Details.ArtifactsCached }

                        encoded =
                            BE.encode (Details.detailsEncoder sampleDetails)
                    in
                    BD.decode Details.detailsDecoder encoded
                        |> Expect.equal (Just expectedDecoded)
            , test "rejects v1 format byte cleanly" <|
                \_ ->
                    let
                        v1Bytes =
                            BE.encode
                                (BE.sequence
                                    [ BE.unsignedInt8 1
                                    , BE.unsignedInt32 Bytes.BE 0
                                    ]
                                )
                    in
                    BD.decode Details.detailsDecoder v1Bytes
                        |> Expect.equal Nothing
            , test "rejects unknown format byte cleanly" <|
                \_ ->
                    let
                        badBytes =
                            BE.encode (BE.unsignedInt8 99)
                    in
                    BD.decode Details.detailsDecoder badBytes
                        |> Expect.equal Nothing
            ]
        , describe "Sectioned typed-artifacts.dat codec"
            [ test "full decoder round-trips TypedArtifactCache" <|
                \_ ->
                    let
                        encoded =
                            BE.encode (Details.typedArtifactCacheEncoder sampleTypedCache)
                    in
                    BD.decode Details.typedArtifactCacheDecoder encoded
                        |> Expect.equal (Just sampleTypedCache)
            , test "meta decoder extracts fingerprints and interfaces without body" <|
                \_ ->
                    let
                        encoded =
                            BE.encode (Details.typedArtifactCacheEncoder sampleTypedCache)

                        (Details.TypedArtifactCache expectedFps expectedIfaces _ _) =
                            sampleTypedCache
                    in
                    BD.decode Details.typedArtifactCacheMetaDecoder encoded
                        |> Expect.equal (Just (Details.TypedArtifactMeta expectedFps expectedIfaces))
            , test "body decoder skips metadata section and decodes typedGraph and typeEnv" <|
                \_ ->
                    let
                        encoded =
                            BE.encode (Details.typedArtifactCacheEncoder sampleTypedCache)

                        (Details.TypedArtifactCache _ _ expectedGraph expectedEnv) =
                            sampleTypedCache
                    in
                    BD.decode Details.typedArtifactCacheBodyDecoder encoded
                        |> Expect.equal (Just { typedGraph = expectedGraph, typeEnv = expectedEnv })
            , test "meta and body decoders reject v1 (unheadered) bytes" <|
                \_ ->
                    let
                        oldHeader =
                            BE.encode
                                (BE.sequence
                                    [ BE.unsignedInt32 Bytes.BE 0x3FF00000
                                    , BE.unsignedInt32 Bytes.BE 0
                                    ]
                                )
                    in
                    ( BD.decode Details.typedArtifactCacheMetaDecoder oldHeader
                    , BD.decode Details.typedArtifactCacheBodyDecoder oldHeader
                    )
                        |> Expect.equal ( Nothing, Nothing )
            ]
        , describe "Content hashing"
            [ test "contentHash is deterministic and sensitive to single-char, swap, and length edits" <|
                \_ ->
                    let
                        base =
                            "module Types exposing (Model)\ntype alias Model = { count : Int }\n"

                        oneChar =
                            "module Types exposing (Model)\ntype alias Model = { count : Str }\n"

                        swapped =
                            "module Types exposing (Model)\ntype alias Model = { cuont : Int }\n"

                        longer =
                            base ++ "\n"
                    in
                    Expect.all
                        [ \_ -> Details.contentHash base |> Expect.equal (Details.contentHash base)
                        , \_ -> Details.contentHash oneChar |> Expect.notEqual (Details.contentHash base)
                        , \_ -> Details.contentHash swapped |> Expect.notEqual (Details.contentHash base)
                        , \_ -> Details.contentHash longer |> Expect.notEqual (Details.contentHash base)
                        ]
                        ()
            , test "outlineHashFromString uses SHA-1 and detects any edit or key reorder" <|
                \_ ->
                    let
                        a =
                            "{\"type\":\"application\",\"elm-version\":\"0.19.1\"}"

                        b =
                            "{\"elm-version\":\"0.19.1\",\"type\":\"application\"}"
                    in
                    Expect.all
                        [ \_ -> Details.outlineHashFromString "abc" |> Expect.equal "a9993e364706816aba3e25717850c26c9cd0d89d"
                        , \_ -> Details.outlineHashFromString a |> Expect.notEqual (Details.outlineHashFromString b)
                        ]
                        ()
            ]
        ]
