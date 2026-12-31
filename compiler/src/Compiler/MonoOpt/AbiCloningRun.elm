module Compiler.MonoOpt.AbiCloningRun exposing (Switches, abiCloningPass, calledHomes, tablesOf, homeTablesOf, namesOf)

{-| Runs `Compiler.MonoOpt.AbiCloning` on every node of a program, and makes the tables that it asks.

Three things here are about the whole program:

  - The _index_: what the instances of each member are. Each node says which closures it has (`Instances.factsOfNode`).
    The layout groups of a member come from the node of its home alone. Every other node can only take something from them: a
    closure that is not a copy of the home's makes a group unusable (`Instances.checkCopy`), and one with an adopted identity blocks
    its member. A member without a home that has a closure anywhere is in the index with no instance.
  - The specializations of each global. A call is only rewritten to one when it is the only one that fits.
  - The numbers of the _forwarders_. The nodes are done in order, and each makes the ones that it needs and that no node
    before it has made. Which there are does not depend on the order, and their symbols do not either.


# API

@docs Switches, abiCloningPass, calledHomes, tablesOf, homeTablesOf, namesOf

-}

import Array exposing (Array)
import Compiler.Core.Id as Id
import Compiler.Core.Name exposing (Name)
import Compiler.Facts.GivenRows as GivenRows
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Loaded as Loaded
import Compiler.IR.Mono.Reads as Reads
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.MonoOpt.AbiCloning as AbiCloning
import Compiler.MonoOpt.EachNode as EachNode
import Compiler.MonoOpt.Instances as Instances
import Compiler.MonoOpt.ListCombinators as ListCombinators
import Compiler.MonoOpt.ListCombinatorsRun as ListCombinatorsRun
import Dict exposing (Dict)


{-| What the settings say for the pass.

`reverseWalk` is a probe for dependence on the order of the
nodes: it makes the index from the nodes in the opposite order. The
representatives should come out the same either way.
`census` turns on the tallies in `AbiCloningStats.instQual`, and `report` the
per-member and per-shape tallies (`declineByMember` through `varSiteShapes`);
neither changes a stamping decision. `stableKinds` is `names.stable`: the graph has a number for each member
in `lssMemberHashes`.

-}
type alias Switches =
    { reverseWalk : Bool
    , census : Bool
    , report : Bool
    , stableKinds : Bool
    }


{-| Stamps the calls through a function value whose target it can prove, as
`Compiler.MonoOpt.AbiCloning` describes, names the callbacks it can prove, and returns the
new graph with the statistics. The new graph's `listCallbacks` has what
`AbiCloning.listCallback` finds, by SpecId.
-}
abiCloningPass : Maybe GivenRows.Rows -> Switches -> Mono.MonoGraph -> ( Mono.MonoGraph, AbiCloning.AbiCloningStats )
abiCloningPass rows { reverseWalk, census, report, stableKinds } ((Mono.MonoGraph record) as graph) =
    let
        ( index, missedFacts ) =
            if GivenRows.isMixed rows then
                indexBeside rows reverseWalk graph

            else
                ( indexOf rows reverseWalk graph, [] )

        settings : AbiCloning.Settings
        settings =
            { census = census
            , report = report
            , stableKinds = stableKinds
            }

        start : AbiCloning.StampCtx
        start =
            AbiCloning.startState settings
                (tablesWith (Reads.loadedOf graph) { census = census, report = report } (\() -> index) rows graph)
                { nextSpec = Array.length record.nodes, nextLambda = record.nextLambdaIndex, kept = GivenRows.keptIds rows }
                (startStats census index)

        hostGlobalOf : Mono.SpecId -> String
        hostGlobalOf specId =
            if census then
                hostGlobalAt record.registry.reverseMapping specId

            else
                "?"

        ( (Mono.MonoGraph stamped) as stampedGraph, afterNodes ) =
            EachNode.foldNoted (\specId node ctx -> AbiCloning.stampNode { specId = specId, hostGlobal = hostGlobalOf specId } node ctx) start graph

        stampList : Mono.SpecId -> ListCombinators.Combinator -> ( ( Dict Int Mono.CallbackStamp, List Reads.Asked ), AbiCloning.StampCtx ) -> ( ( Dict Int Mono.CallbackStamp, List Reads.Asked ), AbiCloning.StampCtx )
        stampList specId combinator (( ( stamps, missed ), ctx ) as acc) =
            case Array.get specId record.nodes |> Maybe.andThen identity of
                Just node ->
                    case Reads.settled graph (AbiCloning.listCallback combinator node ctx) of
                        Ok ( Just stamp, ctx1 ) ->
                            ( ( Dict.insert specId stamp stamps, missed ), ctx1 )

                        Ok ( Nothing, ctx1 ) ->
                            ( ( stamps, missed ), ctx1 )

                        Err more ->
                            ( ( stamps, more ++ missed ), ctx )

                Nothing ->
                    acc

        ( ( listStamps, missedStamps ), end ) =
            Dict.foldl stampList ( ( Dict.empty, missedFacts ), afterNodes ) (ListCombinatorsRun.recognize record.registry)

        (Mono.MonoGraph withMade) =
            withForwarders end stamped.nodes stampedGraph
    in
    ( Reads.withMissed missedStamps (Mono.MonoGraph { withMade | listCallbacks = listStamps }), end.stats )


{-| Returns the statistics before the first call: what is counted of the index itself.
-}
startStats : Bool -> Dict Int Instances.MemberInfo -> AbiCloning.AbiCloningStats
startStats census index =
    let
        zero : AbiCloning.AbiCloningStats
        zero =
            AbiCloning.emptyStats

        tallies : { byHost : Dict String Int, flatStamped : Int, shape : Dict String Int, niGuard : Dict String Int, absentL : Dict String Int, multiSites : Dict String Int }
        tallies =
            zero.instQual
    in
    { zero
        | multiInstanceGroups = countMultiInstanceGroups index
        , instQual =
            if census then
                { tallies | absentL = indexSummary index }

            else
                tallies
        , blockedMembers =
            Dict.foldr
                (\m mi acc ->
                    if mi.blocked then
                        ( m, mi.blockedBy ) :: acc

                    else
                        acc
                )
                []
                index
    }



-- ====== TABLES ======


{-| Returns what the pass asks of a program, with the tables for the census too. `loaded` is what is loaded of the graph. What the
registry says is there of all of it.
-}
tablesOf : Reads.Loaded -> Mono.MonoGraph -> AbiCloning.Tables
tablesOf loaded graph =
    tablesWith loaded { census = True, report = True } (\() -> indexOf Nothing False graph) Nothing graph


tablesWith : Reads.Loaded -> { census : Bool, report : Bool } -> (() -> Dict Int Instances.MemberInfo) -> Maybe GivenRows.Rows -> Mono.MonoGraph -> AbiCloning.Tables
tablesWith loaded made index rows (Mono.MonoGraph record) =
    { members = GivenRows.membersTable rows (Mono.MonoGraph record) "members" index
    , origins = Reads.membersFromAll (Reads.tablesOf (Mono.MonoGraph record)) "origins" record.lssMemberOrigins
    , kinds = Reads.membersFromAll (Reads.tablesOf (Mono.MonoGraph record)) "kinds" record.lssMemberHashes
    , candidates = Reads.globalsFromRegistry record.registry "candidates" (candidatesByGlobal record.registry)
    , signatures = GivenRows.finalTableOf loaded "signature" (\() -> Array.map (Maybe.andThen AbiCloning.signatureOf) record.nodes) .signatures rows
    , templates = templatesOf record.registry
    , texts =
        if made.report then
            Reads.membersFromAll loaded "texts" record.lssMemberKinds

        else
            Reads.membersNoneLoaded "texts"
    , closuresOf =
        if made.census then
            Reads.membersFromAll loaded "closures" (membersBySource record.nodes)

        else
            Reads.membersNoneLoaded "closures"
    }


{-| Returns the specializations that can stand for template kernels.
-}
templatesOf : Mono.SpecializationRegistry -> Reads.SpecTable ( Name, Name )
templatesOf registry =
    Reads.fromRegistry registry "template" (Array.map (Maybe.andThen (Tuple.first >> AbiCloning.templateNameOf)) registry.reverseMapping)


{-| Returns the specializations of each global, by `Reads.globalKey`, with the greatest SpecId first.
-}
candidatesByGlobal : Mono.SpecializationRegistry -> Dict ( String, String ) (List AbiCloning.Candidate)
candidatesByGlobal registry =
    Tuple.second
        (Array.foldl
            (\maybeEntry ( specId, acc ) ->
                ( specId + 1
                , case maybeEntry of
                    Just ( global, tipe ) ->
                        Dict.update (Reads.globalKey global)
                            (\others ->
                                { specId = specId, tipe = tipe }
                                    :: Maybe.withDefault [] others
                                    |> Just
                            )
                            acc

                    Nothing ->
                        acc
                )
            )
            ( 0, Dict.empty )
            registry.reverseMapping
        )


{-| Returns what writes specializations and members in fingerprints. A specialization that the registry has neither a symbol nor a
type for is not in the table. `loaded` is what is loaded of the graph.
-}
namesOf : Reads.Loaded -> Mono.MonoGraph -> Instances.Names
namesOf _ (Mono.MonoGraph record) =
    let
        registry : Mono.SpecializationRegistry
        registry =
            record.registry

        symbolIfKnown : Mono.SpecId -> Maybe String
        symbolIfKnown specId =
            case ( Array.get specId registry.symbols, Array.get specId registry.reverseMapping ) of
                ( Just "", Just (Just _) ) ->
                    Just (StableNames.symbolOf registry specId)

                ( Just "", _ ) ->
                    Nothing

                ( Just symbol, _ ) ->
                    Just symbol

                ( Nothing, Just (Just _) ) ->
                    Just (StableNames.symbolOf registry specId)

                ( Nothing, _ ) ->
                    Nothing
    in
    { symbols =
        Reads.fromRegistry registry
            "symbol"
            (Array.initialize (max (Array.length registry.symbols) (Array.length registry.reverseMapping)) symbolIfKnown)
    , members = Reads.membersFromAll (Reads.tablesOf (Mono.MonoGraph record)) "member hashes" record.lssMemberHashes
    }



-- ====== INDEX ======


{-| Builds the index of a graph, by member. `reverseWalk` goes over the nodes from the last to the first.

The closures of a node are taken from the rows, if there are any. Members the graph lists as blocked replace whatever the nodes gave.

-}
indexOf : Maybe GivenRows.Rows -> Bool -> Mono.MonoGraph -> Dict Int Instances.MemberInfo
indexOf rows reverseWalk ((Mono.MonoGraph record) as graph) =
    let
        tables : { homes : Reads.MemberTable Mono.SpecId, names : Instances.Names }
        tables =
            { homes = Reads.membersFromAll (Reads.tablesOf graph) "homes" record.memberHomes, names = namesOf (Reads.loadedOf graph) graph }

        factsAt : ( Mono.SpecId, Maybe Mono.MonoNode ) -> Maybe Instances.Facts
        factsAt ( specId, maybeNode ) =
            case maybeNode of
                Just node ->
                    case rows of
                        Just given ->
                            Just (Array.get specId given.instances |> Maybe.andThen identity |> Maybe.withDefault { homed = [], copies = [], adopted = [] })

                        Nothing ->
                            Just (Reads.everythingLoaded (Instances.factsOfNode tables specId node))

                Nothing ->
                    Nothing
    in
    indexFrom reverseWalk record.lssBlockedMembers (List.map factsAt (Array.toIndexedList record.nodes))


{-| Does what `indexOf` does in a build that has rows beside a part of the program: the closures of the build's own nodes are taken from
them, and those of all other specializations from the rows. Returns the index with what was not loaded for a node, whose closures are then not in it.
-}
indexBeside : Maybe GivenRows.Rows -> Bool -> Mono.MonoGraph -> ( Dict Int Instances.MemberInfo, List Reads.Asked )
indexBeside rows reverseWalk ((Mono.MonoGraph record) as graph) =
    let
        tables : { homes : Reads.MemberTable Mono.SpecId, names : Instances.Names }
        tables =
            { homes = Reads.membersFromAll (Reads.tablesOf graph) "homes" record.memberHomes, names = namesOf (Reads.loadedOf graph) graph }

        ( made, missing ) =
            Array.foldl
                (\maybeNode ( acc, missed ) ->
                    case maybeNode of
                        Just node ->
                            case Reads.settled graph (Instances.factsOfNode tables (Array.length acc) node) of
                                Ok facts ->
                                    ( Array.push (Just facts) acc, missed )

                                Err more ->
                                    ( Array.push Nothing acc, more ++ missed )

                        Nothing ->
                            ( Array.push Nothing acc, missed )
                )
                ( Array.empty, [] )
                record.nodes
    in
    ( indexFrom reverseWalk record.lssBlockedMembers (Array.toList (GivenRows.rowsOf (\() -> made) .instances rows))
    , missing
    )


{-| Builds the index from the closures of each specialization, in the order of their SpecIds.
-}
indexFrom : Bool -> Dict Int () -> List (Maybe Instances.Facts) -> Dict Int Instances.MemberInfo
indexFrom reverseWalk blockedMembers facts =
    let
        without : Instances.MemberInfo
        without =
            { blocked = False, blockedBy = Nothing, buckets = Dict.empty }

        blockedBy : Maybe Mono.LambdaId -> Instances.MemberInfo
        blockedBy lambdaId =
            { blocked = True, blockedBy = lambdaId, buckets = Dict.empty }

        -- With no home there is no instance, and with one the copies can only take something from its groups. So a copy
        -- can be added as soon as the home of its member is in, and waits only when it comes before that.
        addCopy : Instances.Copy -> Indexing -> Indexing
        addCopy copy acc =
            case Dict.get copy.member acc.index of
                Just info ->
                    if Dict.isEmpty info.buckets then
                        acc

                    else
                        { acc | index = Dict.insert copy.member { info | buckets = Instances.checkCopy copy info.buckets } acc.index }

                Nothing ->
                    if copy.homeless then
                        { acc | index = Dict.insert copy.member without acc.index }

                    else
                        { acc | waiting = copy :: acc.waiting }

        addFacts : Maybe Instances.Facts -> Indexing -> Indexing
        addFacts maybeFacts acc =
            case maybeFacts of
                Just own ->
                    List.foldl addCopy
                        { acc
                            | index = List.foldl (\( member, buckets ) -> Dict.insert member { without | buckets = buckets }) acc.index own.homed
                            , adopted = List.foldl (::) acc.adopted own.adopted
                        }
                        own.copies

                Nothing ->
                    acc

        collected : Indexing
        collected =
            List.foldl addFacts
                { index = Dict.empty, waiting = [], adopted = [] }
                (if reverseWalk then
                    List.reverse facts

                 else
                    facts
                )
    in
    -- A copy that still waits has a home that does not hold the closure any more, and changes nothing.
    (List.foldl addCopy { collected | waiting = [] } collected.waiting).index
        |> (\index -> List.foldr (\( member, lambdaId ) -> Dict.insert member (blockedBy (Just lambdaId))) index collected.adopted)
        |> (\index -> Dict.foldl (\member () -> Dict.insert member (blockedBy Nothing)) index blockedMembers)


{-| The state of `indexOf`: the index so far, the copies that came before the home of their member, and the closures with an
adopted identity, the last first. The facts of a node are not kept, since those of all nodes together are large.
-}
type alias Indexing =
    { index : Dict Int Instances.MemberInfo
    , waiting : List Instances.Copy
    , adopted : List ( Int, Mono.LambdaId )
    }



-- ====== HOMES ======


{-| Returns, for a specialization, the homes (`memberHomes`) of the lambdas
that the pass may make its node refer to (`AbiCloning.calledHomes`).
-}
calledHomes : Mono.MonoGraph -> Mono.SpecId -> List Mono.SpecId
calledHomes ((Mono.MonoGraph record) as graph) =
    let
        tables : { homes : Reads.MemberTable Mono.SpecId, templates : Reads.SpecTable ( Name, Name ) }
        tables =
            homeTablesOf (Reads.loadedOf graph) graph

        listFunctions : Dict Int ListCombinators.Combinator
        listFunctions =
            ListCombinatorsRun.recognize record.registry
    in
    \specId ->
        case Array.get specId record.nodes |> Maybe.andThen identity of
            Just node ->
                let
                    listFunction : Maybe Mono.MonoType
                    listFunction =
                        if Dict.member specId listFunctions then
                            Array.get specId record.registry.reverseMapping |> Maybe.andThen identity |> Maybe.map Tuple.second

                        else
                            Nothing
                in
                Reads.everythingLoaded (AbiCloning.calledHomes tables listFunction node)

            Nothing ->
                []


{-| Returns what `AbiCloning.calledHomes` asks of a program, of which `loaded` is loaded.
-}
homeTablesOf : Reads.Loaded -> Mono.MonoGraph -> { homes : Reads.MemberTable Mono.SpecId, templates : Reads.SpecTable ( Name, Name ) }
homeTablesOf _ (Mono.MonoGraph record) =
    { homes = Reads.membersFromAll (Reads.tablesOf (Mono.MonoGraph record)) "homes" record.memberHomes, templates = templatesOf record.registry }



-- ====== FORWARDERS ======


{-| Returns the graph with the nodes `nodes` and with the forwarders that the
state has made added after them. Their SpecIds follow the graph's.
-}
withForwarders : AbiCloning.StampCtx -> Array (Maybe Mono.MonoNode) -> Mono.MonoGraph -> Mono.MonoGraph
withForwarders ctx nodes (Mono.MonoGraph g) =
    let
        made : List AbiCloning.Forwarder
        made =
            List.reverse ctx.forwarders.made

        registry : Mono.SpecializationRegistry
        registry =
            g.registry

        -- One that an earlier build had too has its place already.
        put : Mono.SpecId -> a -> Array a -> Array a
        put specId entry entries =
            if specId < Array.length entries then
                Array.set specId entry entries

            else
                Array.push entry entries
    in
    Mono.MonoGraph
        { g
            | nodes = List.foldl (\f acc -> put f.specId (Just f.node) acc) nodes made
            , loaded = List.foldl (\f -> Loaded.with f.specId) g.loaded made
            , nextLambdaIndex = ctx.forwarders.nextLambda
            , registry =
                { registry
                    | nextId = registry.nextId + List.length (List.filter (\f -> f.specId >= registry.nextId) made)
                    , reverseMapping = List.foldl (\f acc -> put f.specId (Just ( f.global, f.tipe )) acc) registry.reverseMapping made
                    , symbols =
                        if Array.isEmpty registry.symbols then
                            registry.symbols

                        else
                            List.foldl (\f acc -> StableNames.setSymbol f.specId f.symbol acc) registry.symbols made
                }
        }



-- ====== REPORT ======


{-| Returns the comparable key of the global that SpecId `specId` specializes, or
`"?"` when the registry has no entry for it.
-}
hostGlobalAt : Array (Maybe ( Mono.Global, Mono.MonoType )) -> Int -> String
hostGlobalAt reverseMapping specId =
    case Array.get specId reverseMapping of
        Just (Just ( global, _ )) ->
            Mono.toComparableGlobal global

        _ ->
            "?"


{-| Counts the layout groups in the index that hold more than one instance.
-}
countMultiInstanceGroups : Dict Int Instances.MemberInfo -> Int
countMultiInstanceGroups index =
    Dict.foldl
        (\_ mi acc ->
            Dict.foldl
                (\_ groups acc2 ->
                    List.foldl
                        (\g a ->
                            if g.multi then
                                a + 1

                            else
                                a
                        )
                        acc2
                        groups
                )
                acc
                mi.buckets
        )
        0
        index


{-| Returns one `I|<member>|<representative uids>|n=<instances>` row per indexed
member, with `|blocked` added for a blocked member.
-}
indexSummary : Dict Int Instances.MemberInfo -> Dict String Int
indexSummary index =
    Dict.foldl
        (\m mi acc ->
            let
                uids =
                    Instances.repsOf mi
                        |> List.map (\(Mono.AnonymousLambda _ uid) -> String.fromInt uid)
                        |> String.join ","

                n =
                    Dict.foldl (\_ groups a -> List.foldl (\g b -> b + g.count) a groups) 0 mi.buckets
            in
            Dict.insert
                ("I|"
                    ++ String.fromInt m
                    ++ "|"
                    ++ uids
                    ++ "|n="
                    ++ String.fromInt n
                    ++ (if mi.blocked then
                            "|blocked"

                        else
                            ""
                       )
                )
                1
                acc
        )
        Dict.empty
        index


{-| Returns, for every closure in the graph that has a source lambda, its
`lssMember`, filed under that source lambda's id, whether or not the closure counts against a member.
-}
membersBySource : Array (Maybe Mono.MonoNode) -> Dict Int (List (Maybe Int))
membersBySource nodes =
    Array.foldl
        (\maybeNode acc ->
            case Maybe.map AbiCloning.nodeExprs maybeNode of
                Just exprs ->
                    List.foldl (\e a -> Traverse.foldExprAccFirst noteSource a e) acc exprs

                Nothing ->
                    acc
        )
        Dict.empty
        nodes


{-| Files one closure's `lssMember` under its source lambda's id, and ignores any
other expression.
-}
noteSource : Dict Int (List (Maybe Int)) -> Mono.MonoExpr -> Dict Int (List (Maybe Int))
noteSource acc expr =
    case expr of
        Mono.MonoClosure info _ _ ->
            case info.srcLambda of
                Just src ->
                    Dict.update (Id.toComparable src) (\v -> Just (info.lssMember :: Maybe.withDefault [] v)) acc

                Nothing ->
                    acc

        _ ->
            acc
