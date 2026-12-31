module Compiler.MonoOpt.LetGroup exposing
    ( ClosureBinding, detectMutualRecGroup, splitMutualRecGroup
    , isSiblingCapture, siblingCapturesLast
    , orderNode
    )

{-| Closures that capture one another cannot be built one after another, because
the first would capture a value that does not exist yet. They have to be found
and built together. This module finds such groups, and puts their captures in
the order that building them together needs.

A _group_ is two or more closures, bound next to each other in a chain of
`let`s, that capture one another directly or through other members. A _sibling
capture_ is a member's capture of a member of the group.

Code generation builds a group with the op `eco.papCreateGroup`, which lays out
each closure with its sibling captures after all its other captures. The list
`ClosureInfo.captures` gives a closure's captures in the order of their slots,
so a member's sibling captures must come last in it. `orderNode`
arranges that. It has to run before `Compiler.MonoOpt.AbiCloning`, which
records the types of captures in that order. `siblingCapturesLast` is the check
that the order still holds.

The groups are not recorded in the graph. `detectMutualRecGroup` is the one
definition of what a group is, for ordering captures and for generating code.


# Groups

@docs ClosureBinding, detectMutualRecGroup, splitMutualRecGroup


# Capture order

@docs isSiblingCapture, siblingCapturesLast
@docs orderNode

-}

import Array
import Compiler.Core.Name as Name
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Traverse as MonoTraverse
import Dict
import Set


{-| A let binding whose value is a closure literal, taken apart. `monoType` is
the type of the closure.
-}
type alias ClosureBinding =
    { name : Name.Name
    , closureInfo : Mono.ClosureInfo
    , lambdaBody : Mono.MonoExpr
    , monoType : Mono.MonoType
    }


{-| Returns the definition as a `ClosureBinding` when it binds a closure
literal, and `Nothing` otherwise, including for a tail-recursive definition.
-}
classifyClosureDef : Mono.MonoDef -> Maybe ClosureBinding
classifyClosureDef def =
    case def of
        Mono.MonoDef name (Mono.MonoClosure closureInfo body monoType) ->
            Just
                { name = name
                , closureInfo = closureInfo
                , lambdaBody = body
                , monoType = monoType
                }

        _ ->
            Nothing


{-| Returns the names in `boundSet`, other than `selfName`, that the closure
captures directly as a plain variable.
-}
closureSiblingRefs :
    Set.Set Name.Name
    -> Name.Name
    -> Mono.ClosureInfo
    -> Set.Set Name.Name
closureSiblingRefs boundSet selfName info =
    List.foldl
        (\( _, captureExpr, _ ) acc ->
            case captureExpr of
                Mono.MonoVarLocal refName _ ->
                    if refName /= selfName && Set.member refName boundSet then
                        Set.insert refName acc

                    else
                        acc

                _ ->
                    acc
        )
        Set.empty
        info.captures


{-| Returns the strongly connected component of `forwardGraph` that contains
`startName`: the names reachable from it that can also reach it, moving only
through names in `closureNames`. The result always contains `startName`.
-}
computeSCC :
    Set.Set Name.Name
    -> Dict.Dict Name.Name (Set.Set Name.Name)
    -> Name.Name
    -> Set.Set Name.Name
computeSCC closureNames forwardGraph startName =
    let
        reverseGraph =
            Dict.foldl
                (\from tos acc ->
                    Set.foldl
                        (\to acc2 ->
                            let
                                existing =
                                    Dict.get to acc2
                                        |> Maybe.withDefault Set.empty
                            in
                            Dict.insert to (Set.insert from existing) acc2
                        )
                        acc
                        tos
                )
                Dict.empty
                forwardGraph

        bfs graph start =
            let
                step visited frontier =
                    if Set.isEmpty frontier then
                        visited

                    else
                        let
                            nextFrontier =
                                Set.foldl
                                    (\n acc ->
                                        Dict.get n graph
                                            |> Maybe.withDefault Set.empty
                                            |> Set.foldl
                                                (\next a ->
                                                    if
                                                        Set.member next closureNames
                                                            && not (Set.member next visited)
                                                    then
                                                        Set.insert next a

                                                    else
                                                        a
                                                )
                                                acc
                                    )
                                    Set.empty
                                    frontier

                            newVisited =
                                Set.union visited nextFrontier
                        in
                        step newVisited nextFrontier
            in
            step (Set.singleton start) (Set.singleton start)

        forward =
            bfs forwardGraph startName

        backward =
            bfs reverseGraph startName
    in
    Set.intersect forward backward


{-| Finds the group of mutually recursive closures that starts at `def`, in the
let chain of `def` and the lets at the head of `body`. Returns the members in
chain order, and the rest of the chain as the expression that follows them.

Only the run of closure bindings at the head of the chain is considered, and
the group is the strongly connected component of their capture graph that
contains `def`. Returns `Nothing` when `def` is not a closure binding, when
that component has one member, or when it is not exactly the first bindings
of the run. So closures that capture one another with some other binding between
them are not a group.

-}
detectMutualRecGroup :
    Mono.MonoDef
    -> Mono.MonoExpr
    -> Maybe ( List ClosureBinding, Mono.MonoExpr )
detectMutualRecGroup def body =
    case classifyClosureDef def of
        Nothing ->
            Nothing

        Just firstClosure ->
            let
                ( followingDefs, finalBody ) =
                    splitLetChain body

                ( closureWindow, tailAfterWindow ) =
                    collectClosurePrefix Set.empty (def :: followingDefs)

                windowNames =
                    closureWindow |> List.map .name

                boundSet =
                    Set.fromList windowNames

                forwardGraph =
                    List.foldl
                        (\cb acc ->
                            Dict.insert cb.name
                                (closureSiblingRefs boundSet cb.name cb.closureInfo)
                                acc
                        )
                        Dict.empty
                        closureWindow

                scc =
                    computeSCC boundSet forwardGraph firstClosure.name

                sccSize =
                    Set.size scc
            in
            if sccSize < 2 then
                Nothing

            else
                let
                    windowWithIdx =
                        List.indexedMap Tuple.pair closureWindow

                    sccIndices =
                        windowWithIdx
                            |> List.filterMap
                                (\( i, cb ) ->
                                    if Set.member cb.name scc then
                                        Just i

                                    else
                                        Nothing
                                )

                    maxIdx =
                        List.maximum sccIndices |> Maybe.withDefault 0

                    minIdx =
                        List.minimum sccIndices |> Maybe.withDefault 0

                    isContiguous =
                        minIdx == 0 && (maxIdx - minIdx + 1 == sccSize)
                in
                if not isContiguous then
                    Nothing

                else
                    let
                        ( members, rest ) =
                            splitAtIndex sccSize closureWindow

                        restAsDefs =
                            List.map closureBindingToDef rest

                        bodyAfterGroup =
                            rebuildLetChainFromDefs
                                (restAsDefs ++ tailAfterWindow)
                                finalBody
                    in
                    Just ( members, bodyAfterGroup )


{-| Splits off a group of mutually recursive closures at the head of the let
chain `def` / `body`, as `detectMutualRecGroup` finds it: returns the group
alone, as a let chain ending in unit, the number of its members, and the rest of the chain. Returns
`Nothing` when the chain does not start with such a group.

It lets a chain that is otherwise taken one definition at a time keep the
members of a group together.

-}
splitMutualRecGroup : Mono.MonoDef -> Mono.MonoExpr -> Maybe ( Mono.MonoExpr, Int, Mono.MonoExpr )
splitMutualRecGroup def body =
    detectMutualRecGroup def body
        |> Maybe.map
            (\( members, restBody ) ->
                ( rebuildLetChainFromDefs (List.map closureBindingToDef members) Mono.MonoUnit
                , List.length members
                , restBody
                )
            )


{-| Returns the let definition that binds the closure.
-}
closureBindingToDef : ClosureBinding -> Mono.MonoDef
closureBindingToDef cb =
    Mono.MonoDef cb.name
        (Mono.MonoClosure cb.closureInfo cb.lambdaBody cb.monoType)


{-| Returns a chain of lets binding `defs` in order around `finalBody`. Every
let is given the type of `finalBody`.
-}
rebuildLetChainFromDefs : List Mono.MonoDef -> Mono.MonoExpr -> Mono.MonoExpr
rebuildLetChainFromDefs defs finalBody =
    case defs of
        [] ->
            finalBody

        d :: rest ->
            Mono.MonoLet d
                (rebuildLetChainFromDefs rest finalBody)
                (Mono.typeOf finalBody)


{-| Splits `defs` into the run of closure bindings at its head and the
definitions from the first other binding onwards. A binding of a name that is in `seen` or in the run already is another
one, since the closures before it do not mean it by that name.
-}
collectClosurePrefix :
    Set.Set Name.Name
    -> List Mono.MonoDef
    -> ( List ClosureBinding, List Mono.MonoDef )
collectClosurePrefix seen defs =
    case defs of
        [] ->
            ( [], [] )

        d :: rest ->
            case classifyClosureDef d of
                Just c ->
                    if Set.member c.name seen then
                        ( [], defs )

                    else
                        let
                            ( prefix, tailRest ) =
                                collectClosurePrefix (Set.insert c.name seen) rest
                        in
                        ( c :: prefix, tailRest )

                Nothing ->
                    ( [], d :: rest )


{-| Returns the first `n` elements of `xs` and the rest.
-}
splitAtIndex : Int -> List a -> ( List a, List a )
splitAtIndex n xs =
    ( List.take n xs, List.drop n xs )


{-| Returns the definitions of the chain of lets at the head of `expr`, in
order, and the expression under the last of them.
-}
splitLetChain : Mono.MonoExpr -> ( List Mono.MonoDef, Mono.MonoExpr )
splitLetChain expr =
    case expr of
        Mono.MonoLet def body _ ->
            let
                ( rest, finalBody ) =
                    splitLetChain body
            in
            ( def :: rest, finalBody )

        _ ->
            ( [], expr )


{-| Tells whether the capture is a plain reference to a member of the group
`memberNames`.
-}
isSiblingCapture : Set.Set Name.Name -> ( Name.Name, Mono.MonoExpr, Bool ) -> Bool
isSiblingCapture memberNames ( _, captureExpr, _ ) =
    case captureExpr of
        Mono.MonoVarLocal refName _ ->
            Set.member refName memberNames

        _ ->
            False


{-| Tells whether the captures of members of the group `memberNames` form the
end of the list. This holds for a list without any.
-}
siblingCapturesLast : Set.Set Name.Name -> List ( Name.Name, Mono.MonoExpr, Bool ) -> Bool
siblingCapturesLast memberNames captures =
    captures
        |> List.foldl
            (\capture ( seenSibling, ok ) ->
                if isSiblingCapture memberNames capture then
                    ( True, ok )

                else
                    ( seenSibling, ok && not seenSibling )
            )
            ( False, True )
        |> Tuple.second


{-| Returns the node with the sibling captures of each group member in it moved to the
end of its captures. The other captures keep their order, and so do the sibling
captures among themselves. A node that holds no expression is returned as it is.

A group is looked for at each `let`, so one that starts further down a chain is
found too. A closure can be in a group and also in a smaller one that starts
further down. The smaller is ordered first, and ordering the larger afterwards
leaves both in order.

-}
orderNode : Mono.MonoNode -> Mono.MonoNode
orderNode node =
    case node of
        Mono.MonoDefine expr t ->
            Mono.MonoDefine (orderExpr expr) t

        Mono.MonoTailFunc params body t ->
            Mono.MonoTailFunc params (orderExpr body) t

        Mono.MonoPortIncoming expr t ->
            Mono.MonoPortIncoming (orderExpr expr) t

        Mono.MonoPortOutgoing expr t ->
            Mono.MonoPortOutgoing (orderExpr expr) t

        _ ->
            node


{-| Returns `expr` with the captures of the group members in it ordered, inner
expressions first.
-}
orderExpr : Mono.MonoExpr -> Mono.MonoExpr
orderExpr =
    MonoTraverse.mapExpr
        (\e ->
            case e of
                Mono.MonoLet def body _ ->
                    detectMutualRecGroup def body
                        |> Maybe.andThen orderMembers

                _ ->
                    Nothing
        )


{-| Returns the group's let chain rebuilt with each member's sibling captures
last, or `Nothing` when they all are already.
-}
orderMembers : ( List ClosureBinding, Mono.MonoExpr ) -> Maybe Mono.MonoExpr
orderMembers ( members, restBody ) =
    let
        memberNames =
            Set.fromList (List.map .name members)
    in
    if List.all (\m -> siblingCapturesLast memberNames m.closureInfo.captures) members then
        Nothing

    else
        let
            ordered m =
                let
                    info =
                        m.closureInfo

                    ( others, siblings ) =
                        List.partition (not << isSiblingCapture memberNames) info.captures
                in
                { m | closureInfo = { info | captures = others ++ siblings } }
        in
        Just (rebuildLetChainFromDefs (List.map (ordered >> closureBindingToDef) members) restBody)
