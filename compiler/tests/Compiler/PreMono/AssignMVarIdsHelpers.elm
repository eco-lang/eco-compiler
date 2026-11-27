module Compiler.PreMono.AssignMVarIdsHelpers exposing (assignIdsToType)

{-| Fixture builders for tests that need one canonical type with ids assigned
the way `Compiler.PreMono.AssignMVarIds` assigns them, without building a
program.

`assignIdsToType` runs `AssignMVarIds.assignIds` on a graph that holds only one
annotation, with no declared variables and no solver roots. The type is then the
first thing the walk meets, so its variables take the first `MVarId`s in the
order the walk meets them, and every arrow gets a fresh `ArrowId`. Each
variable's super-type comes from its name, as `assignIds` gives it to every
variable with no solver root.

@docs assignIdsToType

-}

import Compiler.Core.Name exposing (Name)
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Typed.Optimized as TOpt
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
            AssignMVarIds.assignIds False False graph
    in
    case DMap.get TOpt.toComparableGlobal global annotations of
        Just (Can.Forall _ assigned) ->
            ( assigned, state )

        Nothing ->
            Debug.todo "AssignMVarIdsHelpers.assignIdsToType: assignIds dropped the annotation"
