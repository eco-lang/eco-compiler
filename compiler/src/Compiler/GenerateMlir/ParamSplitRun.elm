module Compiler.GenerateMlir.ParamSplitRun exposing (promoted)

{-| Decides which functions of a program get a `$psplit` worker (`Compiler.GenerateMlir.ParamSplit`, which has
the terms used here), from a row for each.

The decision needs the rows of all specializations. Those of the ones that have not changed can come from an
earlier build. Which parameters of a function are split can still change when its own row does not, because a
function that it passes one on to splits it no longer, or does so now.

@docs promoted

-}

import Compiler.GenerateMlir.Context as Ctx
import Compiler.GenerateMlir.Expr as Expr
import Compiler.GenerateMlir.ParamSplit exposing (Param, Row)
import Compiler.IR.Mono.Reads as Reads
import Dict exposing (Dict)
import System.Crash exposing (crash)


{-| Returns the promoted specs by SpecId, each with the plans of the parameters it
splits, from the rows of the nodes.

A spec is promoted when it is a definition (not a tail-recursive function) and at least
one of its parameters can be split (`Param`), given the specs promoted.

The table is computed by `fixpoint`.

-}
promoted : Reads.SpecTable Row -> Reads.SpecTable Ctx.PsplitInfo
promoted rows =
    let
        candidates : List ( Int, Row )
        candidates =
            Reads.wholeRows rows

        -- Every pass that changes the table adds a split parameter, so no
        -- more passes than parameters can change it.
        maxPasses : Int
        maxPasses =
            List.foldl (\( _, params ) n -> n + List.length params) 1 candidates

        members : Dict Int Ctx.PsplitInfo
        members =
            fixpoint candidates maxPasses 0 Dict.empty
    in
    Reads.derive
        (\specId _ ->
            case Dict.get specId members of
                Just info ->
                    Reads.Known info

                Nothing ->
                    Reads.Absent
        )
        rows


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
fixpoint : List ( Int, Row ) -> Int -> Int -> Dict Int Ctx.PsplitInfo -> Dict Int Ctx.PsplitInfo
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
onePass : List ( Int, Row ) -> Dict Int Ctx.PsplitInfo -> Dict Int Ctx.PsplitInfo
onePass candidates prev =
    let
        planOf : Param -> Maybe Ctx.SlotPlan
        planOf param =
            if Expr.splitNeedsMet param.kind (\specId -> Dict.get specId prev) (Just param.needs) then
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
