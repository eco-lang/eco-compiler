module Builder.Deps.TypedArtifactsTest exposing (suite)

{-| Tests of a package's file of typed artefacts (`Builder.Deps.TypedArtifacts`): what its hash depends on, and that a file of another version is known.

@docs suite

-}

import Builder.Deps.TypedArtifacts as TypedArtifacts exposing (Artifacts, Fingerprint)
import Bytes exposing (Bytes)
import Bytes.Decode as BD
import Bytes.Encode as BE
import Compiler.AST.SourceBuilder as SB
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.Elm.Version as V
import Compiler.IR.Canonical.Interface as I
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Data.Map
import Data.Set as EverySet
import Dict
import Expect exposing (Expectation)
import Test exposing (Test, describe, test)
import TestLogic.TestPipeline as Pipeline
import Utils.Bytes.Encode as UBE


{-| The tests.
-}
suite : Test
suite =
    describe "Builder.Deps.TypedArtifacts"
        [ test "a file is read back" <|
            \_ ->
                withArtifacts
                    (\artifacts ->
                        let
                            bytes : Bytes
                            bytes =
                                fileOf artifacts
                        in
                        Expect.equal ( Just (bytesOf bytes), Just (Just True) )
                            ( BD.decode TypedArtifacts.decoder bytes |> Maybe.map (fileOf >> bytesOf)
                            , BD.decode TypedArtifacts.decoder bytes
                                |> Maybe.map
                                    (\whole ->
                                        BD.decode (TypedArtifacts.programDecoder (BD.map2 Tuple.pair TOpt.globalGraphDecoder TypeEnv.globalTypeEnvDecoder)) bytes
                                            |> Maybe.map (\program -> program == ( whole.graph, whole.typeEnv ))
                                    )
                            )
                    )
        , test "a longer list of versions leaves the hash as it is" <|
            \_ ->
                withArtifacts
                    (\artifacts ->
                        sameHash artifacts { artifacts | fingerprints = EverySet.insert TypedArtifacts.toComparableFingerprint (jsonOf ( 1, 1, 3 )) artifacts.fingerprints }
                    )
        , test "other interfaces leave the hash as it is" <|
            \_ -> withArtifacts (\artifacts -> sameHash artifacts { artifacts | interfaces = Dict.map (\_ -> hidden) artifacts.interfaces })
        , test "another graph has another hash" <|
            \_ ->
                withArtifacts
                    (\artifacts ->
                        let
                            (TOpt.GlobalGraph nodes fields annotations roots) =
                                artifacts.graph
                        in
                        otherHash artifacts { artifacts | graph = TOpt.GlobalGraph (Data.Map.filter (\(TOpt.Global _ name) _ -> name /= "testValue") nodes) fields annotations roots }
                    )
        , test "another type environment has another hash" <|
            \_ -> withArtifacts (\artifacts -> otherHash artifacts { artifacts | typeEnv = TypeEnv.emptyGlobalTypeEnv })
        , test "a file of the layout before is one of another version" <|
            \_ ->
                withArtifacts
                    (\artifacts ->
                        let
                            before : Bytes
                            before =
                                BE.encode
                                    (BE.sequence
                                        [ UBE.everySet TypedArtifacts.fingerprintEncoder artifacts.fingerprints
                                        , UBE.stdDict ModuleName.rawEncoder I.dependencyInterfaceEncoder artifacts.interfaces
                                        , TOpt.globalGraphEncoder artifacts.graph
                                        , TypeEnv.globalTypeEnvEncoder artifacts.typeEnv
                                        ]
                                    )
                        in
                        Expect.equal ( ( Just True, Just False ), ( Nothing, True ) )
                            ( ( BD.decode TypedArtifacts.ofOtherVersion before, BD.decode TypedArtifacts.ofOtherVersion (fileOf artifacts) )
                            , ( TypedArtifacts.programHash before, BD.decode TypedArtifacts.decoder before == Nothing )
                            )
                    )
        , test "a file that is too short for its head has no hash" <|
            \_ ->
                [ [], [ TOpt.typedGraphFormatVersion ], [ TOpt.typedGraphFormatVersion, 0, 0, 0, 1 ], [ TOpt.typedGraphFormatVersion, 0, 0, 1, 0, 7 ] ]
                    |> List.map (List.map BE.unsignedInt8 >> BE.sequence >> BE.encode >> TypedArtifacts.programHash)
                    |> Expect.equal [ Nothing, Nothing, Nothing, Nothing ]
        ]


{-| Runs a test on the artefacts of a small module, as those of a package that was compiled for one set of versions.
-}
withArtifacts : (Artifacts -> Expectation) -> Expectation
withArtifacts check =
    case Pipeline.runToMono (SB.makeModule "testValue" (SB.listExpr [ SB.intExpr 1, SB.intExpr 2 ])) of
        Err message ->
            Expect.fail message

        Ok { canonical, annotations, globalGraph, globalTypeEnv } ->
            let
                artifacts : Artifacts
                artifacts =
                    { fingerprints = EverySet.insert TypedArtifacts.toComparableFingerprint (jsonOf ( 1, 1, 4 )) TypedArtifacts.noFingerprints
                    , interfaces = Dict.singleton "Test" (I.public (I.fromModule Pkg.core canonical annotations))
                    , graph = globalGraph
                    , typeEnv = globalTypeEnv
                    }
            in
            if Data.Map.isEmpty globalTypeEnv then
                Expect.fail "the type environment is empty"

            else
                check artifacts


jsonOf : ( Int, Int, Int ) -> Fingerprint
jsonOf ( major, minor, patch ) =
    Dict.singleton Pkg.json (V.Version major minor patch)


{-| The same interface as one that a program cannot import.
-}
hidden : I.DependencyInterface -> I.DependencyInterface
hidden interface =
    case interface of
        I.Public whole ->
            I.private whole

        I.Private _ _ _ ->
            interface


sameHash : Artifacts -> Artifacts -> Expectation
sameHash a b =
    Expect.equal ( True, True, True )
        ( TypedArtifacts.programHash (fileOf a) /= Nothing
        , TypedArtifacts.programHash (fileOf a) == TypedArtifacts.programHash (fileOf b)
        , bytesOf (fileOf a) /= bytesOf (fileOf b)
        )


otherHash : Artifacts -> Artifacts -> Expectation
otherHash a b =
    Expect.equal ( True, False )
        ( TypedArtifacts.programHash (fileOf a) /= Nothing && TypedArtifacts.programHash (fileOf b) /= Nothing
        , TypedArtifacts.programHash (fileOf a) == TypedArtifacts.programHash (fileOf b)
        )


fileOf : Artifacts -> Bytes
fileOf artifacts =
    BE.encode (TypedArtifacts.encoder artifacts)


bytesOf : Bytes -> List Int
bytesOf bytes =
    BD.decode
        (BD.loop ( Bytes.width bytes, [] )
            (\( left, acc ) ->
                if left == 0 then
                    BD.succeed (BD.Done (List.reverse acc))

                else
                    BD.map (\byte -> BD.Loop ( left - 1, byte :: acc )) BD.unsignedInt8
            )
        )
        bytes
        |> Maybe.withDefault []
