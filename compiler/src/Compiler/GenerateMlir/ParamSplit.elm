module Compiler.GenerateMlir.ParamSplit exposing (Row, Param, rowOf)

{-| A function that is given a tuple, or another value with a few fields, and only takes
it apart can have the fields passed instead, so that a caller that has them need not
allocate the value. Such a function gets a second entry point, its `$psplit` worker, and
is then _promoted_. This module decides which functions are, and which of their
parameters are split.

Whether a function is promoted depends on its own body and on the functions it calls: a
parameter may be passed on to another function whole if that one splits it too. It does
not depend on its callers: if it did, a new use of a function in one module would change
the code of the function and of its callers in others. A worker that nobody calls costs
one more call, from the function to its worker, or is dropped by the back end when the
function calls another one of its workers.

The decision is made in two parts. `rowOf` says what one node adds to it, from that node and
the constructors of its parameters' types alone, with everything about another function left
open. `Compiler.GenerateMlir.ParamSplitRun` decides from the rows of all the nodes, without
seeing one. It asks one thing about a callee: how it splits the position that a parameter is
passed on at.

A row can be kept from an earlier build, under the symbol of its specialization and with the
symbols of the callees in place of their SpecIds.

@docs Row, Param, rowOf

-}

import Compiler.Config as Config
import Compiler.Core.Name as Name
import Compiler.GenerateMlir.Context as Ctx
import Compiler.GenerateMlir.Expr as Expr
import Compiler.GenerateMlir.Types as Types
import Compiler.IR.Mono as Mono
import Hash



-- ====== ROWS ======


{-| What a node adds to the decision: an entry for each parameter of a definition that
is a function. At least one could be split.
-}
type alias Row =
    List (Maybe Param)


{-| A parameter that can be split if what its uses ask of other functions holds
(`Expr.paramSplitNeeds`), and how it would be.
-}
type alias Param =
    { kind : Mono.ContainerKind
    , plan : Ctx.SlotPlan
    , needs : Expr.SplitNeeds
    }


{-| Returns the row of a node, or `Nothing` when it is no function or none of its parameters
could be split. `ctorShapes` gives the constructors of the parameters' types. There are no rows
with `psplitParams` off.
-}
rowOf : Config.EcoConfig -> Mono.LayoutMap (List Mono.CtorShape) -> Mono.MonoNode -> Maybe Row
rowOf config ctorShapes node =
    if not config.psplitParams then
        Nothing

    else
        case node of
            Mono.MonoDefine (Mono.MonoClosure closureInfo body _) _ ->
                let
                    params : List (Maybe Param)
                    params =
                        List.map (paramOf ctorShapes body) closureInfo.params
                in
                if List.any ((/=) Nothing) params then
                    Just params

                else
                    Nothing

            _ ->
                Nothing


{-| Returns how the parameter could be split: a tuple into its elements, and a custom
type with one constructor of 2 to 6 fields into those. Returns `Nothing` for another type
and for a parameter whose uses in `body` rule it out.
-}
paramOf : Mono.LayoutMap (List Mono.CtorShape) -> Mono.MonoExpr -> ( Name.Name, Mono.MonoType ) -> Maybe Param
paramOf ctorShapes body ( name, monoType ) =
    let
        with : Mono.ContainerKind -> (() -> Ctx.SlotPlan) -> Maybe Param
        with kind plan =
            Expr.paramSplitNeeds kind name body
                |> Maybe.map (\needs -> { kind = kind, plan = plan (), needs = needs })
    in
    case monoType of
        Mono.MTuple ts ->
            with (Mono.tupleContainerKind ts)
                (\() ->
                    let
                        layout =
                            Types.computeTupleLayout (Mono.tupleMap Hash.value ts)
                    in
                    { spec = Ctx.SplitTuple layout, slotTypes = Mono.tupleToList (Types.tupleSlotTypes layout) }
                )

        _ ->
            splittableCtor ctorShapes monoType
                |> Maybe.andThen
                    (\shape ->
                        with (Mono.CustomContainer shape.name)
                            (\() ->
                                let
                                    layout =
                                        Types.computeCtorLayout shape
                                in
                                { spec = Ctx.SplitCtor layout, slotTypes = Types.ctorSlotTypes layout }
                            )
                    )


{-| Returns the one constructor of a custom type if it has 2 to 6 fields.
-}
splittableCtor : Mono.LayoutMap (List Mono.CtorShape) -> Mono.MonoType -> Maybe Mono.CtorShape
splittableCtor ctorShapes monoType =
    case monoType of
        Mono.MCustom _ _ _ ->
            case Mono.layoutMapGet monoType ctorShapes of
                Just [ shape ] ->
                    if List.length shape.fieldTypes >= 2 && List.length shape.fieldTypes <= 6 then
                        Just shape

                    else
                        Nothing

                _ ->
                    Nothing

        _ ->
            Nothing
