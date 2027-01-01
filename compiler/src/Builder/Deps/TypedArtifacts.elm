module Builder.Deps.TypedArtifacts exposing
    ( Artifacts, Fingerprints, noFingerprints, encoder, decoder
    , programDecoder, programHash
    , ofOtherVersion
    , Fingerprint, toComparableFingerprint, fingerprintEncoder, fingerprintDecoder
    )

{-| The file `typed-artifacts.dat`, which holds what a package was compiled to for the typed path.

It has two parts. The _head_ says for which versions of the package's dependencies the file may be used, and has the interfaces of its modules, which
the modules that import them are compiled against. The _program_ is the package's typed graph and type environment, which is all that a program is
generated from.

    byte 0      the version, `TOpt.typedGraphFormatVersion`
    bytes 1-4   how many bytes the head has
    the head
    the program

A package that is compiled again for other versions gets a longer head, and its program is mostly the one it was. So what is stored
of a package's modules and of a finished output is kept under the hash of the programs alone (`programHash`). The interfaces are not in that hash. They reach
an output only through the project's own modules, which were compiled against them and have hashes of their own.

An older compiler's file has no version in front. It begins with a number of four bytes that is far below 2^24, so its first byte is 0.


# The file

@docs Artifacts, Fingerprints, noFingerprints, encoder, decoder


# The program alone

@docs programDecoder, programHash


# Files of other compilers

@docs ofOtherVersion


# Versions of dependencies

@docs Fingerprint, toComparableFingerprint, fingerprintEncoder, fingerprintDecoder

-}

import Bytes exposing (Bytes)
import Bytes.Decode
import Bytes.Encode
import Compiler.Core.Name exposing (Name)
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.Elm.Version as V
import Compiler.IR.Canonical.Interface as I
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Data.Set as EverySet exposing (EverySet)
import Dict exposing (Dict)
import Eco.Hash
import Utils.Bytes.Decode as BD
import Utils.Bytes.Encode as BE


{-| The contents of the file: the fingerprints that it may be used for, the interfaces of the package's modules, and its typed graph and type environment.
There can be several fingerprints because building the package again adds the new one to those already listed, while the rest is that of the last build.
-}
type alias Artifacts =
    { fingerprints : Fingerprints
    , interfaces : Dict ModuleName.Raw I.DependencyInterface
    , graph : TOpt.GlobalGraph Name
    , typeEnv : TypeEnv.GlobalTypeEnv
    }


{-| A set of fingerprints.
-}
type alias Fingerprints =
    EverySet (List ( ( String, String ), ( Int, Int, Int ) )) Fingerprint


{-| The exact version of each of a package's direct dependencies, as one build of
the package was compiled against them. Cached artifacts are reused only for a
fingerprint they record.
-}
type alias Fingerprint =
    Dict Pkg.Name V.Version


{-| The empty set of fingerprints.
-}
noFingerprints : Fingerprints
noFingerprints =
    EverySet.empty


{-| Encodes the file.
-}
encoder : Artifacts -> Bytes.Encode.Encoder
encoder artifacts =
    let
        head : Bytes
        head =
            Bytes.Encode.encode
                (Bytes.Encode.sequence
                    [ BE.everySet fingerprintEncoder artifacts.fingerprints
                    , BE.stdDict ModuleName.rawEncoder I.dependencyInterfaceEncoder artifacts.interfaces
                    ]
                )
    in
    Bytes.Encode.sequence
        [ Bytes.Encode.unsignedInt8 TOpt.typedGraphFormatVersion
        , Bytes.Encode.unsignedInt32 Bytes.BE (Bytes.width head)
        , Bytes.Encode.bytes head
        , TOpt.globalGraphEncoder artifacts.graph
        , TypeEnv.globalTypeEnvEncoder artifacts.typeEnv
        ]


{-| A decoder for the file.
-}
decoder : Bytes.Decode.Decoder Artifacts
decoder =
    headWidth
        |> Bytes.Decode.andThen
            (\_ ->
                Bytes.Decode.map4 Artifacts
                    (BD.everySet toComparableFingerprint fingerprintDecoder)
                    (BD.stdDict ModuleName.rawDecoder I.dependencyInterfaceDecoder)
                    TOpt.globalGraphDecoder
                    TypeEnv.globalTypeEnvDecoder
            )


{-| A decoder for the program of a file, given one for its graph and type environment. The head is not decoded.
-}
programDecoder : Bytes.Decode.Decoder a -> Bytes.Decode.Decoder a
programDecoder program =
    headWidth
        |> Bytes.Decode.andThen Bytes.Decode.bytes
        |> Bytes.Decode.andThen (\_ -> program)


{-| Returns the hash of the program in the bytes of a file, or `Nothing` when they are not those of a file of this version. Nothing is decoded, so a file
that has a hash can still be damaged.
-}
programHash : Bytes -> Maybe String
programHash bytes =
    Bytes.Decode.decode
        (headWidth
            |> Bytes.Decode.andThen
                (\width ->
                    Bytes.Decode.map2 (\_ program -> Eco.Hash.bytes128 program)
                        (Bytes.Decode.bytes width)
                        (Bytes.Decode.bytes (Bytes.width bytes - headStart - width))
                )
        )
        bytes


{-| Where the head begins.
-}
headStart : Int
headStart =
    5


{-| A decoder for what stands before the head, which gives the head's width. It fails for a file of another version.
-}
headWidth : Bytes.Decode.Decoder Int
headWidth =
    Bytes.Decode.unsignedInt8
        |> Bytes.Decode.andThen
            (\version ->
                if version == TOpt.typedGraphFormatVersion then
                    Bytes.Decode.unsignedInt32 Bytes.BE

                else
                    Bytes.Decode.fail
            )


{-| A decoder that tells whether another version of the compiler wrote a file.
-}
ofOtherVersion : Bytes.Decode.Decoder Bool
ofOtherVersion =
    Bytes.Decode.map (\version -> version /= TOpt.typedGraphFormatVersion) Bytes.Decode.unsignedInt8


{-| Returns a comparable form of a fingerprint, for keeping fingerprints in a
set.
-}
toComparableFingerprint : Fingerprint -> List ( ( String, String ), ( Int, Int, Int ) )
toComparableFingerprint fingerprint =
    Dict.toList fingerprint
        |> List.map (Tuple.mapSecond V.toComparable)


{-| Encodes a fingerprint.
-}
fingerprintEncoder : Fingerprint -> Bytes.Encode.Encoder
fingerprintEncoder =
    BE.stdDict Pkg.nameEncoder V.versionEncoder


{-| A decoder for a fingerprint.
-}
fingerprintDecoder : Bytes.Decode.Decoder Fingerprint
fingerprintDecoder =
    BD.stdDict Pkg.nameDecoder V.versionDecoder
