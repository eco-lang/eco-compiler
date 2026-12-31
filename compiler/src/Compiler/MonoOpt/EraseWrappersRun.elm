module Compiler.MonoOpt.EraseWrappersRun exposing (erase, plan, ctorTable, Rewritten, rewriteNodes, finish, check)

{-| Erases the types that only wrap another (`Compiler.MonoOpt.EraseWrappers`) from a whole graph.

@docs erase, plan, ctorTable, Rewritten, rewriteNodes, finish, check

-}

import Array exposing (Array)
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Compiler.IR.Mono.Registry as Registry
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.MonoOpt.EraseWrappers as EraseWrappers
import Compiler.MonoOpt.KernelVisible as KernelVisible
import Dict
import Set exposing (Set)


{-| Erases the wrappers of `graph` that the options and `kv` allow, by the rules of
the docstring of `EraseWrappers`, and returns the graph with what was done. `kv` must have been
taken from `graph`.
-}
erase :
    EraseWrappers.Options
    -> KernelVisible.KvSet
    -> Mono.MonoGraph
    -> ( Mono.MonoGraph, EraseWrappers.EraseStats )
erase opts kv graph =
    let
        p =
            plan opts kv graph
    in
    if EraseWrappers.erasableIsEmpty p.erasable then
        ( graph, EraseWrappers.choiceStats p.choice )

    else
        finish p (rewriteNodes p (\_ -> False) (\x _ -> ( Nothing, x )) () graph) graph


{-| Decides what to erase from `graph`, by the rules of the docstring of `Compiler.MonoOpt.EraseWrappers`, without
changing it. The arguments are those of `erase`.
-}
plan : EraseWrappers.Options -> KernelVisible.KvSet -> Mono.MonoGraph -> EraseWrappers.Plan
plan opts kv (Mono.MonoGraph g) =
    EraseWrappers.plan opts kv g.ctorShapes (ctorTable (Reads.loadedOf (Mono.MonoGraph g)) (Array.map (Maybe.andThen EraseWrappers.ctorSpecOf) g.nodes))


{-| Returns the table of the constructors among the nodes of a program, by SpecId. `loaded` is what is loaded of it.
-}
ctorTable : Reads.Loaded -> Array (Maybe EraseWrappers.CtorSpec) -> Reads.SpecTable EraseWrappers.CtorSpec
ctorTable loaded =
    Reads.fromAll loaded "erased constructor"


{-| The outcome of `rewriteNodes`, from which `finish` makes a graph.

`end` is the state after the last node, and `visited`
holds the SpecIds of the nodes that were rewritten or replaced.

-}
type alias Rewritten ctx =
    { nodes : Array (Maybe Mono.MonoNode)
    , end : EraseWrappers.State ctx
    , visited : Set Int
    }


{-| Rewrites each node of the graph, as `EraseWrappers.rewriteNode` does. The nodes that it leaves are kept as they are.
-}
rewriteNodes : EraseWrappers.Plan -> (Mono.MonoNode -> Bool) -> (ctx -> Mono.MonoExpr -> ( Maybe Mono.MonoExpr, ctx )) -> ctx -> Mono.MonoGraph -> Rewritten ctx
rewriteNodes p extraTouches extra ctx0 (Mono.MonoGraph g) =
    let
        ( nodes, visited, ( _, end ) ) =
            Array.foldl
                (\maybeNode ( acc, seen, ( specId, st ) ) ->
                    case maybeNode of
                        Just node ->
                            case Reads.everythingLoaded (EraseWrappers.rewriteNode p extraTouches extra (Tuple.second (Registry.keyOf specId g.registry)) specId node st) of
                                ( Just node1, st1 ) ->
                                    ( Array.push (Just node1) acc, Set.insert specId seen, ( specId + 1, st1 ) )

                                ( Nothing, st1 ) ->
                                    ( Array.push maybeNode acc, seen, ( specId + 1, st1 ) )

                        Nothing ->
                            ( Array.push Nothing acc, seen, ( specId + 1, st ) )
                )
                ( Array.empty, Set.empty, ( 0, EraseWrappers.startState g.nextLambdaIndex ctx0 ) )
                g.nodes
    in
    { nodes = nodes, end = end, visited = visited }


{-| Returns the graph with the rewritten nodes in it, and what was done.

If the plan erases something, more than the nodes changes. The
constructor shapes are those of the plan, the types in the registry are erased, and
the call edges of the visited nodes are computed again. A lambda-set member that
was an erased constructor is recorded as a global. The graph's `repr` gets the
erased types, and the original constructor shapes unless it has some already.

-}
finish : EraseWrappers.Plan -> Rewritten ctx -> Mono.MonoGraph -> ( Mono.MonoGraph, EraseWrappers.EraseStats )
finish p rewritten (Mono.MonoGraph g) =
    let
        e =
            p.erasable
    in
    if EraseWrappers.erasableIsEmpty e then
        ( Mono.MonoGraph { g | nodes = rewritten.nodes }, EraseWrappers.choiceStats p.choice )

    else
        let
            erasedKeys =
                Mono.layoutMapFoldl
                    (\key _ acc ->
                        if EraseWrappers.isErasable e key then
                            Mono.layoutMapInsert key () acc

                        else
                            acc
                    )
                    g.repr.erasedKeys
                    g.ctorShapes

            erasedCtorNames : Set ( String, String )
            erasedCtorNames =
                Mono.layoutMapFoldl
                    (\key shapes acc ->
                        case key of
                            Mono.MCustom home _ _ ->
                                if EraseWrappers.isErasable e key then
                                    List.foldl (\shape -> Set.insert ( ModuleName.toComparableCanonical home, shape.name )) acc shapes

                                else
                                    acc

                            _ ->
                                acc
                    )
                    Set.empty
                    g.ctorShapes

            registry =
                g.registry

            repr =
                g.repr

            stats =
                EraseWrappers.choiceStats p.choice
        in
        ( Mono.MonoGraph
            { g
                | nodes = rewritten.nodes
                , nextLambdaIndex = rewritten.end.nextLambda
                , ctorShapes = p.ctorShapes
                , callEdges =
                    Array.indexedMap
                        (\i edges ->
                            if Set.member i rewritten.visited then
                                Array.get i rewritten.nodes |> Maybe.andThen identity |> Maybe.map Traverse.specEdgesOfNode

                            else
                                edges
                        )
                        g.callEdges
                , registry =
                    { registry
                        | reverseMapping =
                            Array.map
                                (\entry ->
                                    case entry of
                                        Just ( gl, t ) ->
                                            case EraseWrappers.eraseTypeMaybe e t of
                                                Just t1 ->
                                                    Just ( gl, t1 )

                                                Nothing ->
                                                    entry

                                        Nothing ->
                                            entry
                                )
                                registry.reverseMapping
                    }
                , lssMemberOrigins =
                    Dict.map
                        (\_ origin ->
                            case origin of
                                Mono.OriginCtor home name ->
                                    if Set.member ( ModuleName.toComparableCanonical home, name ) erasedCtorNames then
                                        Mono.OriginGlobal home name

                                    else
                                        origin

                                _ ->
                                    origin
                        )
                        g.lssMemberOrigins
                , repr =
                    { repr
                        | printShapes =
                            if Mono.layoutMapValues repr.printShapes |> List.isEmpty then
                                changedShapes p.ctorShapes g.ctorShapes

                            else
                                repr.printShapes
                        , erasedKeys = erasedKeys
                    }
            }
        , { stats
            | erasedCtors = Set.size p.choice.ctors
            , erasedKeys = EraseWrappers.erasableSize e
            , ctorCallsRemoved = rewritten.end.counts.calls
            , unboxStepsRemoved = rewritten.end.counts.steps
          }
        )


{-| Returns the entries of `before` that `after`, the table once wrapper types are erased,
does not have in the same form: the erased types, and those that mention one. A type the
erasure does not concern has no entry, so that whether the program has an erased wrapper at
all shows only in the types that mention one.
-}
changedShapes : Mono.LayoutMap (List Mono.CtorShape) -> Mono.LayoutMap (List Mono.CtorShape) -> Mono.LayoutMap (List Mono.CtorShape)
changedShapes after before =
    let
        sameShape : Mono.CtorShape -> Mono.CtorShape -> Bool
        sameShape a b =
            a.name == b.name && a.tag == b.tag && sameList Mono.eqKeyLayout a.fieldTypes b.fieldTypes

        sameList : (a -> a -> Bool) -> List a -> List a -> Bool
        sameList same xs ys =
            List.length xs == List.length ys && List.all identity (List.map2 same xs ys)
    in
    Mono.layoutMapFoldl
        (\key shapes acc ->
            case Mono.layoutMapGet key after of
                Just shapes1 ->
                    if sameList sameShape shapes shapes1 then
                        acc

                    else
                        Mono.layoutMapInsert key shapes acc

                Nothing ->
                    Mono.layoutMapInsert key shapes acc
        )
        Mono.layoutMapEmpty
        before


{-| Checks that the nodes of a graph no longer mention the types its
`repr.erasedKeys` lists, and returns one message for each node that does. The types
looked at are those of `Traverse.anyNodeType`, so a call's `printType`, which keeps
an erased type on purpose, is not among them.
-}
check : Mono.MonoGraph -> List String
check (Mono.MonoGraph g) =
    let
        e : EraseWrappers.Erasable
        e =
            Mono.layoutMapFoldl (\key _ acc -> ( key, Mono.MUnit ) :: acc) [] g.repr.erasedKeys
                |> EraseWrappers.erasableFromList
    in
    if EraseWrappers.erasableIsEmpty e then
        []

    else
        Array.foldl
            (\maybeNode ( acc, i ) ->
                case maybeNode of
                    Just node ->
                        if Traverse.anyNodeType (EraseWrappers.mentions e) node then
                            ( ("MONO_031 violation (spec " ++ String.fromInt i ++ "): a type still mentions an erased wrapper") :: acc, i + 1 )

                        else
                            ( acc, i + 1 )

                    Nothing ->
                        ( acc, i + 1 )
            )
            ( [], 0 )
            g.nodes
            |> Tuple.first
            |> List.reverse
