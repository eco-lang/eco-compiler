module Compiler.Monomorphize.Prune exposing
    ( pruneUnreachableSpecs, pruneAfterInline, pruneBeside, restrictToSccEdges
    , liveSpecs, addCustomTypes, Kept, pruneTo, closedType
    )

{-| Some specializations in a monomorphized graph are reached by no code: ones that
monomorphization made without a use for them in the end, and ones whose uses inlining
has absorbed. This module removes them, so that nothing later spends work on them.

A _specialization_ (spec) is one node of the `MonoGraph`, identified by its
`SpecId`. A spec is _live_ when it is reachable from a _root_ along spec
references. The roots are `main`'s spec and, if the program has one, the spec of its
flags init, the function that makes the program's flags. The flags init is a root
because the startup code that calls it is generated after pruning.

A `SpecId` is an index into the graph's arrays, and other parts of the graph hold
SpecIds too. So a prune never renumbers: a dead spec's slot becomes `Nothing`.

There are two entry points over one shared rebuild. `pruneUnreachableSpecs` is for a
graph fresh from monomorphization. It follows the graph's own `callEdges`, and while
copying the live nodes it also _closes_ them: a residual number variable
(see `Compiler.IR.Mono.resolveNumberType`) becomes `MInt`, and `ctorShapes` is
computed from the custom types that the live specs' parts name
(`Compiler.Monomorphize.Contribution`), closed in the same way. `pruneAfterInline` is for a graph whose bodies have
been rewritten. It collects the edges again from the current bodies, does no closing,
and leaves the graph's `callEdges` holding only the edges inside a strongly
connected component (`restrictToSccEdges`).

@docs pruneUnreachableSpecs, pruneAfterInline, pruneBeside, restrictToSccEdges


# In steps

The solver engine knows of many specs what they contribute without their part, and makes
`pruneUnreachableSpecs` of these.

@docs liveSpecs, addCustomTypes, Kept, pruneTo, closedType

-}

import Array exposing (Array)
import Compiler.Core.TypeIds as TypeIds
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Compiler.Monomorphize.Analysis as Analysis
import Compiler.Monomorphize.Contribution as Contribution
import Compiler.Monomorphize.State as State
import Data.BitSet as BitSet exposing (BitSet)
import Data.Graph as Graph
import Kv


{-| Returns the set of SpecIds reachable over `edges` from the roots: `main`'s
spec and the flags init's spec.

The edges must relate every spec to every spec its body refers to. A missing
edge can drop a live spec.

-}
reachableFromMain : Array (Maybe (List Int)) -> Mono.MonoGraph -> BitSet
reachableFromMain edges (Mono.MonoGraph record) =
    let
        size =
            record.registry.nextId

        (Mono.StaticMain mainSpecId) =
            record.main

        -- The code that calls the flags init is generated later, so no node need refer to it.
        flagsRoots =
            case record.flagsDecoder of
                Just specId ->
                    [ specId ]

                Nothing ->
                    []
    in
    markReachable edges (mainSpecId :: flagsRoots) (BitSet.fromSize size)


{-| Returns the payload type of every port and, if there is one, the type of the flags
a host gives the program. Values of these types cross between Elm and the host, so the
graph's table needs their constructor shapes whether or not a node mentions the types.
-}
runtimeRootTypes : { r | ports : List Mono.PortRegistration, flagsType : Maybe Mono.MonoType } -> List Mono.MonoType
runtimeRootTypes record =
    List.map .payloadType record.ports ++ Maybe.withDefault [] (Maybe.map List.singleton record.flagsType)


{-| Returns `visited` extended by every SpecId reachable over `callEdges` from
the ids on `stack`, by depth-first search with an explicit stack. An id with no
entry in `callEdges` has no successors.
-}
markReachable : Array (Maybe (List Int)) -> List Int -> BitSet -> BitSet
markReachable callEdges stack visited =
    case stack of
        [] ->
            visited

        specId :: rest ->
            if BitSet.member specId visited then
                markReachable callEdges rest visited

            else
                let
                    visited1 =
                        BitSet.insert specId visited

                    neighbors =
                        case Array.get specId callEdges |> Maybe.andThen identity of
                            Nothing ->
                                []

                            Just edges ->
                                edges
                in
                markReachable callEdges (neighbors ++ rest) visited1


{-| What a prune does to the entries it keeps: `node` and `tipe` transform a
kept node and a kept `reverseMapping` type, `hasResidual` says whether a type
needs `tipe` at all, `mayHaveVariables` whether a spec needs either, and `ctorShapes`
produces the new constructor-shape map from the old one. `pruneTo` closes residual number
variables through it; `pruneAfterInline` passes functions that change nothing.
-}
type alias Closer =
    { node : Mono.MonoNode -> Mono.MonoNode
    , tipe : Mono.MonoType -> Mono.MonoType
    , hasResidual : Mono.MonoType -> Bool
    , mayHaveVariables : Mono.SpecId -> Bool
    , ctorShapes : Mono.LayoutMap (List Mono.CtorShape) -> Mono.LayoutMap (List Mono.CtorShape)
    }


{-| Returns the graph with every spec unreachable over `edges` from the roots
removed, and the kept entries transformed by `closer`. SpecIds are not
renumbered.
-}
pruneUnreachableWith : Array (Maybe (List Int)) -> Closer -> Mono.MonoGraph -> Mono.MonoGraph
pruneUnreachableWith edges closer (Mono.MonoGraph record) =
    let
        live : BitSet
        live =
            reachableFromMain edges (Mono.MonoGraph record)
    in
    rebuild live edges closer (Mono.MonoGraph record)


{-| Returns the graph with every spec unreachable from the roots removed, for
use after inlining, which can leave a spec with no remaining reference.

The edges are collected afresh from the current bodies
(`Compiler.IR.Mono.Traverse.collectSpecEdges`), not taken from
`callEdges`, which may be empty or stale once bodies have been rewritten. No
type is closed, and `ctorShapes` is kept as it is, so it can hold entries for types
that no remaining node uses. The result's `callEdges` holds only the edges that
`restrictToSccEdges` keeps.

`alsoNeeds` gives, for a spec, those that a later pass will make it refer to although it
does not yet: the homes of the lambdas it calls (`Compiler.MonoOpt.AbiCloning.calledHomes`).

-}
pruneAfterInline : (Mono.SpecId -> List Mono.SpecId) -> Mono.MonoGraph -> Mono.MonoGraph
pruneAfterInline alsoNeeds ((Mono.MonoGraph record) as graph) =
    case
        pruneUnreachableWith
            (Traverse.collectSpecEdges record.nodes
                |> Array.indexedMap (\specId edges -> Maybe.map (\es -> alsoNeeds specId ++ es) edges)
            )
            { node = identity
            , tipe = identity
            , hasResidual = always False
            , mayHaveVariables = always False
            , ctorShapes = identity
            }
            graph
    of
        Mono.MonoGraph pruned ->
            Mono.MonoGraph { pruned | callEdges = restrictToSccEdges pruned.callEdges }


{-| Does what `pruneAfterInline` does for a graph that has the nodes of a part of the program. The references of the build's own specializations (`isOwn`)
are collected from their bodies. `others` has those of all other specializations of the whole program, by SpecId, and `Nothing` for one that the program has not.

What `others` gives may be the references of the final program, with those that a later pass makes. Such a reference only leads to a specialization that the
final program has, so the same specializations are live.

-}
pruneBeside : (Mono.SpecId -> Bool) -> Array (Maybe (List Mono.SpecId)) -> (Mono.SpecId -> List Mono.SpecId) -> Mono.MonoGraph -> Mono.MonoGraph
pruneBeside isOwn others alsoNeeds ((Mono.MonoGraph record) as graph) =
    let
        own : Array (Maybe (List Mono.SpecId))
        own =
            Traverse.collectSpecEdges record.nodes

        edges : Array (Maybe (List Mono.SpecId))
        edges =
            Array.initialize record.registry.nextId
                (\specId ->
                    if isOwn specId then
                        Array.get specId own |> Maybe.andThen identity |> Maybe.map (\es -> alsoNeeds specId ++ es)

                    else
                        Array.get specId others |> Maybe.andThen identity
                )
    in
    case
        pruneUnreachableWith edges
            { node = identity
            , tipe = identity
            , hasResidual = always False
            , mayHaveVariables = always False
            , ctorShapes = identity
            }
            graph
    of
        Mono.MonoGraph pruned ->
            Mono.MonoGraph { pruned | callEdges = restrictToSccEdges pruned.callEdges }


{-| Returns `edges` with only the edges whose two ends lie in the same strongly
connected component, self-loops included. Each row keeps its order and its
`Nothing` or `Just`, and a target outside the array's range is dropped.

Every edge of a cycle lies inside one component, so the restricted edges have
the same cycles as the full ones, and so does any subgraph induced from them on
a subset of the specs. What is lost is the edges between components.

-}
restrictToSccEdges : Array (Maybe (List Int)) -> Array (Maybe (List Int))
restrictToSccEdges edges =
    let
        n =
            Array.length edges

        inRange t =
            t >= 0 && t < n

        fwd : Array (List Int)
        fwd =
            Array.map (\entry -> List.filter inRange (Maybe.withDefault [] entry)) edges

        trans : Array (List Int)
        trans =
            Array.foldl
                (\targets ( src, acc ) ->
                    ( src + 1
                    , List.foldl
                        -- `t` is in range (`fwd` keeps only those), so the get always hits.
                        (\t a -> Array.set t (src :: Maybe.withDefault [] (Array.get t a)) a)
                        acc
                        targets
                    )
                )
                ( 0, Array.repeat n [] )
                fwd
                |> Tuple.second

        selfLoops : BitSet
        selfLoops =
            Array.foldl
                (\targets ( src, acc ) ->
                    ( src + 1
                    , if List.member src targets then
                        BitSet.insert src acc

                      else
                        acc
                    )
                )
                ( 0, BitSet.emptyWithSize n )
                fwd
                |> Tuple.second

        component : Array Int
        component =
            List.foldl
                (\scc ( nextComp, acc ) ->
                    case scc of
                        Graph.AcyclicSCC v ->
                            ( nextComp + 1, Array.set v nextComp acc )

                        Graph.CyclicSCC v vs ->
                            ( nextComp + 1, List.foldl (\u a -> Array.set u nextComp a) acc (v :: vs) )
                )
                ( 0, Array.repeat n -1 )
                (Graph.stronglyConnCompInt { fwd = fwd, trans = trans, selfLoops = selfLoops, size = n })
                |> Tuple.second

        compOf v =
            Maybe.withDefault -1 (Array.get v component)
    in
    Array.indexedMap
        (\src entry ->
            case entry of
                Just targets ->
                    let
                        c =
                            compOf src
                    in
                    Just (List.filter (\t -> inRange t && compOf t == c) targets)

                Nothing ->
                    Nothing
        )
        edges


{-| Returns the graph with every spec unreachable from the roots over its
`callEdges` removed, and the kept entries closed (`pruneTo`). `parts` holds the part of
each node of the graph, from which the custom types are taken.
-}
pruneUnreachableSpecs : State.MVarEnv -> TypeEnv.GlobalTypeEnv -> Array (Maybe Contribution.Part) -> Mono.MonoGraph -> Mono.MonoGraph
pruneUnreachableSpecs mvarEnv globalTypeEnv parts graph =
    let
        live : BitSet
        live =
            liveSpecs graph

        addPart : Maybe Contribution.Part -> ( Int, Analysis.CustomTypes ) -> ( Int, Analysis.CustomTypes )
        addPart entry ( specId, acc ) =
            ( specId + 1
            , case entry of
                Just part ->
                    if BitSet.member specId live then
                        addCustomTypes mvarEnv part acc

                    else
                        acc

                Nothing ->
                    acc
            )
    in
    pruneTo mvarEnv
        globalTypeEnv
        { live = live
        , mayHaveVariables = always True
        , customTypes = Tuple.second (Array.foldl addPart ( 0, Analysis.noCustomTypes ) parts)
        }
        graph


{-| Returns the specs that the roots reach over the graph's `callEdges`, the roots
included.
-}
liveSpecs : Mono.MonoGraph -> BitSet
liveSpecs ((Mono.MonoGraph record) as graph) =
    reachableFromMain record.callEdges graph


{-| Adds the custom types that a spec's part names. Its `customs` are closed first, as
its node is, and its `printed` types are not, so the layout keys and field types agree
with the types in the closed node.
-}
addCustomTypes : State.MVarEnv -> Contribution.Part -> Analysis.CustomTypes -> Analysis.CustomTypes
addCustomTypes mvarEnv part acc =
    let
        isNum : TypeIds.MVarId -> Bool
        isNum mvarId =
            State.isNumberVar mvarId mvarEnv

        addClosed : Mono.MonoType -> Analysis.CustomTypes -> Analysis.CustomTypes
        addClosed t acc1 =
            Analysis.collectCustomTypesFromMonoType
                (if Mono.typeHasResidualNumber isNum t then
                    Mono.resolveNumberType isNum t

                 else
                    t
                )
                acc1
    in
    List.foldl Analysis.collectCustomTypesFromMonoType
        (List.foldl addClosed acc part.customs)
        part.printed


{-| What a prune is told of the graph's specs.

`live` are the specs to keep (`liveSpecs`), and `customTypes` what `addCustomTypes`
gives for them. `mayHaveVariables` is false only for a spec with no type variable in its
node and its type, so that neither needs to be looked at.

-}
type alias Kept =
    { live : BitSet
    , mayHaveVariables : Mono.SpecId -> Bool
    , customTypes : Analysis.CustomTypes
    }


{-| Returns a type as `pruneTo` has it in the registry of the graph.
-}
closedType : State.MVarEnv -> Mono.MonoType -> Mono.MonoType
closedType mvarEnv t =
    let
        isNum : TypeIds.MVarId -> Bool
        isNum mvarId =
            State.isNumberVar mvarId mvarEnv
    in
    if Mono.typeHasResidualNumber isNum t then
        Mono.resolveNumberType isNum t

    else
        t


{-| Returns the graph with only the live specs, closed.

Closing replaces every `MVar _ CNumber`, and every variable `mvarEnv` marks as
a number, with `MInt`. It covers each kept `reverseMapping` type and the types in each
kept node that `Compiler.IR.Mono.Traverse.mapNodeTypes` maps, which leaves out a call's
`printType` and `callbackStamp`. `ctorShapes` is computed from the custom types of the
live specs and of the port and flags types.

No node decides anything here, it is only rewritten: a spec whose node is missing keeps
its place.

-}
pruneTo : State.MVarEnv -> TypeEnv.GlobalTypeEnv -> Kept -> Mono.MonoGraph -> Mono.MonoGraph
pruneTo mvarEnv globalTypeEnv kept ((Mono.MonoGraph record) as graph) =
    let
        isNum mvarId =
            State.isNumberVar mvarId mvarEnv

        -- Written with their parameter so that they are not partial applications called indirectly per type.
        closeType : Mono.MonoType -> Mono.MonoType
        closeType t =
            Mono.resolveNumberType isNum t

        hasResidualType : Mono.MonoType -> Bool
        hasResidualType t =
            Mono.typeHasResidualNumber isNum t

        -- `resolveNumberType` rewrites exactly the positions `typeHasResidualNumber` flags, and
        -- `mapNodeTypes` walks the positions `anyNodeType` checks, so none is left there.
        closeNode : Mono.MonoNode -> Mono.MonoNode
        closeNode node =
            if Traverse.anyNodeType hasResidualType node then
                Traverse.mapNodeTypes closeType node

            else
                node

        -- Port payloads and host flags have no type variables, so they need no closing.
        customTypes : Analysis.CustomTypes
        customTypes =
            List.foldl Analysis.collectCustomTypesFromMonoType kept.customTypes (runtimeRootTypes record)
    in
    rebuild kept.live
        record.callEdges
        { node = closeNode
        , tipe = closeType
        , hasResidual = hasResidualType
        , mayHaveVariables = kept.mayHaveVariables
        , ctorShapes = \_ -> Analysis.computeCtorShapes globalTypeEnv customTypes
        }
        graph


{-| Returns the graph keeping only the specs in `live`, with kept entries
transformed by `closer`.

Dead slots of `nodes`, `edges` (which becomes `callEdges`) and the registry's
`reverseMapping` become `Nothing`. The registry's `mapping` and `countByGlobal`
are emptied, not filtered, so a spec can no longer be looked up by its key.
`ctorShapes` is what `closer` makes of it. The rest of the graph is carried unchanged.

-}
rebuild : BitSet -> Array (Maybe (List Int)) -> Closer -> Mono.MonoGraph -> Mono.MonoGraph
rebuild live edges closer (Mono.MonoGraph record) =
    let
        closeNode =
            closer.node

        closeType =
            closer.tipe

        hasResidualType =
            closer.hasResidual

        nodes1 : Array (Maybe Mono.MonoNode)
        nodes1 =
            Array.indexedMap
                (\specId entry ->
                    if not (BitSet.member specId live) then
                        Nothing

                    else if closer.mayHaveVariables specId then
                        Maybe.map closeNode entry

                    else
                        entry
                )
                record.nodes

        callEdges1 : Array (Maybe (List Int))
        callEdges1 =
            Array.indexedMap
                (\specId entry ->
                    if BitSet.member specId live then
                        entry

                    else
                        Nothing
                )
                edges

        oldReg =
            record.registry

        reverseMapping1 : Array (Maybe ( Mono.Global, Mono.MonoType ))
        reverseMapping1 =
            Array.indexedMap
                (\i entry ->
                    if not (BitSet.member i live) then
                        Nothing

                    else if closer.mayHaveVariables i then
                        Maybe.map
                            (\pair ->
                                let
                                    ( g, mt ) =
                                        pair
                                in
                                if hasResidualType mt then
                                    ( g, closeType mt )

                                else
                                    pair
                            )
                            entry

                    else
                        entry
                )
                oldReg.reverseMapping

        registry1 : Mono.SpecializationRegistry
        registry1 =
            { nextId = oldReg.nextId
            , mapping = Mono.specKeyMapEmpty
            , reverseMapping = reverseMapping1
            , countByGlobal = Kv.empty
            , symbols = oldReg.symbols
            , unfiled =
                Array.indexedMap
                    (\specId entry ->
                        if BitSet.member specId live then
                            entry

                        else
                            Nothing
                    )
                    oldReg.unfiled
            , lambdaPlaces = oldReg.lambdaPlaces
            , unitModules = oldReg.unitModules
            }

        ctorShapes1 : Mono.LayoutMap (List Mono.CtorShape)
        ctorShapes1 =
            closer.ctorShapes record.ctorShapes
    in
    Mono.MonoGraph
        { nodes = nodes1
        , main = record.main
        , registry = registry1
        , ctorShapes = ctorShapes1
        , nextLambdaIndex = record.nextLambdaIndex
        , callEdges = callEdges1

        -- Bits of pruned specs are left set; no node remains to read them.
        , specHasEffects = record.specHasEffects
        , specValueUsed = record.specValueUsed
        , ports = record.ports
        , flagsDecoder = record.flagsDecoder
        , flagsType = record.flagsType
        , lssMemberOrigins = record.lssMemberOrigins
        , lssMemberKinds = record.lssMemberKinds
        , lssBlockedMembers = record.lssBlockedMembers
        , lssMemberHashes = record.lssMemberHashes
        , nameCensus = record.nameCensus
        , listCallbacks = record.listCallbacks
        , memberHomes = record.memberHomes
        , lambdaFacts = record.lambdaFacts
        , loaded = record.loaded
        , repr = record.repr
        }
