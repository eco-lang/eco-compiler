module Compiler.MonoOpt.LambdaHome exposing (recordFrom, soleHomes)

{-| A lambda is written in one definition, but the inliner copies it, with the body it
is in, into other specializations. Every copy keeps the lambda's member, so a call that
can only reach that member has several functions to choose from. Which copies there are
depends on the whole program.

The _home_ of a lambda is a specialization whose own source holds it. A call that names the
home's copy does not depend on the others. Any copy can stand for any other, as they all
capture the same values in the same order (invariant LSS_047).

@docs recordFrom, soleHomes

-}

import Array
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Traverse as Traverse
import Dict exposing (Dict)
import Hash


{-| Returns the second graph with `memberHomes` filled in from the closures of the
first. The first is the graph before inlining, where a closure is only in the
specialization whose source holds it, and the second the same graph after.
-}
recordFrom : Mono.MonoGraph -> Mono.MonoGraph -> Mono.MonoGraph
recordFrom (Mono.MonoGraph before) (Mono.MonoGraph after) =
    Mono.MonoGraph
        { after
            | memberHomes =
                Array.foldl (\node ( specId, acc ) -> ( specId + 1, homesInNode specId node acc )) ( 0, Dict.empty ) before.nodes
                    |> Tuple.second
        }


{-| Adds `specId` to the homes of the member of every closure in the node.
-}
homesInNode : Mono.SpecId -> Maybe Mono.MonoNode -> Dict Int (List Mono.SpecId) -> Dict Int (List Mono.SpecId)
homesInNode specId node homes =
    let
        add present =
            case present of
                Just (h :: rest) ->
                    -- The nodes come in order, so a home that was added before is the first.
                    if h == specId then
                        present

                    else
                        Just (specId :: h :: rest)

                _ ->
                    Just [ specId ]

        step acc expr =
            case expr of
                Mono.MonoClosure info _ _ ->
                    case info.lssMember of
                        Just m ->
                            Dict.update m add acc

                        Nothing ->
                            acc

                _ ->
                    acc
    in
    case node of
        Just (Mono.MonoDefine e _) ->
            Traverse.foldExprAccFirst step homes e

        Just (Mono.MonoTailFunc _ e _) ->
            Traverse.foldExprAccFirst step homes e

        Just (Mono.MonoPortIncoming e _) ->
            Traverse.foldExprAccFirst step homes e

        Just (Mono.MonoPortOutgoing e _) ->
            Traverse.foldExprAccFirst step homes e

        _ ->
            homes


{-| Returns the homes of the members, by member, for those whose home's type proves
that there can be no other: neither a parameter nor the final result of the home has an
arrow in it.

The specializations of a global that differ only in lambda sets share the members of its
lambdas. A type without such arrows has no lambda sets to differ in, so that there is
one home is not a fact about who else uses the global.

-}
soleHomes : Mono.MonoGraph -> Dict Int Mono.SpecId
soleHomes (Mono.MonoGraph graph) =
    Dict.foldl
        (\member homes acc ->
            case homes of
                [ home ] ->
                    case Array.get home graph.registry.reverseMapping of
                        Just (Just ( _, tipe )) ->
                            if passesNoFunctions tipe then
                                Dict.insert member home acc

                            else
                                acc

                        _ ->
                            acc

                _ ->
                    acc
        )
        Dict.empty
        graph.memberHomes


{-| Returns whether no parameter and no final result of the type has an arrow in it.
-}
passesNoFunctions : Mono.MonoType -> Bool
passesNoFunctions tipe =
    case tipe of
        Mono.MFunction _ params ret ->
            List.all (\p -> hasNoArrow (Hash.value p)) params && passesNoFunctions (Hash.value ret)

        _ ->
            hasNoArrow tipe


hasNoArrow : Mono.MonoType -> Bool
hasNoArrow tipe =
    List.isEmpty (Mono.arrowAnnosInOrder tipe)
