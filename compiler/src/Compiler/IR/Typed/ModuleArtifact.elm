module Compiler.IR.Typed.ModuleArtifact exposing
    ( TypedModuleArtifact, SharedModuleArtifact
    , typedModuleArtifactEncoder, typedModuleArtifactDecoder, sharedModuleArtifactDecoder
    )

{-| Monomorphization needs, for each module, both its typed optimized code and
the definitions of the custom types that code names, and this module bundles
the two into the one value that a module's `.ecot` file holds. An `.ecot` file
is the per-module typed artifact, written when the module is compiled and read
back when code is generated.

The file is the local graph, as `Compiler.IR.Typed.Optimized.localGraphEncoder`
writes it, followed by the module type environment, as
`Compiler.IR.Typed.TypeEnv.moduleTypeEnvEncoder` writes it. Each carries its own
string-table preamble.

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

-}

import Bytes.Decode
import Bytes.Encode
import Compiler.Core.Name exposing (Name)
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.IR.Typed.SharedType as SharedType
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Compiler.IR.Typed.TypeTable as TypeTable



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


{-| Produces an encoder writing `artifact` in the `.ecot` layout: the graph,
then the type environment.
-}
typedModuleArtifactEncoder : TypedModuleArtifact -> Bytes.Encode.Encoder
typedModuleArtifactEncoder artifact =
    Bytes.Encode.sequence
        [ TOpt.localGraphEncoder artifact.typedGraph
        , TypeEnv.moduleTypeEnvEncoder artifact.typeEnv
        ]


{-| A decoder for an artifact as `typedModuleArtifactEncoder` writes it. It
fails when the graph's format-version byte is not the current one.
-}
typedModuleArtifactDecoder : Bytes.Decode.Decoder TypedModuleArtifact
typedModuleArtifactDecoder =
    Bytes.Decode.map2 TypedModuleArtifact
        TOpt.localGraphDecoder
        TypeEnv.moduleTypeEnvDecoder


{-| `typedModuleArtifactDecoder` with the graph's repeated types marked as shared.
-}
sharedModuleArtifactDecoder : Bytes.Decode.Decoder SharedModuleArtifact
sharedModuleArtifactDecoder =
    Bytes.Decode.map2 SharedModuleArtifact
        (TOpt.localGraphDecoderWith TypeTable.sharedDecoder)
        TypeEnv.moduleTypeEnvDecoder
