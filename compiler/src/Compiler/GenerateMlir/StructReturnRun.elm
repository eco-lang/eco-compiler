module Compiler.GenerateMlir.StructReturnRun exposing (promoted)

{-| Decides which functions of a program get a `$sret` worker (`Compiler.GenerateMlir.StructReturn`, which has
the terms used here), from a row for each.

The decision needs the rows of all specializations. Those of the ones that have not changed can come from an
earlier build. Whether a function is promoted can still change when its own row does not, because a function
that it calls is no longer promoted, or is so now.

@docs promoted

-}

import Compiler.Config as Config
import Compiler.GenerateMlir.Context as Ctx
import Compiler.GenerateMlir.StructReturn as StructReturn exposing (Row)
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Dict exposing (Dict)
import Kv exposing (Kv)


{-| Returns the promoted specs by SpecId, each with the layout and slot types of its
result, from the rows of the nodes. `constructors` gives the constructor of each
constructor spec.

A spec is a base member when it is a candidate and every leaf of its result spine fits:
it is a tuple literal, or for a custom type a saturated call of the constructor, with the
slot types of the result.

When `sretFresh` is on, a leaf of a definition may also be a direct call to a member
(itself included) with the same result (`greatest`).

-}
promoted : Config.EcoConfig -> Reads.SpecTable Mono.CtorShape -> Reads.SpecTable Row -> Reads.SpecTable Ctx.SretInfo
promoted config constructors rows =
    let
        base : Row -> Bool
        base row =
            StructReturn.spineFits (calleeFits constructors (StructReturn.keyOf row.info)) row.spine

        admitted : List ( Int, Row )
        admitted =
            List.filter (\( _, row ) -> (config.sretFresh && not row.tailFunc) || base row) (Reads.wholeRows rows)

        table : Kv Int Ctx.SretInfo
        table =
            List.foldl (\( specId, row ) acc -> Kv.insert specId row.info acc) Kv.empty admitted

        members : Kv Int Ctx.SretInfo
        members =
            if config.sretFresh then
                greatest constructors (List.filter (\( _, row ) -> not row.tailFunc) admitted) table

            else
                table
    in
    Reads.derive
        (\specId _ ->
            case Kv.get specId members of
                Just info ->
                    Reads.Known info

                Nothing ->
                    Reads.Absent
        )
        rows


{-| Tells whether a call at a leaf is one of the constructor that `key` asks for.
-}
calleeFits : Reads.SpecTable Mono.CtorShape -> StructReturn.Key -> StructReturn.LeafCall -> Bool
calleeFits constructors key call =
    StructReturn.ctorLeafFits key call (Reads.wholeAnswer (Reads.ofSpec call.callee constructors))


{-| Returns the greatest fixpoint of the `sretFresh` rule, starting from `table`, by a
worklist with no pass limit. `definitions` are the members that are not tail-recursive.

Each of them is checked once; one with a leaf that is neither a fitting constructor call
nor a call to a member of the current table with the same result is dropped, and the
members that call it at a leaf are checked again. Whether a member passes is monotone in
the table (a smaller table admits no more), so the greatest fixpoint is unique, the order
of the checks does not matter, and each drop removes a member, so it ends. At the fixpoint
a surviving definition's leaves are literals, constructor calls or calls to surviving
members, which is the consistency code generation needs. Tail-recursive functions are not
checked again, because their leaves do not depend on the table.

A least fixpoint cannot admit a group of functions whose result leaves are
calls to each other, as in a recursive descent where each case calls the next:
each waits for another to be admitted first. Starting from every candidate and
removing failures admits them. It also admits a cycle that has no literal
anywhere in it, but such functions agree with each other, so the table
is still consistent.

-}
greatest : Reads.SpecTable Mono.CtorShape -> List ( Int, Row ) -> Kv Int Ctx.SretInfo -> Kv Int Ctx.SretInfo
greatest constructors definitions table =
    let
        spines : Dict Int StructReturn.Spine
        spines =
            List.foldl (\( specId, c ) acc -> Dict.insert specId c.spine acc) Dict.empty definitions

        -- For each member, the members whose result spine calls it at a leaf.
        callersOf : Dict Int (List Int)
        callersOf =
            List.foldl
                (\( specId, c ) acc ->
                    case c.spine of
                        StructReturn.Fit calls ->
                            List.foldl (\call a -> Dict.update call.callee (\v -> Just (specId :: Maybe.withDefault [] v)) a) acc calls

                        StructReturn.Unfit ->
                            acc
                )
                Dict.empty
                definitions

        fits : StructReturn.Key -> Kv Int Ctx.SretInfo -> StructReturn.LeafCall -> Bool
        fits key members call =
            calleeFits constructors key call || Maybe.map StructReturn.keyOf (Kv.get call.callee members) == Just key

        go : List Int -> Kv Int Ctx.SretInfo -> Kv Int Ctx.SretInfo
        go work members =
            case work of
                [] ->
                    members

                specId :: rest ->
                    case ( Kv.get specId members, Dict.get specId spines ) of
                        ( Just info, Just spine ) ->
                            if StructReturn.spineFits (fits (StructReturn.keyOf info) members) spine then
                                go rest members

                            else
                                go (Maybe.withDefault [] (Dict.get specId callersOf) ++ rest) (Kv.remove specId members)

                        _ ->
                            go rest members
    in
    go (List.map Tuple.first definitions) table
