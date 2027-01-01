module Compiler.IR.Typed.ModuleArtifact exposing
    ( TypedModuleArtifact, SharedModuleArtifact
    , typedModuleArtifactEncoder, typedModuleArtifactDecoder, sharedModuleArtifactDecoder
    , checkedModuleArtifactDecoder, stubDifferences
    )

{-| Monomorphization needs, for each module, both its typed optimized code and
the definitions of the custom types that code names, and this module bundles
the two into the one value that a module's `.ecot` file holds. An `.ecot` file
is the per-module typed artifact, written when the module is compiled and read
back when code is generated.

`Compiler.IR.Typed.ModuleFile` describes the file. The facts of the module that a build
needs without its bodies stand at its front (`Compiler.IR.Typed.Stub`), and can be read
without the rest. The decoders here read all of it.

Decoding is not a round trip. Some parts of the graph and the type environment
are not written and come back as empty or placeholder values; the docstrings of
`Compiler.IR.Typed.Optimized` and `Compiler.IR.Typed.TypeEnv` list them. Code that
reads one of those parts from a decoded artifact needs it to be written first.

For id assignment an artifact is read with `sharedModuleArtifactDecoder`, which
marks its types as shared where they may be (`Compiler.IR.Typed.SharedType`). An
artifact of a module compiled in the same build is written and read back in memory,
so that every typed graph that reaches id assignment has been decoded.


# Types

@docs TypedModuleArtifact, SharedModuleArtifact


# Serialization

@docs typedModuleArtifactEncoder, typedModuleArtifactDecoder, sharedModuleArtifactDecoder


# The check of the stubs (`test.stubCheck`)

@docs checkedModuleArtifactDecoder, stubDifferences

-}

import Bytes exposing (Bytes)
import Bytes.Decode
import Bytes.Encode
import Compiler.Core.Name exposing (Name)
import Compiler.IR.Typed.ModuleFile as ModuleFile
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.IR.Typed.SharedType as SharedType
import Compiler.IR.Typed.Stub as Stub
import Compiler.IR.Typed.TypeEnv as TypeEnv



-- TYPES


{-| One module's typed artifact: its typed local graph and its type environment.
-}
type alias TypedModuleArtifact =
    { typedGraph : TOpt.LocalGraph Name
    , typeEnv : TypeEnv.ModuleTypeEnv
    }


{-| One module's typed artifact as it is read back: the graph has its repeated types
marked as shared.
-}
type alias SharedModuleArtifact =
    { typedGraph : TOpt.LocalGraph SharedType.Var
    , typeEnv : TypeEnv.ModuleTypeEnv
    }



-- SERIALIZATION


{-| Produces an encoder writing `artifact` as `Compiler.IR.Typed.ModuleFile` describes.
-}
typedModuleArtifactEncoder : TypedModuleArtifact -> Bytes.Encode.Encoder
typedModuleArtifactEncoder artifact =
    Bytes.Encode.bytes (ModuleFile.encode artifact)


{-| A decoder for an artifact as `typedModuleArtifactEncoder` writes it. It
fails when the format-version byte is not the current one.
-}
typedModuleArtifactDecoder : Bytes.Decode.Decoder TypedModuleArtifact
typedModuleArtifactDecoder =
    wholeDecoder ModuleFile.named


{-| `typedModuleArtifactDecoder` with the graph's repeated types marked as shared.
-}
sharedModuleArtifactDecoder : Bytes.Decode.Decoder SharedModuleArtifact
sharedModuleArtifactDecoder =
    wholeDecoder ModuleFile.shared


{-| `sharedModuleArtifactDecoder` with every fact in which the stub of the file is not what the bodies in it give.
-}
checkedModuleArtifactDecoder : Bytes.Decode.Decoder ( SharedModuleArtifact, List String )
checkedModuleArtifactDecoder =
    ModuleFile.decoder
        |> Bytes.Decode.andThen
            (\opened ->
                case ModuleFile.artifact ModuleFile.shared opened of
                    Just whole ->
                        Bytes.Decode.succeed
                            ( { typedGraph = whole.typedGraph, typeEnv = whole.typeEnv }
                            , Stub.differences whole.stub (Stub.of_ whole)
                            )

                    Nothing ->
                        Bytes.Decode.fail
            )


{-| Names every fact in which the stub of a file is not that of the artifact which the file was made from. The artifact is taken as the encoding of a
typed graph gives it back, since a file does not have all that a graph in memory has.
-}
stubDifferences : TypedModuleArtifact -> Bytes -> List String
stubDifferences made bytes =
    case
        ( ModuleFile.open bytes |> Maybe.andThen (ModuleFile.stub ModuleFile.named)
        , Bytes.Decode.decode TOpt.localGraphDecoder (Bytes.Encode.encode (TOpt.localGraphEncoder made.typedGraph))
        )
    of
        ( Just stub, Just graph ) ->
            Stub.differences stub (Stub.of_ { typedGraph = graph, typeEnv = made.typeEnv })

        _ ->
            [ "the file or the graph cannot be read" ]


wholeDecoder : ModuleFile.Mode id -> Bytes.Decode.Decoder { typedGraph : TOpt.LocalGraph id, typeEnv : TypeEnv.ModuleTypeEnv }
wholeDecoder mode =
    ModuleFile.decoder
        |> Bytes.Decode.andThen
            (\opened ->
                case ModuleFile.artifact mode opened of
                    Just whole ->
                        Bytes.Decode.succeed { typedGraph = whole.typedGraph, typeEnv = whole.typeEnv }

                    Nothing ->
                        Bytes.Decode.fail
            )
