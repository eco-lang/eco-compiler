module Builder.BuildTest exposing (suite)

{-| A module that a build compiles is encoded once, where its `.ecot` file is written, and
the bytes go on with it (`Builder.Build.TypedModule`, BUILD\_007). A later step that took
other bytes for the module than those of the file would hash, note or load another module
than the one that the next build reads from the file.

What the tests establish:

  - "made": for a module without bytes, `encodedTyped` gives the bytes of its `.ecot` file.
  - "passed on": for a module with bytes it gives those very bytes, and encodes nothing.
  - "as written": the bytes that go on have the hash of what the file writer makes of them,
    which is the hash that the module's entry records.

-}

import Builder.Build as Build
import Bytes exposing (Bytes)
import Bytes.Encode as BE
import Compiler.AST.SourceBuilder exposing (makeModule, unitExpr)
import Compiler.IR.Source as Src
import Compiler.IR.Typed.ModuleArtifact as TMod
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Compiler.Parse.Module as M
import Eco.Hash
import Expect
import Test exposing (Test, describe, test)
import TestLogic.TestPipeline as Pipeline


{-| The tests listed in the module docstring.
-}
suite : Test
suite =
    describe "Builder.Build: the bytes of a compiled module"
        [ test "made" <|
            \_ ->
                Result.map (\artifact -> hashOf (Build.encodedTyped { typedGraph = artifact.typedGraph, typeEnv = artifact.typeEnv, encoded = Nothing })) compiled
                    |> Expect.equal (Result.map (\artifact -> hashOf (BE.encode (TMod.typedModuleArtifactEncoder artifact))) compiled)
        , test "passed on" <|
            \_ ->
                Result.map (\artifact -> hashOf (Build.encodedTyped { typedGraph = artifact.typedGraph, typeEnv = artifact.typeEnv, encoded = Just other })) compiled
                    |> Expect.equal (Ok (hashOf other))
        , test "as written" <|
            \_ ->
                Result.map
                    (\artifact ->
                        let
                            bytes : Bytes
                            bytes =
                                BE.encode (TMod.typedModuleArtifactEncoder artifact)
                        in
                        ( Bytes.width bytes > 100, hashOf (BE.encode (BE.bytes bytes)) == hashOf bytes, hashOf bytes == hashOf other )
                    )
                    compiled
                    |> Expect.equal (Ok ( True, True, False ))
        ]


{-| The hash that a build takes of bytes. Hashes are compared, since `==` on `Bytes` does
not compare them on every host.
-}
hashOf : Bytes -> String
hashOf =
    Eco.Hash.bytes128


{-| Bytes that are no module's.
-}
other : Bytes
other =
    BE.encode (BE.string "not the bytes of the module")


{-| The typed artifact of a small program.
-}
compiled : Result String TMod.TypedModuleArtifact
compiled =
    case M.fromByteString M.Application source of
        Ok (Src.Module m) ->
            let
                (Src.Module template) =
                    makeModule "unused" unitExpr
            in
            Pipeline.runToTypedOpt (Src.Module { m | imports = template.imports })
                |> Result.map (\{ localGraph, canonical } -> { typedGraph = localGraph, typeEnv = TypeEnv.fromCanonical [] canonical })

        Err _ ->
            Err "the text does not parse"


{-| The program whose typed artifact the tests encode.
-}
source : String
source =
    """
module Test exposing (..)


type Cup
    = Empty
    | Full Int


fill cup =
    case cup of
        Empty ->
            Full 1

        Full n ->
            Full (n + 1)


pair p =
    ( .x p, { p | y = 2 } )


testValue : Int
testValue =
    case fill Empty of
        Full n ->
            n

        Empty ->
            0
"""
