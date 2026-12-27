module Compiler.PreMono.AssignMVarIdsHelpers exposing (assignIdsToType, decodedGraph, unsharedGraph)

{-| Helpers for tests that assign ids as `Compiler.PreMono.AssignMVarIds` does.

In a build every typed graph that reaches id assignment has been written by the
typed codec and read back, with the types that repeat marked as shared
(`Compiler.IR.Typed.SharedType`). `decodedGraph` does that to a graph a test has in
memory. The result lacks what the codec does not write, such as the nodes'
dependency sets, as in a build. `unsharedGraph` does the same with nothing marked
as shared, for comparison.

`assignIdsToType` is for tests that need one canonical type with ids assigned,
without building a program.

`assignIdsToType` runs `AssignMVarIds.assignIds` on a graph that holds only one
annotation, with no declared variables and no solver roots. The type is then the
first thing the walk meets, so its variables take the first `MVarId`s in the
order the walk meets them, and every arrow gets a fresh `ArrowId`. Each
variable's super-type comes from its name, as `assignIds` gives it to every
variable with no solver root.

@docs assignIdsToType, decodedGraph, unsharedGraph

-}

import Bytes.Decode
import Bytes.Encode
import Compiler.Core.Name exposing (Name)
import Compiler.Core.StringTable exposing (StringTable)
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.IR.Typed.SharedType as SharedType
import Compiler.IR.Typed.TypeTable as TypeTable
import Compiler.PreMono.AssignMVarIds as AssignMVarIds
import Data.Map as DMap
import Dict exposing (Dict)


{-| Returns `canType` with ids assigned as for one annotation, and the state
the supplies ended in.
-}
assignIdsToType : Can.Type Name -> ( Can.Type TypeIds.MVarId, AssignMVarIds.GlobalMVarState )
assignIdsToType canType =
    let
        global =
            TOpt.Global ModuleName.basics "fixture"

        graph =
            TOpt.GlobalGraph DMap.empty
                Dict.empty
                (DMap.insert TOpt.toComparableGlobal global (Can.Forall Dict.empty canType) DMap.empty)
                DMap.empty

        ( TOpt.GlobalGraph _ _ annotations _, state ) =
            AssignMVarIds.assignIds False False (decodedGraph graph)
    in
    case DMap.get TOpt.toComparableGlobal global annotations of
        Just (Can.Forall _ assigned) ->
            ( assigned, state )

        Nothing ->
            Debug.todo "AssignMVarIdsHelpers.assignIdsToType: assignIds dropped the annotation"


{-| Returns `graph` as a build gives it to id assignment: encoded, and decoded with
the types that may be shared marked.
-}
decodedGraph : TOpt.GlobalGraph Name -> TOpt.GlobalGraph SharedType.Var
decodedGraph =
    throughCodec TypeTable.sharedDecoder


{-| Returns `graph` encoded and decoded with no type marked as shared, so that id
assignment rewrites every occurrence of every type.
-}
unsharedGraph : TOpt.GlobalGraph Name -> TOpt.GlobalGraph SharedType.Var
unsharedGraph =
    throughCodec (TypeTable.decoderWith SharedType.Named (\_ t -> t))


throughCodec : (StringTable -> Bytes.Decode.Decoder (TypeTable.Decoded SharedType.Var)) -> TOpt.GlobalGraph Name -> TOpt.GlobalGraph SharedType.Var
throughCodec tableDecoder graph =
    case Bytes.Decode.decode (TOpt.globalGraphDecoderWith tableDecoder) (Bytes.Encode.encode (TOpt.globalGraphEncoder graph)) of
        Just decoded ->
            decoded

        Nothing ->
            Debug.todo "AssignMVarIdsHelpers.throughCodec: the graph does not decode"
