module Compiler.MonoOpt.InlineRun exposing
    ( optimize
    , Tables, tablesOf, contextOf
    , copyableBodies, recursiveSpecs, recursiveBeside, unmatchedBareNames
    , View, viewsOf, aloneCounts
    )

{-| Runs the post-monomorphization inliner over a whole program. `Compiler.MonoOpt.InlineSimplify` rewrites
one specialization; this module makes the tables it reads about the others, and gives it each node in turn.

It is a whole-program step: it reads the graph directly, and it says of its tables that they hold every
specialization (`Compiler.IR.Mono.Reads.fromAll`).

What each table is made from:

  - The summaries: each node alone (`InlineSimplify.summaryOf`).
  - The recursive specializations: the call edges of the whole program.
  - The names: the registry.

With `arityRaise` on, a pre-pass first raises some nodes, and which ones may depend on all calls of
the program.

@docs optimize
@docs Tables, tablesOf, contextOf
@docs copyableBodies, recursiveSpecs, recursiveBeside, unmatchedBareNames
@docs View, viewsOf, aloneCounts

-}

import Array exposing (Array)
import Compiler.Config as Config
import Compiler.Core.Name exposing (Name)
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Facts.GivenRows as GivenRows
import Compiler.IR.Mono as Mono exposing (MonoExpr(..), MonoGraph(..), MonoNode(..), SpecId)
import Compiler.IR.Mono.Loaded exposing (Loaded)
import Compiler.IR.Mono.Reads as Reads
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.MonoOpt.InlineCensus as InlineCensus
import Compiler.MonoOpt.InlineSimplify as InlineSimplify
import Data.BitSet as BitSet exposing (BitSet)
import Data.Graph as Graph
import Dict exposing (Dict)
import Set


{-| Returns `graph` with the body of every specialization rewritten under
`inlineConfig`, and the counts of what was done.

Each `MonoDefine`, `MonoTailFunc` and port node is rewritten on its own, in
rounds of rewriting and `let` simplification, until a round leaves its body
unchanged (`==`) or `postMonoFixpointIterations` rounds have run. Other nodes
are kept as they are.

With `arityRaise` on, some staged specializations are raised first
(`raiseStagedSpecs`), and then the lambda-set annotations of the types that
`Traverse.mapNodeTypes` reaches in the nodes are widened to ⊤
(`Mono.widenSets`), because raising removes closures that annotations elsewhere
can still name.

The result's `callEdges`, `specHasEffects`, `specValueUsed`, `listCallbacks` and
`lambdaFacts` are empty. Its `nextLambdaIndex` is past every lambda id given to a
copied closure. Every other field of the graph is passed through.

What the inliner reads of other specializations is taken from the rows, if there are any.

-}
optimize : Maybe GivenRows.Rows -> Config.InlineConfig -> MonoGraph -> ( MonoGraph, InlineSimplify.Metrics )
optimize rows inlineConfig graph =
    let
        (MonoGraph { nodes, loaded, main, registry, ctorShapes, nextLambdaIndex, callEdges, ports, flagsDecoder, flagsType, lssMemberOrigins, lssMemberKinds, lssBlockedMembers, lssMemberHashes, nameCensus, repr }) =
            graph

        ( raisedNodes, raiseCounters ) =
            if inlineConfig.arityRaise then
                let
                    allowSpec =
                        if inlineConfig.raiseAppliedShareMin <= 0 then
                            \_ -> True

                        else
                            raiseAllowedBySites inlineConfig.raiseAppliedShareMin
                                (InlineCensus.fnResultSiteCensus nodes)
                in
                raiseStagedSpecs allowSpec (raiseTag registry) nodes

            else
                ( nodes, ( 0, 0 ) )

        rNodes =
            if inlineConfig.arityRaise then
                -- Raising removes inner closures that annotations on other
                -- types can still name as lambda-set members.
                Array.map
                    (Maybe.map (Traverse.mapNodeTypes Mono.widenSets))
                    raisedNodes

            else
                raisedNodes

        ctx : InlineSimplify.RewriteCtx
        ctx =
            contextOf inlineConfig
                graph
                (if GivenRows.isMixed rows then
                    -- Which specializations are recursive is found from the calls of all of them: those of the build's own
                    -- as they are now, and those of the others as the rows have them, which are there for the whole program.
                    { summaries = GivenRows.tableOf (Reads.loadedOf graph) "inline summary" (\() -> summariesOf inlineConfig rNodes) .summaries rows
                    , recursive = Reads.setFromAll (Reads.tablesOf graph) "recursive" (recursiveBeside rows rNodes callEdges)
                    , names = Reads.fromRegistry registry "name" registry.reverseMapping
                    }

                 else
                    tablesFrom (Reads.loadedOf graph)
                        (GivenRows.orElse (\() -> summariesOf inlineConfig rNodes) .summaries rows)
                        rNodes
                        (GivenRows.orElse (\() -> callEdges) .calls rows)
                        registry
                )

        -- A list, so that the part of the input already folded over can be
        -- freed while the output is built.
        nodesList =
            Array.toList rNodes
    in
    -- A separate function, so that the input array is out of scope while the
    -- nodes are rewritten.
    optimizeNodes nodesList loaded ctx main registry ctorShapes ports flagsDecoder flagsType lssMemberOrigins lssMemberKinds lssBlockedMembers ( lssMemberHashes, nameCensus ) repr
        |> Tuple.mapSecond
            (\m ->
                { m
                    | loopifiable =
                        if GivenRows.isMixed rows then
                            -- A count for the report of a build of the whole program.
                            m.loopifiable

                        else
                            Reads.countAll ctx.loopifiables
                    , arityRaised = Tuple.first raiseCounters
                    , arityRaiseSkipped = Tuple.second raiseCounters
                }
            )


{-| Returns the graph built from `nodesList`, each node rewritten under `ctx`,
and the passed-through fields, with the metrics of the context after the last
node. Node order, and so every `SpecId`, is kept.
-}
optimizeNodes :
    List (Maybe MonoNode)
    -> Loaded
    -> InlineSimplify.RewriteCtx
    -> Mono.MainInfo
    -> Mono.SpecializationRegistry
    -> Mono.LayoutMap (List Mono.CtorShape)
    -> List Mono.PortRegistration
    -> Maybe Mono.SpecId
    -> Maybe Mono.MonoType
    -> Dict Int Mono.MemberOrigin
    -> Dict Int String
    -> Dict Int ()
    -> ( Dict Int Int, Dict String Int )
    -> Mono.ReprInfo
    -> ( MonoGraph, InlineSimplify.Metrics )
optimizeNodes nodesList loaded ctx main registry ctorShapes ports flagsDecoder flagsType lssMemberOrigins lssMemberKinds lssBlockedMembers ( lssMemberHashes, nameCensus ) repr =
    let
        -- A node for which something was not loaded stays as it was, with the context from before it.
        ( ( optimizedNodesList, missing ), finalCtx, _ ) =
            List.foldl
                (\maybeNode ( ( accList, missed ), accCtx, specId ) ->
                    case maybeNode of
                        Nothing ->
                            ( ( Nothing :: accList, missed ), accCtx, specId + 1 )

                        Just node ->
                            case Reads.settledWith loaded (InlineSimplify.optimizeNode specId node accCtx) of
                                Ok ( optimizedNode, newCtx ) ->
                                    ( ( Just optimizedNode :: accList, missed ), newCtx, specId + 1 )

                                Err more ->
                                    ( ( maybeNode :: accList, more ++ missed ), accCtx, specId + 1 )
                )
                ( ( [], [] ), ctx, 0 )
                nodesList

        optimizedNodes =
            Array.fromList (List.reverse optimizedNodesList)

        metrics =
            finalCtx.metrics
    in
    ( Reads.withMissed missing <|
        MonoGraph
            { nodes = optimizedNodes
            , main = main
            , registry = registry
            , ctorShapes = ctorShapes
            , nextLambdaIndex = finalCtx.lambdaCounter
            , callEdges = Array.empty
            , specHasEffects = BitSet.empty
            , specValueUsed = BitSet.empty
            , ports = ports
            , flagsDecoder = flagsDecoder
            , flagsType = flagsType
            , lssMemberOrigins = lssMemberOrigins
            , lssMemberKinds = lssMemberKinds
            , lssBlockedMembers = lssBlockedMembers
            , lssMemberHashes = lssMemberHashes
            , nameCensus = nameCensus
            , listCallbacks = Dict.empty
            , memberHomes = Dict.empty
            , lambdaFacts = Mono.noLambdaFacts
            , loaded = loaded
            , repr = repr
            }
    , metrics
    )


{-| What the inliner reads of other specializations: their summaries, which are recursive, and the
registry's row of each.
-}
type alias Tables =
    { summaries : Reads.SpecTable InlineSimplify.Summary
    , recursive : Reads.SpecSet
    , names : Reads.SpecTable ( Mono.Global, Mono.MonoType )
    }


{-| Returns the tables of a graph, of which `loaded` is loaded.
-}
tablesOf : Reads.Loaded -> Config.InlineConfig -> MonoGraph -> Tables
tablesOf loaded inlineConfig (MonoGraph g) =
    tablesFrom loaded (summariesOf inlineConfig g.nodes) g.nodes g.callEdges g.registry


summariesOf : Config.InlineConfig -> Array (Maybe MonoNode) -> Array (Maybe InlineSimplify.Summary)
summariesOf inlineConfig =
    Array.indexedMap (\specId -> Maybe.map (InlineSimplify.summaryOf inlineConfig specId))


{-| Returns the tables of the program with these summaries, nodes, call edges and registry. Which specializations are recursive is found from
the calls of all of them.
-}
tablesFrom : Reads.Loaded -> Array (Maybe InlineSimplify.Summary) -> Array (Maybe MonoNode) -> Array (Maybe (List SpecId)) -> Mono.SpecializationRegistry -> Tables
tablesFrom loaded summaries nodes callEdges registry =
    { summaries = Reads.fromAll loaded "inline summary" summaries
    , recursive = Reads.setFromAll (Reads.wholeOnly loaded) "recursive" (recursiveSpecs nodes callEdges)
    , names = Reads.fromRegistry registry "name" registry.reverseMapping
    }


{-| Returns the context to start rewriting nodes of a graph with, where others are read from `tables`.
-}
contextOf : Config.InlineConfig -> MonoGraph -> Tables -> InlineSimplify.RewriteCtx
contextOf inlineConfig (MonoGraph g) tables =
    InlineSimplify.startCtx inlineConfig (rootPackageOf g.registry g.main) tables g.nextLambdaIndex


{-| What the rewrite of another specialization can read of one: its body if it is `copied`,
and what `rest` writes, which holds all else.
-}
type alias View =
    { copied : Bool
    , rest : String
    }


{-| Returns the views of the specializations of a graph, by `SpecId`, as `optimize` with
`inlineConfig` and `arityRaise` off would see them.
-}
viewsOf : Config.InlineConfig -> MonoGraph -> Reads.SpecTable View
viewsOf inlineConfig ((MonoGraph g) as graph) =
    let
        ctx : InlineSimplify.RewriteCtx
        ctx =
            contextOf inlineConfig graph (tablesOf (Reads.loadedOf graph) inlineConfig graph)

        -- `none` stands for `Absent`.
        text : (a -> String) -> String -> Reads.Read a -> Reads.Read String
        text shown none answer =
            case answer of
                Reads.Known a ->
                    Reads.Known (shown a)

                Reads.Absent ->
                    Reads.Known none

                Reads.NotLoaded miss ->
                    Reads.NotLoaded miss

        both : (a -> b -> c) -> Reads.Read a -> Reads.Read b -> Reads.Read c
        both f first second =
            case first of
                Reads.Known a ->
                    case second of
                        Reads.Known b ->
                            Reads.Known (f a b)

                        Reads.Absent ->
                            Reads.Absent

                        Reads.NotLoaded miss ->
                            Reads.NotLoaded miss

                Reads.Absent ->
                    Reads.Absent

                Reads.NotLoaded miss ->
                    Reads.NotLoaded miss

        candidateText : ( a, b, ( Bool, c ) ) -> String
        candidateText ( _, _, ( exactOnly, _ ) ) =
            if exactOnly then
                "exact"

            else
                "any"

        viewOf : SpecId -> MonoNode -> Reads.Read View
        viewOf specId node =
            both
                (\( candidate, loop ) arity ->
                    { copied = candidate /= "none" || loop /= "-"
                    , rest = String.join " " [ candidate, loop, arity, constructorText node ]
                    }
                )
                (both Tuple.pair
                    (text candidateText "none" (Reads.ofSpec specId ctx.inlineCandidates))
                    (text (\_ -> "loop") "-" (Reads.ofSpec specId ctx.loopifiables))
                )
                (text String.fromInt "-" (Reads.ofSpec specId ctx.specArities))
    in
    Reads.derive viewOf (Reads.fromAll (Reads.loadedOf (Mono.MonoGraph g)) "inline view" g.nodes)


{-| Returns the constructor a node is, with its number of fields if it can have any, or `-`.
-}
constructorText : MonoNode -> String
constructorText node =
    case node of
        MonoCtor _ shape _ ->
            shape.name ++ " " ++ String.fromInt (List.length shape.fieldTypes)

        MonoEnum _ name _ _ ->
            name

        _ ->
            "-"


{-| Checks what the rewrite of a specialization depends on. `before` is a graph,
`after` what `optimize` made of it, and `metrics` its metrics, made with `report` on.

Besides the specialization's own node it should be the bodies copied into it
(`Metrics.copies`), and the summaries, without their bodies unless those are bare
kernel references, of the specializations that it or a copied body references, or that those are aliases of. So each
specialization is rewritten again in a context that has no more than that for a
sixty-fourth of the program, itself included, and with its fresh lambda ids
numbered anew. Everything else is not loaded there (`Reads.loadedOnly`). The result must be the node in
`after`, but for the lambda ids, and nothing may have been asked for that is not loaded.

`lcTableInlined` counts the specializations compared, and `lcTableInlinedBad` those
that differ. With `arityRaise` on nothing is checked, since that changes the
nodes first.

-}
aloneCounts : Config.InlineConfig -> MonoGraph -> MonoGraph -> InlineSimplify.Metrics -> List ( String, Int )
aloneCounts inlineConfig ((MonoGraph before) as graph) (MonoGraph after) metrics =
    if inlineConfig.arityRaise then
        []

    else
        let
            groups : Int
            groups =
                64

            tables : Tables
            tables =
                tablesOf (Reads.loadedOf graph) inlineConfig graph

            copied : Dict SpecId (List SpecId)
            copied =
                Dict.foldl (\( into, from ) () acc -> Dict.insert into (from :: Maybe.withDefault [] (Dict.get into acc)) acc) Dict.empty metrics.copies

            referencesOf : SpecId -> List SpecId
            referencesOf specId =
                Array.get specId before.nodes |> Maybe.andThen identity |> Maybe.map Traverse.specEdgesOfNode |> Maybe.withDefault []

            withAliased : Int -> SpecId -> BitSet -> BitSet
            withAliased fuel specId acc =
                case ( fuel > 0, Array.get specId before.nodes |> Maybe.andThen identity |> Maybe.map InlineSimplify.arityOf ) of
                    ( True, Just (InlineSimplify.AliasOf target) ) ->
                        withAliased (fuel - 1) target (BitSet.insertGrowing specId acc)

                    _ ->
                        BitSet.insertGrowing specId acc

            members : Int -> List ( SpecId, MonoNode )
            members group =
                Array.foldl
                    (\maybeNode ( acc, specId ) ->
                        case ( modBy groups specId == group, maybeNode ) of
                            ( True, Just node ) ->
                                ( ( specId, node ) :: acc, specId + 1 )

                            _ ->
                                ( acc, specId + 1 )
                    )
                    ( [], 0 )
                    before.nodes
                    |> Tuple.first

            -- A body that is a bare kernel reference decides whether a call is inlined.
            kernelOnly : MonoExpr -> MonoExpr
            kernelOnly body =
                case body of
                    MonoVarKernel _ _ _ _ _ ->
                        body

                    _ ->
                        MonoUnit

            withoutBody : InlineSimplify.Summary -> InlineSimplify.Summary
            withoutBody summary =
                { summary
                    | inline = Maybe.map (\found -> { found | body = kernelOnly found.body }) summary.inline
                    , loopify = Maybe.map (\info -> { info | body = MonoUnit }) summary.loopify
                }

            differing : Int -> ( Int, Int ) -> ( Int, Int )
            differing group counts =
                let
                    here : List ( SpecId, MonoNode )
                    here =
                        members group

                    copies : List SpecId
                    copies =
                        List.concatMap (\( specId, _ ) -> Dict.get specId copied |> Maybe.withDefault []) here

                    withBody : BitSet
                    withBody =
                        List.foldl BitSet.insertGrowing BitSet.empty copies

                    named : BitSet
                    named =
                        List.foldl (\specId acc -> List.foldl (withAliased 5) acc (referencesOf specId))
                            BitSet.empty
                            (copies ++ List.map Tuple.first here)

                    shown : SpecId -> InlineSimplify.Summary -> InlineSimplify.Summary
                    shown specId summary =
                        if BitSet.member specId withBody then
                            summary

                        else
                            withoutBody summary

                    ctx : InlineSimplify.RewriteCtx
                    ctx =
                        contextOf inlineConfig
                            graph
                            { tables | summaries = Reads.loadedOnly (List.foldl BitSet.insertGrowing named copies) (Reads.derive (\specId summary -> Reads.Known (shown specId summary)) tables.summaries) }

                    compareOne : ( SpecId, MonoNode ) -> ( Int, Int ) -> ( Int, Int )
                    compareOne ( specId, node ) ( total, bad ) =
                        let
                            isSame : Bool
                            isSame =
                                case Reads.outcome (InlineSimplify.optimizeNode specId node ctx) of
                                    Reads.Whole ( again, _ ) ->
                                        Just (withoutLambdaIds again) == (Array.get specId after.nodes |> Maybe.andThen identity |> Maybe.map withoutLambdaIds)

                                    Reads.ToLoad missing ->
                                        List.isEmpty missing
                        in
                        if isSame then
                            ( total + 1, bad )

                        else
                            ( total + 1, bad + 1 )
                in
                List.foldl compareOne counts here

            ( checked, different ) =
                List.foldl differing ( 0, 0 ) (List.range 0 (groups - 1))
        in
        [ ( "lcTableInlined", checked ), ( "lcTableInlinedBad", different ) ]


{-| Returns `node` with every closure in it given the lambda id 0 of its module.
-}
withoutLambdaIds : MonoNode -> MonoNode
withoutLambdaIds node =
    let
        clear : MonoExpr -> MonoExpr
        clear =
            Traverse.mapExpr
                (\expr ->
                    case expr of
                        MonoClosure info body tipe ->
                            case info.lambdaId of
                                Mono.AnonymousLambda home _ ->
                                    Just (MonoClosure { info | lambdaId = Mono.AnonymousLambda home 0 } body tipe)

                        _ ->
                            Nothing
                )
    in
    case node of
        MonoDefine expr tipe ->
            MonoDefine (clear expr) tipe

        MonoTailFunc params expr tipe ->
            MonoTailFunc params (clear expr) tipe

        MonoPortIncoming expr tipe ->
            MonoPortIncoming (clear expr) tipe

        MonoPortOutgoing expr tipe ->
            MonoPortOutgoing (clear expr) tipe

        _ ->
            node


{-| Returns `nodes` with the specializations that are raised replaced by their
raised forms (`raiseOne`), and the counts of specializations raised and of
those refused.

A specialization with a raisable shape is refused, and left as it is, when
`allowSpec` refuses it or when its raised closure would have more parameters
plus captures than `HeapLimits.maxStageArity` allows. The order of `nodes`, and
so every `SpecId`, is unchanged.

-}
raiseStagedSpecs : (Int -> Bool) -> (Int -> String) -> Array (Maybe MonoNode) -> ( Array (Maybe MonoNode), ( Int, Int ) )
raiseStagedSpecs allowSpec specTag nodes =
    Array.foldl
        (\maybeNode ( acc, specId, ( nRaised, nSkipped ) ) ->
            case maybeNode of
                Just (MonoDefine (MonoClosure info body cty) defTy) ->
                    case InlineSimplify.raiseOne (specTag specId) info body cty defTy of
                        Just raised ->
                            if allowSpec specId && not (InlineSimplify.raisedExceedsStageArity raised) then
                                ( Array.push (Just raised) acc, specId + 1, ( nRaised + 1, nSkipped ) )

                            else
                                ( Array.push maybeNode acc, specId + 1, ( nRaised, nSkipped + 1 ) )

                        Nothing ->
                            ( Array.push maybeNode acc, specId + 1, ( nRaised, nSkipped ) )

                _ ->
                    ( Array.push maybeNode acc, specId + 1, ( nRaised, nSkipped ) )
        )
        ( Array.empty, 0, ( 0, 0 ) )
        nodes
        |> (\( acc, _, counters ) -> ( acc, counters ))


{-| Returns the tag of specialization `specId` in the names of the parameters
arity raising adds (`raiseOne`): what follows the last `_$_` of its symbol
(`StableNames.symbolOf`), or the whole symbol, sanitized, when it has none.
-}
raiseTag : Mono.SpecializationRegistry -> Int -> String
raiseTag registry specId =
    let
        sym =
            StableNames.symbolOf registry specId
    in
    case List.reverse (String.split "_$_" sym) of
        last :: _ :: _ ->
            last

        _ ->
            StableNames.sanitizeName sym


{-| Returns whether specialization `specId` has enough applied calls in
`census` to be raised: at least one `fnres-applied` call, and `fnres-applied`
at least `minPercent` percent of its counted calls. A specialization with no
entry in `census` is refused.
-}
raiseAllowedBySites : Int -> Dict Int (Dict String Int) -> Int -> Bool
raiseAllowedBySites minPercent census specId =
    case Dict.get specId census of
        Nothing ->
            False

        Just buckets ->
            let
                applied =
                    Maybe.withDefault 0 (Dict.get "fnres-applied" buckets)

                total =
                    Dict.foldl (\_ n s -> s + n) 0 buckets
            in
            applied > 0 && applied * 100 >= total * minPercent


{-| Returns the package (`author/project`) of the program's `main`, the package a
bare whitelist or blacklist name means: `author/project` for an application.
-}
rootPackageOf : Mono.SpecializationRegistry -> Mono.MainInfo -> String
rootPackageOf registry (Mono.StaticMain mainId) =
    case Array.get mainId registry.reverseMapping |> Maybe.andThen identity of
        Just ( Mono.Global (ModuleName.Canonical ( author, project ) _) _, _ ) ->
            author ++ "/" ++ project

        _ ->
            "author/project"


{-| Returns a warning for each bare `inline.whitelist` or `inline.blacklist` name
in `inlineConfig` that names no specialization of the program's own package but
names one of another package in the graph, suggesting the qualified form. A
bare name means the program's own package only, so such an entry matches
nothing in the graph.
-}
unmatchedBareNames : Config.InlineConfig -> MonoGraph -> List String
unmatchedBareNames inlineConfig (MonoGraph { main, registry }) =
    let
        root =
            rootPackageOf registry main

        -- every ( package, Module, name ) the graph has a specialization of
        known =
            Array.foldl
                (\entry acc ->
                    case entry of
                        Just ( Mono.Global (ModuleName.Canonical ( author, project ) moduleName) name, _ ) ->
                            Set.insert ( author ++ "/" ++ project, moduleName, name ) acc

                        _ ->
                            acc
                )
                Set.empty
                registry.reverseMapping

        otherPackages moduleName name =
            Set.foldl
                (\( pkg, m, n ) acc ->
                    if m == moduleName && n == name && pkg /= root then
                        pkg :: acc

                    else
                        acc
                )
                []
                known
    in
    List.filterMap
        (\entry ->
            case Config.parseInlineName entry of
                Just { package, moduleName, name } ->
                    if package == Nothing && not (Set.member ( root, moduleName, name ) known) then
                        case otherPackages moduleName name of
                            pkg :: _ ->
                                Just ("inline: \"" ++ entry ++ "\" names no definition of this program; did you mean \"" ++ pkg ++ ":" ++ entry ++ "\"?")

                            [] ->
                                Nothing

                    else
                        Nothing

                Nothing ->
                    Nothing
        )
        (inlineConfig.whitelist ++ inlineConfig.blacklist)


{-| Returns the parameters and body of each specialization that is copyable and not recursive, by `SpecId`. `bodies` has an entry for each
node, with the parameters and the body if it is copyable (`isCopyable`), and decides with the graph's `callEdges` alone which
specializations these are.

A specialization is recursive when it lies on a cycle of `callEdges`, a self-edge
included. When `callEdges` is empty, as `optimize` leaves it, none is.

-}
copyableBodies : Array (Maybe (Maybe ( List ( Name, Mono.MonoType ), MonoExpr ))) -> MonoGraph -> Dict SpecId ( List ( Name, Mono.MonoType ), MonoExpr )
copyableBodies bodies (MonoGraph { callEdges }) =
    let
        isRecursive : BitSet
        isRecursive =
            recursiveSpecs bodies callEdges
    in
    Array.foldl
        (\maybeBody ( specId, acc ) ->
            ( specId + 1
            , case maybeBody of
                Just (Just body) ->
                    if BitSet.member specId isRecursive then
                        acc

                    else
                        Dict.insert specId body acc

                _ ->
                    acc
            )
        )
        ( 0, Dict.empty )
        bodies
        |> Tuple.second


{-| Returns the recursive specializations of a program of which the graph has a part, and the rows have the others: `nodes` and `edges` are of the
build's own specializations, and the rows say of each other one whether the program has it when the inliner runs, and what it calls.
-}
recursiveBeside : Maybe GivenRows.Rows -> Array (Maybe a) -> Array (Maybe (List SpecId)) -> BitSet
recursiveBeside rows nodes edges =
    recursiveSpecs
        (GivenRows.rowsOf (\() -> Array.map (Maybe.map (\_ -> ())) nodes) (.verdicts >> Array.map (Maybe.map (\_ -> ()))) rows)
        (GivenRows.rowsOf (\() -> edges) .calls rows)


{-| Returns the recursive specializations: those that lie on a cycle of the call edges `edges`, a
self-edge included. Only edges between live specializations count, those whose entry in `nodes` is not
`Nothing`.
-}
recursiveSpecs : Array (Maybe a) -> Array (Maybe (List SpecId)) -> BitSet
recursiveSpecs nodes edges =
    let
        specIds : List SpecId
        specIds =
            Array.foldl
                (\maybeNode ( specId, acc ) ->
                    case maybeNode of
                        Just _ ->
                            ( specId + 1, specId :: acc )

                        Nothing ->
                            ( specId + 1, acc )
                )
                ( 0, [] )
                nodes
                |> Tuple.second
                |> List.reverse

        n : Int
        n =
            List.length specIds

        indexToSpecId : Array SpecId
        indexToSpecId =
            Array.fromList specIds

        idToIndex : Dict SpecId Int
        idToIndex =
            List.foldl
                (\( idx, specId ) acc -> Dict.insert specId idx acc)
                Dict.empty
                (List.indexedMap Tuple.pair specIds)

        -- Live nodes are numbered densely in order, as in `idToIndex`, so
        -- `idx` is the running count of live nodes before this one.
        buildResult =
            Array.foldl
                (\maybeNode ( specId, idx, acc ) ->
                    case maybeNode of
                        Nothing ->
                            ( specId + 1, idx, acc )

                        Just _ ->
                            let
                                neighborSpecIds =
                                    Array.get specId edges
                                        |> Maybe.andThen identity
                                        |> Maybe.withDefault []

                                neighborIdxs =
                                    List.filterMap
                                        (\sid -> Dict.get sid idToIndex)
                                        neighborSpecIds

                                hasSelfLoop =
                                    List.member idx neighborIdxs

                                newFwd =
                                    Dict.insert idx neighborIdxs acc.fwd

                                newTrans =
                                    List.foldl
                                        (\target t ->
                                            let
                                                existing =
                                                    Dict.get target t |> Maybe.withDefault []
                                            in
                                            Dict.insert target (idx :: existing) t
                                        )
                                        acc.trans
                                        neighborIdxs

                                newSelfLoops =
                                    if hasSelfLoop then
                                        BitSet.insert idx acc.selfLoops

                                    else
                                        acc.selfLoops
                            in
                            ( specId + 1, idx + 1, { fwd = newFwd, trans = newTrans, selfLoops = newSelfLoops } )
                )
                ( 0, 0, { fwd = Dict.empty, trans = Dict.empty, selfLoops = BitSet.emptyWithSize n } )
                nodes
                |> (\( _, _, result ) -> result)

        fwdArray : Array (List Int)
        fwdArray =
            Array.initialize n (\i -> Dict.get i buildResult.fwd |> Maybe.withDefault [])

        transArray : Array (List Int)
        transArray =
            Array.initialize n (\i -> Dict.get i buildResult.trans |> Maybe.withDefault [])

        sccsInt : List (Graph.SCC Int)
        sccsInt =
            Graph.stronglyConnCompInt
                { fwd = fwdArray
                , trans = transArray
                , selfLoops = buildResult.selfLoops
                , size = n
                }
    in
    List.foldl
        (\scc acc ->
            case scc of
                Graph.AcyclicSCC _ ->
                    acc

                Graph.CyclicSCC idx0 idxs ->
                    List.foldl
                        (\idx innerAcc ->
                            case Array.get idx indexToSpecId of
                                Just sid ->
                                    BitSet.insertGrowing sid innerAcc

                                Nothing ->
                                    innerAcc
                        )
                        acc
                        (idx0 :: idxs)
        )
        BitSet.empty
        sccsInt
