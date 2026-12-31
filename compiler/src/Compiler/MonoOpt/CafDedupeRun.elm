module Compiler.MonoOpt.CafDedupeRun exposing
    ( run
    , Stats, emptyStats, renderStats
    )

{-| Monomorphization can produce several top-level constants whose definitions are
identical, and each is then a separate value with code of its own. This module merges
them into one.

It looks at the `MonoDefine` nodes of the graph. Two of them are _equal_ when their
bodies are equal under `==` once the source regions are zeroed
(`CafHoist.zeroRegions`), and their types are equal under `==`. Lambda-set annotations
in types take part in that comparison, so two constants whose types differ only in
their lambda sets do not merge. A function can be a `MonoDefine` too, and is compared
in the same way. The `lambdaId` that identifies a closure takes part as well, so
bodies that hold different closures do not merge.

Each class of equal specs keeps one, the _canonical_ spec, and the others are
_victims_. The canonical spec is the one with the least symbol
(`StableNames.symbolOf`), and among equal symbols the one with the least SpecId.

A victim's node becomes `Nothing` rather than being removed, so no SpecId moves.
Every `MonoVarGlobal` naming a victim, in any node body including closure captures and
decision-tree leaves, is pointed at the canonical spec, as are `flagsDecoder` and
`main`. Other places that hold SpecIds are left as they were. Among them are a call's
`fastEvaluatorSpec` and `callbackStamp`, and the graph's `callEdges` and
`listCallbacks`.

Merging can make further specs equal, because two bodies that named different victims
of one class now name the same spec. So `run` repeats the round until one removes
nothing, up to five rounds.

Every node is looked at alone (`Compiler.MonoOpt.CafDedupe`); what is done here is to compare the rows of all of them.

There is no purity check. Where two equal constants would each have been evaluated,
the merged one can be evaluated once, so a `Debug.log` in it can print fewer times.

@docs run
@docs Stats, emptyStats, renderStats

-}

import Array
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.MonoOpt.CafDedupe as CafDedupe
import Dict exposing (Dict)


{-| Counters for one `run`, summed over its rounds.

`rounds` includes the last round, which removed nothing unless the five-round
limit was reached, so a graph with nothing to merge gives 1. `refsRewritten`
counts `MonoVarGlobal` references, not the graph's `flagsDecoder` and `main`.

-}
type alias Stats =
    { rounds : Int
    , groups : Int -- classes of equal specs with more than one member
    , removed : Int
    , refsRewritten : Int
    }


{-| Counters with every field at zero.
-}
emptyStats : Stats
emptyStats =
    { rounds = 0, groups = 0, removed = 0, refsRewritten = 0 }


{-| Renders the counters as a single `caf-dedupe:` report line.
-}
renderStats : Stats -> String
renderStats s =
    "caf-dedupe: rounds="
        ++ String.fromInt s.rounds
        ++ " groups="
        ++ String.fromInt s.groups
        ++ " removed="
        ++ String.fromInt s.removed
        ++ " refsRewritten="
        ++ String.fromInt s.refsRewritten


{-| Returns `graph` with equal specs merged into their canonical spec,
repeating rounds until one removes nothing or five have run, together with the
counters summed over those rounds.
-}
run : Mono.MonoGraph -> ( Mono.MonoGraph, Stats )
run graph =
    fixpoint 5 graph emptyStats


{-| Runs rounds on `graph` while each removes something and `fuel` lasts,
adding each round's counters to `stats`. At least one round always runs.
-}
fixpoint : Int -> Mono.MonoGraph -> Stats -> ( Mono.MonoGraph, Stats )
fixpoint fuel graph stats =
    let
        ( graph1, roundStats ) =
            oneRound graph

        merged =
            { rounds = stats.rounds + 1
            , groups = stats.groups + roundStats.groups
            , removed = stats.removed + roundStats.removed
            , refsRewritten = stats.refsRewritten + roundStats.refsRewritten
            }
    in
    if roundStats.removed == 0 || fuel <= 1 then
        ( graph1, merged )

    else
        fixpoint (fuel - 1) graph1 merged


{-| Runs one round of merging over `graph`: finds every class of equal
`MonoDefine` specs and rewrites the graph as `applyRemap` does. Returns `graph`
unchanged with zero counters when no class has more than one member.
-}
oneRound : Mono.MonoGraph -> ( Mono.MonoGraph, Stats )
oneRound ((Mono.MonoGraph g) as graph) =
    let
        -- Bucketed by kind tag, then by type; only members of one bucket
        -- are compared with `==`.
        ( buckets, _ ) =
            Array.foldl
                (\maybeNode ( acc, sid ) ->
                    case Maybe.andThen CafDedupe.rowOf maybeNode of
                        Just row ->
                            let
                                inner =
                                    Maybe.withDefault Mono.specMapEmpty (Dict.get row.tag acc)

                                prev =
                                    Maybe.withDefault [] (Mono.specMapGet row.tipe inner)
                            in
                            ( Dict.insert row.tag (Mono.specMapInsert row.tipe (( row, sid ) :: prev) inner) acc
                            , sid + 1
                            )

                        Nothing ->
                            ( acc, sid + 1 )
                )
                ( Dict.empty, 0 )
                g.nodes

        -- Each bucket's members are in descending SpecId order.
        ( remap, groupCount ) =
            Dict.foldl
                (\_ inner acc ->
                    Mono.specMapFoldl (\_ members a -> classify (\sid -> ( StableNames.symbolOf g.registry sid, sid )) members a) acc inner
                )
                ( Dict.empty, 0 )
                buckets
    in
    if Dict.isEmpty remap then
        ( graph, emptyStats )

    else
        applyRemap remap groupCount graph


{-| Adds one bucket's victims to the accumulated map from victim SpecId to
canonical SpecId, and adds one to the group count for each class of equal
members that has more than one member. A member equal to no other is left out.
The canonical member is the one with the least `rank`.
-}
classify :
    (Int -> ( String, Int ))
    -> List ( CafDedupe.Row, Mono.SpecId )
    -> ( Dict Int Int, Int )
    -> ( Dict Int Int, Int )
classify rank members acc =
    case members of
        [] ->
            acc

        ( row, sid ) :: rest ->
            let
                ( same, different ) =
                    List.partition (\( other, _ ) -> other.shape == row.shape && other.tipe == row.tipe) rest

                ( remap0, groups0 ) =
                    acc
            in
            case same of
                [] ->
                    classify rank rest acc

                _ ->
                    let
                        classIds =
                            sid :: List.map Tuple.second same

                        canonical =
                            List.foldl
                                (\c best ->
                                    if rank c < rank best then
                                        c

                                    else
                                        best
                                )
                                sid
                                classIds

                        remap1 =
                            List.foldl
                                (\s d ->
                                    if s == canonical then
                                        d

                                    else
                                        Dict.insert s canonical d
                                )
                                remap0
                                classIds
                    in
                    classify rank different ( remap1, groups0 + 1 )


{-| Returns the graph with every victim in `remap` set to `Nothing`, and with
each `MonoVarGlobal` that names one, and `flagsDecoder` and `main`, pointed at the
canonical spec, together with that round's counters. `groupCount` is passed through
to the counters.
-}
applyRemap : Dict Int Int -> Int -> Mono.MonoGraph -> ( Mono.MonoGraph, Stats )
applyRemap remap groupCount (Mono.MonoGraph g) =
    let
        remapId : Mono.SpecId -> Mono.SpecId
        remapId sid =
            Maybe.withDefault sid (Dict.get sid remap)

        merged : Reads.SpecTable Mono.SpecId
        merged =
            Reads.fromAll (Reads.loadedOf (Mono.MonoGraph g)) "merged into" (Array.initialize (Array.length g.nodes) (\sid -> Dict.get sid remap))

        addNode : Maybe Mono.MonoNode -> ( Array.Array (Maybe Mono.MonoNode), Int ) -> ( Array.Array (Maybe Mono.MonoNode), Int )
        addNode maybeNode ( nodes, refs ) =
            case ( maybeNode, Dict.member (Array.length nodes) remap ) of
                ( Just node, False ) ->
                    let
                        ( node1, refs1 ) =
                            Reads.everythingLoaded (CafDedupe.redirect merged node)
                    in
                    ( Array.push (Just node1) nodes, refs + refs1 )

                _ ->
                    ( Array.push Nothing nodes, refs )

        ( newNodes, refsRewritten ) =
            Array.foldl addNode ( Array.empty, 0 ) g.nodes

        (Mono.StaticMain mainId) =
            g.main
    in
    ( Mono.MonoGraph
        { g
            | nodes = newNodes
            , flagsDecoder = Maybe.map remapId g.flagsDecoder
            , main = Mono.StaticMain (remapId mainId)
        }
    , { rounds = 1, groups = groupCount, removed = Dict.size remap, refsRewritten = refsRewritten }
    )
