module Compiler.GenerateMlir.ParamSplit exposing
    ( Facts, noFacts, factsOf
    , promoted
    )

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

The decision is made in two parts. `factsOf` says what one node adds to it, from that
node alone, with everything about another function left open, and `promoted` decides from
the facts of all the nodes, without seeing one. The facts of a node can therefore be kept
from an earlier build.

@docs Facts, noFacts, factsOf
@docs promoted

-}

import Array exposing (Array)
import Compiler.Config as Config
import Compiler.Core.Name as Name
import Compiler.GenerateMlir.Context as Ctx
import Compiler.GenerateMlir.Expr as Expr
import Compiler.GenerateMlir.Types as Types
import Compiler.IR.Mono as Mono
import Dict exposing (Dict)
import Hash
import System.Crash exposing (crash)



-- ====== FACTS ======


{-| What a node adds to the decision: an entry for each parameter of a definition that
is a function. The list is empty when none of them could be split and for any other node.
-}
type alias Facts =
    List (Maybe Param)


{-| A parameter that can be split if what its uses ask of other functions holds
(`Expr.paramSplitNeeds`), and how it would be.
-}
type alias Param =
    { kind : Mono.ContainerKind
    , plan : Ctx.SlotPlan
    , needs : Expr.SplitNeeds
    }


{-| The facts of a node that adds nothing.
-}
noFacts : Facts
noFacts =
    []


{-| Returns the facts of a node. `ctorShapes` gives the constructors of the parameters'
types. There are no facts with `psplitParams` off.
-}
factsOf : Config.EcoConfig -> Mono.LayoutMap (List Mono.CtorShape) -> Mono.MonoNode -> Facts
factsOf config ctorShapes node =
    if not config.psplitParams then
        noFacts

    else
        case node of
            Mono.MonoDefine (Mono.MonoClosure closureInfo body _) _ ->
                let
                    params : List (Maybe Param)
                    params =
                        List.map (paramOf ctorShapes body) closureInfo.params
                in
                if List.any ((/=) Nothing) params then
                    params

                else
                    noFacts

            _ ->
                noFacts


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



-- ====== THE DECISION ======


{-| Returns the promoted specs by SpecId, each with the plans of the parameters it
splits, from the facts of the nodes, by SpecId.

A spec is promoted when it is a definition (not a tail-recursive function) and at least
one of its parameters can be split (`Param`), given the specs promoted.

The table is computed by `fixpoint`.

-}
promoted : Array (Maybe Facts) -> Dict Int Ctx.PsplitInfo
promoted facts =
    let
        candidates : List ( Int, Facts )
        candidates =
            Array.toIndexedList facts
                |> List.filterMap
                    (\( specId, maybeFacts ) ->
                        case maybeFacts of
                            Just ((_ :: _) as params) ->
                                Just ( specId, params )

                            _ ->
                                Nothing
                    )

        -- Every pass that changes the table adds a split parameter, so no
        -- more passes than parameters can change it.
        maxPasses : Int
        maxPasses =
            List.foldl (\( _, params ) n -> n + List.length params) 1 candidates
    in
    fixpoint candidates maxPasses 0 Dict.empty


{-| Returns the promotion table, by repeating `onePass` from `prev` until a pass returns
its input unchanged. Each pass judges the whole program against the table of the pass
before it, so the result does not depend on the order specs are visited in.

Judging against a table lets a parameter be passed whole to a member's split position
without disqualifying it. A larger previous table only admits
more, so the table grows from pass to pass: every pass that changes it adds a member or
a split parameter, so it ends. Code generation consults the same table, so it needs
every member to qualify against the final one.

`maxPasses` is one more than the number of parameters that could be split at most, and
`iter` counts the passes so far. Going past `maxPasses` could only come from a table that
does not grow monotonically, a compiler bug, and is a crash.

-}
fixpoint : List ( Int, Facts ) -> Int -> Int -> Dict Int Ctx.PsplitInfo -> Dict Int Ctx.PsplitInfo
fixpoint candidates maxPasses iter prev =
    let
        next : Dict Int Ctx.PsplitInfo
        next =
            onePass candidates prev
    in
    if next == prev then
        next

    else if iter > maxPasses then
        crash "psplit: the parameter-promotion table did not settle (non-monotone pass; plans/incremental-front-end-03-order-free-output.md B5)"

    else
        fixpoint candidates maxPasses (iter + 1) next


{-| Returns the members chosen by one pass, judged against `prev`, the table from the
pass before. `candidates` have a parameter that could be split.
-}
onePass : List ( Int, Facts ) -> Dict Int Ctx.PsplitInfo -> Dict Int Ctx.PsplitInfo
onePass candidates prev =
    let
        planOf : Param -> Maybe Ctx.SlotPlan
        planOf param =
            if Expr.splitNeedsMet param.kind prev (Just param.needs) then
                Just param.plan

            else
                Nothing
    in
    List.foldl
        (\( specId, params ) acc ->
            let
                plans : List (Maybe Ctx.SlotPlan)
                plans =
                    List.map (Maybe.andThen planOf) params
            in
            if List.any ((/=) Nothing) plans then
                Dict.insert specId { paramPlans = plans } acc

            else
                acc
        )
        Dict.empty
        candidates
