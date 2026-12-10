module Compiler.MonoOpt.LetGroup exposing
    ( ClosureBinding, detectMutualRecGroup, splitMutualRecGroup
    , isSiblingCapture, siblingCapturesLast
    , orderGroupCaptures
    )

{-| Groups of mutually recursive closures bound by one `let` chain, and the
order of their captures.

A group is built at once by `eco.papCreateGroup`, whose layout puts each
member's other captures first and its slots for sibling closures after them.
A closure's `ClosureInfo.captures` lists its capture slots in slot order
(MONO_036), so a member's sibling captures must come last there.
`orderGroupCaptures` puts them there, before `Compiler.MonoOpt.AbiCloning`
records capture types, and code generation, which finds the groups again with
`detectMutualRecGroup`, checks it with `siblingCapturesLast`
(plans/let-group-capture-order.md).


# Groups

@docs ClosureBinding, detectMutualRecGroup, splitMutualRecGroup


# Capture order

@docs isSiblingCapture, siblingCapturesLast
@docs orderGroupCaptures

-}

import Array
import Compiler.Core.Name as Name
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Traverse as MonoTraverse
import Dict
import Set


{-| A let binding whose value is a closure literal, taken apart: the bound
name, the closure's information and body, and the closure's type.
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
through names in `closureNames`. Both reachabilities are found by an iterative
breadth-first search. The result always contains `startName`.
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


{-| Finds a group of mutually recursive closures that starts at `def`: two or
more closure bindings at the head of the let chain that capture one another.
Returns the members in chain order with the rest of the chain rebuilt as the
body after them.

Only the run of closure bindings at the head of the chain is considered, and
the group is the strongly connected component of their capture graph that
contains `def`. Returns `Nothing` when `def` is not a closure binding, when
that component has one member, or when it is not exactly the first bindings
of the run.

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
                    collectClosurePrefix (def :: followingDefs)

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
alone, as a let chain ending in unit, and the rest of the chain. `Nothing`
when the chain does not start with such a group.

A caller that generates a chain one definition at a time (a tail loop's let
step, `Compiler.GenerateMlir.TailRec`) uses it to generate the group's closures
together, so that each one captures its siblings' values rather than their
placeholders.

-}
splitMutualRecGroup : Mono.MonoDef -> Mono.MonoExpr -> Maybe ( Mono.MonoExpr, Mono.MonoExpr )
splitMutualRecGroup def body =
    detectMutualRecGroup def body
        |> Maybe.map
            (\( members, restBody ) ->
                ( rebuildLetChainFromDefs (List.map closureBindingToDef members) Mono.MonoUnit
                , restBody
                )
            )


{-| Returns the closure binding as the let definition it came from.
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
definitions from the first other binding onwards.
-}
collectClosurePrefix :
    List Mono.MonoDef
    -> ( List ClosureBinding, List Mono.MonoDef )
collectClosurePrefix defs =
    case defs of
        [] ->
            ( [], [] )

        d :: rest ->
            case classifyClosureDef d of
                Just c ->
                    let
                        ( prefix, tailRest ) =
                            collectClosurePrefix rest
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


{-| Whether the capture is a member of the group `memberNames`: a plain
reference to one of them.
-}
isSiblingCapture : Set.Set Name.Name -> ( Name.Name, Mono.MonoExpr, Bool ) -> Bool
isSiblingCapture memberNames ( _, captureExpr, _ ) =
    case captureExpr of
        Mono.MonoVarLocal refName _ ->
            Set.member refName memberNames

        _ ->
            False


{-| Whether no capture other than a sibling of the group `memberNames` comes
after one, so that the sibling captures form the end of the list (MONO_036).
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


{-| Returns the graph with each member of every group of mutually recursive
closures capturing its siblings last, keeping the order of the other captures
and of the siblings among themselves (MONO_036).

Every `let` is asked for a group, as code generation does. A member that is
also found in a smaller group further down its chain is reordered for both,
which keeps the siblings of the larger group last.

-}
orderGroupCaptures : Mono.MonoGraph -> Mono.MonoGraph
orderGroupCaptures (Mono.MonoGraph mono0) =
    Mono.MonoGraph { mono0 | nodes = Array.map (Maybe.map orderNode) mono0.nodes }


{-| Returns the node with its group members' captures ordered, for each kind
of node that holds an expression.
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


{-| Returns `expr` with the captures of every group member in it ordered.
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
