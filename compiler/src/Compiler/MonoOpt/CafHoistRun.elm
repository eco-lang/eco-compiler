module Compiler.MonoOpt.CafHoistRun exposing (run, runBeside, configOf, constructorSymbols, homeOf, hoistPrefix)

{-| Runs the hoisting of closed expressions (`Compiler.MonoOpt.CafHoist`, which has the terms used here) on a whole
program: makes the tables that it asks, and gives the hoists of all nodes their places, numbers and symbols.

Every node is hoisted alone, with hoists of its own, and `mergeNode`
then gives equal ones one spec.

A hoisted spec belongs to the module of the spec that it was found in, which for
code that inlining has copied is the module it was copied to. One that has a
content key (`CafHoist.Minted`), as all constant data has, is shared within that
module: its symbol is made from the module and the key alone, and one symbol is
one spec. So which constants another module has changes neither its name nor its
place, and two modules with the same constant have one each.

Other candidates that contain no closure are shared across the whole graph, and belong to the module of the spec that names
them (`homeOfHoist`): one
whose body, with every source region set to `A.zero`, equals that of a spec
already minted at the same type reuses that spec instead of minting another.
A candidate that contains a closure gets a spec of its own at every site.

In full hoisting, once `maxHoists` specs have been minted, a candidate that would
need a new spec is left where it is and counted in `skippedBudget`; which
candidates those are depends on SpecId order, so the pipeline treats any such
count as an error (`Compiler.Pipeline.Steps.hoist`). Data-only mode has no limit:
the data that it moves is in the program in any case.

Minted specs are appended after the existing nodes in the order they were minted,
and registered in their modules as `hoist$0`, `hoist$1`, ... (`hoistPrefix`). When
the registry has stable symbols, a minted spec's symbol is not made from that
number but from its content key, or, without one, from the stable symbol of a
spec that refers to it, if that has one.

@docs run, runBeside, configOf, constructorSymbols, homeOf, hoistPrefix

-}

import Array
import Compiler.Core.Annotation as A
import Compiler.Core.StableHash as StableHash
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.Facts.GivenRows as GivenRows
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Loaded as Loaded
import Compiler.IR.Mono.Reads as Reads
import Compiler.IR.Mono.Registry as Registry
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.IR.Mono.Traverse as MonoTraverse
import Compiler.MonoOpt.CafHoist as CafHoist
import Compiler.MonoOpt.CsePurityRun as CsePurityRun
import Data.BitSet as BitSet
import Dict exposing (Dict)
import System.Crash exposing (crash)


{-| Returns the graph with its eligible-maximal candidates hoisted into new
CAF specs, as the module documentation describes, and counts of what was done.

The graph's registry must have `nextId` equal to the number of nodes and a
`reverseMapping` of the same length, because new specs are numbered from
`nextId` and appended to both; otherwise this crashes. The registry's `symbols`
are extended too unless they are empty. The forward `mapping`, `countByGlobal`
and `callEdges` are not extended.

-}
run : { minNodes : Int, maxHoists : Int, dataOnly : Bool } -> Mono.MonoGraph -> ( Mono.MonoGraph, CafHoist.Stats )
run cfg (Mono.MonoGraph g) =
    if Array.length g.nodes /= g.registry.nextId || Array.length g.registry.reverseMapping /= g.registry.nextId then
        crash
            ("CafHoist: "
                ++ String.fromInt g.registry.nextId
                ++ " specs, but "
                ++ String.fromInt (Array.length g.nodes)
                ++ " nodes and "
                ++ String.fromInt (Array.length g.registry.reverseMapping)
                ++ " registry entries"
            )

    else
        runAligned cfg (Mono.MonoGraph g)


{-| Moves constant data out of the nodes of a graph that has a part of the program beside rows of an earlier build (`Compiler.Facts.GivenRows`). This is `run` in
data-only mode, where every hoisted body is named by its module and its content alone.

Which specializations are constructors is taken from the nodes of the build's own and from the rows of the others. A body that the earlier build hoisted too
gets the number that the rows name it by, and any other one the next free number. A node for which something was not loaded stays as it was, and that is
written down in the graph (`Reads.missedOf`).

-}
runBeside : { minNodes : Int } -> Maybe GivenRows.Rows -> Mono.MonoGraph -> ( Mono.MonoGraph, CafHoist.Stats )
runBeside cfg rows ((Mono.MonoGraph g) as graph) =
    let
        hoisting : CafHoist.Config
        hoisting =
            { minNodes = cfg.minNodes
            , firstHoist = g.registry.nextId
            , mode =
                CafHoist.ConstantData
                    { constructors =
                        GivenRows.indexTableOf graph
                            "constructor"
                            (\() -> constructorArray graph)
                            (\given -> Array.indexedMap (\specId -> Maybe.map (\() -> StableNames.symbolOf g.registry specId)) given.ctors)
                            rows
                    , bytesFunctions = bytesPackageSpecs g.registry
                    }
            }

        merged : BesideMerge
        merged =
            Array.foldl
                (\maybeNode acc ->
                    case maybeNode of
                        Just node ->
                            case Reads.settled graph (CafHoist.hoistNode hoisting node) of
                                Ok alone ->
                                    mergeBeside rows g.registry (homeOf g.registry (Array.length acc.nodes)) alone acc

                                Err missing ->
                                    { acc | nodes = Array.push maybeNode acc.nodes, missing = missing ++ acc.missing }

                        Nothing ->
                            { acc | nodes = Array.push Nothing acc.nodes }
                )
                { nodes = Array.empty, nextId = g.registry.nextId, minted = [], bySymbol = Dict.empty, stats = CafHoist.emptyStats, missing = [] }
                g.nodes

        found : List ( Mono.SpecId, Hoist )
        found =
            List.reverse merged.minted

        put : Mono.SpecId -> a -> Array.Array a -> Array.Array a
        put specId entry entries =
            if specId < Array.length entries then
                Array.set specId entry entries

            else
                Array.push entry entries

        registry0 : Mono.SpecializationRegistry
        registry0 =
            g.registry
    in
    ( Reads.withMissed merged.missing <|
        Mono.MonoGraph
            { g
                | nodes = List.foldl (\( specId, h ) -> put specId (Just (Mono.MonoDefine h.expr h.tipe))) merged.nodes found
                , loaded = List.foldl (\( specId, _ ) -> Loaded.with specId) g.loaded found
                , registry =
                    { registry0
                        | nextId = merged.nextId
                        , reverseMapping =
                            -- The number in the name is that of the specialization: other constants that were moved out are in the registry
                            -- already, with the numbers that they have here.
                            List.foldl
                                (\( specId, h ) -> put specId (Just ( Mono.Global h.home (hoistPrefix ++ String.fromInt specId), h.tipe )))
                                registry0.reverseMapping
                                found
                        , symbols =
                            List.foldl
                                (\( specId, h ) acc ->
                                    case h.content of
                                        Just ( symbol, _ ) ->
                                            StableNames.setSymbol specId symbol acc

                                        Nothing ->
                                            acc
                                )
                                registry0.symbols
                                found
                    }
            }
    , merged.stats
    )


{-| The state of `runBeside`: as `Merge`, with the number of each hoisted body, and what was not loaded.
-}
type alias BesideMerge =
    { nodes : Array.Array (Maybe Mono.MonoNode)
    , nextId : Int
    , minted : List ( Mono.SpecId, Hoist )
    , bySymbol : Dict String ( Int, String )
    , stats : CafHoist.Stats
    , missing : List Reads.Asked
    }


{-| Adds a node hoisted alone, as `mergeNode` does in data-only mode without a limit.
-}
mergeBeside : Maybe GivenRows.Rows -> Mono.SpecializationRegistry -> ModuleName.Canonical -> CafHoist.Hoisted -> BesideMerge -> BesideMerge
mergeBeside rows registry home alone acc =
    let
        summed : BesideMerge
        summed =
            { acc | stats = CafHoist.addStats alone.stats acc.stats }
    in
    if List.isEmpty alone.minted then
        { summed | nodes = Array.push (Just alone.node) acc.nodes }

    else
        let
            place : CafHoist.Minted -> ( Int, Dict Int Int, BesideMerge ) -> ( Int, Dict Int Int, BesideMerge )
            place hoist ( own, places, m ) =
                case Maybe.map (contentOf home) hoist.content of
                    Just (( symbol, contentKey ) as content) ->
                        case findContent m.bySymbol content of
                            Just sid ->
                                ( own + 1, Dict.insert own sid places, m )

                            Nothing ->
                                let
                                    ( specId, nextId ) =
                                        case GivenRows.idOf rows symbol of
                                            Just kept ->
                                                ( kept, m.nextId )

                                            Nothing ->
                                                ( m.nextId, m.nextId + 1 )
                                in
                                ( own + 1
                                , Dict.insert own specId places
                                , { m
                                    | nextId = nextId
                                    , minted = ( specId, mintedHoist home hoist (Just content) ) :: m.minted
                                    , bySymbol = Dict.insert symbol ( specId, contentKey ) m.bySymbol
                                  }
                                )

                    Nothing ->
                        crash "CafHoist: a hoisted body without a content key beside the rows of an earlier build"

            ( _, placeOf, done ) =
                List.foldl place ( registry.nextId, Dict.empty, summed ) alone.minted

            replace : Mono.MonoExpr -> Maybe Mono.MonoExpr
            replace expr =
                case expr of
                    Mono.MonoVarGlobal _ specId ty ->
                        Dict.get specId placeOf |> Maybe.map (\at -> Mono.MonoVarGlobal A.zero at ty)

                    _ ->
                        Nothing
        in
        { done | nodes = Array.push (Just (mapNodeBody (MonoTraverse.mapExpr replace) alone.node)) acc.nodes }


{-| Returns what the pass on each node of the graph needs (`CafHoist.hoistNode`), with the tables of the whole program.
-}
configOf : { minNodes : Int, dataOnly : Bool } -> Mono.MonoGraph -> CafHoist.Config
configOf { minNodes, dataOnly } ((Mono.MonoGraph g) as graph) =
    { minNodes = minNodes
    , firstHoist = g.registry.nextId
    , mode =
        if dataOnly then
            CafHoist.ConstantData
                { constructors = constructorSymbols (Reads.loadedOf graph) graph
                , bytesFunctions = bytesPackageSpecs g.registry
                }

        else
            CafHoist.Everything
                { debugFree = (CsePurityRun.analyze (Reads.loadedOf graph) graph).safeSpecs
                , symbols = allSymbols g.registry
                }
    }


{-| Does `run`, given that the arrays have one entry for each SpecId.
-}
runAligned : { minNodes : Int, maxHoists : Int, dataOnly : Bool } -> Mono.MonoGraph -> ( Mono.MonoGraph, CafHoist.Stats )
runAligned cfg (Mono.MonoGraph g) =
    let
        hoisting : CafHoist.Config
        hoisting =
            configOf { minNodes = cfg.minNodes, dataOnly = cfg.dataOnly } (Mono.MonoGraph g)

        -- What constant data is moved is in the program in any case, so it needs no limit.
        maxHoists : Maybe Int
        maxHoists =
            if cfg.dataOnly then
                Nothing

            else
                Just cfg.maxHoists

        -- Every node is hoisted alone, and numbers its own hoists from `nextId`.
        merged : Merge
        merged =
            Array.foldl
                (\maybeNode acc ->
                    case maybeNode of
                        Just node ->
                            mergeNode maxHoists g.registry (homeOf g.registry (Array.length acc.nodes)) (Reads.everythingLoaded (CafHoist.hoistNode hoisting node)) acc

                        Nothing ->
                            { acc | nodes = Array.push Nothing acc.nodes }
                )
                { nodes = Array.empty
                , nextId = g.registry.nextId
                , minted = []
                , dedupe = Dict.empty
                , bySymbol = Dict.empty
                , stats = CafHoist.emptyStats
                }
                g.nodes

        newNodes =
            merged.nodes

        found : List Hoist
        found =
            List.reverse merged.minted

        -- With every name made from content, or no names at all, nobody asks who the owners are.
        owners : Owners
        owners =
            if Array.isEmpty g.registry.symbols || List.all (\h -> h.content /= Nothing) found then
                { refsInOrder = [], ownerOf = Dict.empty }

            else
                ownersOf g.registry.nextId merged.nextId newNodes g.registry

        mintedInOrder : List Hoist
        mintedInOrder =
            List.indexedMap (\i h -> { h | home = homeOfHoist g.registry owners (g.registry.nextId + i) h }) found

        nodesWithHoists =
            List.foldl
                (\h acc -> Array.push (Just (Mono.MonoDefine h.expr h.tipe)) acc)
                newNodes
                mintedInOrder

        ( reverseMappingWithHoists, _ ) =
            List.foldl
                (\h ( acc, ordinal ) ->
                    ( Array.push (Just ( Mono.Global h.home (hoistPrefix ++ String.fromInt ordinal), h.tipe )) acc
                    , ordinal + 1
                    )
                )
                ( g.registry.reverseMapping, 0 )
                mintedInOrder

        registry0 =
            g.registry

        registry1 =
            { registry0
                | nextId = merged.nextId
                , reverseMapping = reverseMappingWithHoists
                , symbols =
                    if List.isEmpty mintedInOrder || Array.isEmpty registry0.symbols then
                        registry0.symbols

                    else
                        hoistSymbols g.registry.nextId owners mintedInOrder registry0
            }
    in
    ( Mono.MonoGraph
        { g
            | nodes = nodesWithHoists
            , registry = registry1
        }
    , merged.stats
    )


{-| The state of `runAligned`: the nodes so far, the specs minted for the whole graph,
the most recent first, the SpecId of the next one, where to find one for an equal
body, and the counts. `bySymbol` has the SpecIds and content keys of those that
have a content key, and `dedupe` is for the others.
-}
type alias Merge =
    { nodes : Array.Array (Maybe Mono.MonoNode)
    , nextId : Int
    , minted : List Hoist
    , dedupe : CafHoist.Dedupe
    , bySymbol : Dict String ( Int, String )
    , stats : CafHoist.Stats
    }


{-| A hoisted body with its type and the module it belongs to, which in a `Merge` is that of the
first node it was found in. `content` is its
symbol and its content key, if it has one (`contentOf`).
-}
type alias Hoist =
    { home : ModuleName.Canonical
    , expr : Mono.MonoExpr
    , tipe : Mono.MonoType
    , content : Maybe ( String, String )
    }


{-| The start of the name of every hoisted spec in the registry. No name in Elm
source has a `$`.
-}
hoistPrefix : String
hoistPrefix =
    "hoist$"


{-| Returns the module that the code of a spec belongs to: the one in
`registry.unitModules` if there is one, and otherwise that of its global. A record
accessor, which has no module, counts as one of `elm/kernel`.
-}
homeOf : Mono.SpecializationRegistry -> Int -> ModuleName.Canonical
homeOf registry specId =
    case Dict.get specId registry.unitModules of
        Just home ->
            home

        Nothing ->
            case Registry.keyOf specId registry of
                ( Mono.Global home _, _ ) ->
                    home

                ( Mono.Accessor _, _ ) ->
                    ModuleName.Canonical Pkg.kernel "CafHoist"


{-| Returns the symbol of a body hoisted in the module `home`, which has this content key
(`CafHoist.Minted`), and the key with the module's package before it, which the symbol does not show.
-}
contentOf : ModuleName.Canonical -> String -> ( String, String )
contentOf ((ModuleName.Canonical pkg _) as home) content =
    let
        key : String
        key =
            Pkg.toChars pkg ++ "=" ++ content
    in
    ( StableNames.specSymbol (Mono.Global home "hoist") (StableHash.finish (StableHash.string key StableHash.init)), key )


{-| Returns the spec minted for the body with this symbol and content key. Crashes
when another key has the symbol.
-}
findContent : Dict String ( Int, String ) -> ( String, String ) -> Maybe Int
findContent bySymbol ( symbol, key ) =
    case Dict.get symbol bySymbol of
        Just ( sid, key2 ) ->
            if key2 == key then
                Just sid

            else
                crash ("CafHoist: hash clash on hoist symbol " ++ symbol ++ " (NAME_001)")

        Nothing ->
            Nothing


{-| Adds a node hoisted alone (`CafHoist.hoistNode`), whose own hoists are numbered from
the registry's `nextId`. `home` is the module of the node. Each hoist becomes the
spec that `run` shares it with, if there is one, and a new spec otherwise. Once
`maxHoists` specs have been minted, a body that would need a new one is put back
where it stood.
-}
mergeNode : Maybe Int -> Mono.SpecializationRegistry -> ModuleName.Canonical -> CafHoist.Hoisted -> Merge -> Merge
mergeNode maxHoists registry home alone acc =
    let
        firstHoist : Int
        firstHoist =
            registry.nextId

        isFull : Merge -> Bool
        isFull m =
            case maxHoists of
                Just most ->
                    m.nextId - firstHoist >= most

                Nothing ->
                    False

        summed : Merge
        summed =
            { acc | stats = CafHoist.addStats alone.stats acc.stats }
    in
    if List.isEmpty alone.minted then
        { summed | nodes = Array.push (Just alone.node) acc.nodes }

    else
        let
            -- What stands for each of the node's own hoists, at the type of the site.
            place : CafHoist.Minted -> ( Int, Dict Int (Mono.MonoType -> Mono.MonoExpr), Merge ) -> ( Int, Dict Int (Mono.MonoType -> Mono.MonoExpr), Merge )
            place hoist ( own, places, m ) =
                let
                    content : Maybe ( String, String )
                    content =
                        Maybe.map (contentOf home) hoist.content

                    key : Maybe ( String, Mono.MonoExpr )
                    key =
                        if hoist.shared && content == Nothing then
                            Just ( CafHoist.kindTagOf hoist.expr, CafHoist.zeroRegions hoist.expr )

                        else
                            Nothing

                    refTo : Int -> Mono.MonoType -> Mono.MonoExpr
                    refTo =
                        Mono.MonoVarGlobal A.zero

                    found : Maybe Int
                    found =
                        case content of
                            Just c ->
                                findContent m.bySymbol c

                            Nothing ->
                                Maybe.andThen (\k -> CafHoist.findMinted k hoist.tipe m.dedupe) key
                in
                case found of
                    Just sid ->
                        ( own + 1, Dict.insert own (refTo sid) places, m )

                    Nothing ->
                        if isFull m then
                            ( own + 1, Dict.insert own (\_ -> hoist.expr) places, { m | stats = skip (countRefs own alone.node) hoist.size m.stats } )

                        else
                            ( own + 1
                            , Dict.insert own (refTo m.nextId) places
                            , { m
                                | nextId = m.nextId + 1
                                , minted = mintedHoist home hoist content :: m.minted
                                , bySymbol =
                                    case content of
                                        Just ( symbol, contentKey ) ->
                                            Dict.insert symbol ( m.nextId, contentKey ) m.bySymbol

                                        Nothing ->
                                            m.bySymbol
                                , dedupe = CafHoist.recordMinted key hoist.tipe m.nextId m.dedupe
                              }
                            )

            ( _, placeOf, done ) =
                List.foldl place ( firstHoist, Dict.empty, summed ) alone.minted

            replace : Mono.MonoExpr -> Maybe Mono.MonoExpr
            replace expr =
                case expr of
                    Mono.MonoVarGlobal _ specId ty ->
                        Dict.get specId placeOf |> Maybe.map (\at -> at ty)

                    _ ->
                        Nothing

            stats0 =
                done.stats

            hoisted =
                done.nextId - firstHoist
        in
        { done
            | nodes = Array.push (Just (mapNodeBody (MonoTraverse.mapExpr replace) alone.node)) acc.nodes
            , stats = { stats0 | hoisted = hoisted, deduped = stats0.sites - hoisted }
        }


{-| Makes the hoisted spec from the first node it was found in.

One with a content key can be found in several nodes that know its type with other lambda sets, and which of them is first depends
on the order of the SpecIds. So its types have no lambda sets that are known. Nothing is called through constant data itself: a
use of it has the type of the place it is used in.

-}
mintedHoist : ModuleName.Canonical -> CafHoist.Minted -> Maybe ( String, String ) -> Hoist
mintedHoist home hoist content =
    case content of
        Just _ ->
            { home = home, expr = MonoTraverse.mapExprTypes Mono.widenSets hoist.expr, tipe = Mono.widenSets hoist.tipe, content = content }

        Nothing ->
            { home = home, expr = hoist.expr, tipe = hoist.tipe, content = content }


{-| Returns how often the body of a node refers to a spec.
-}
countRefs : Mono.SpecId -> Mono.MonoNode -> Int
countRefs wanted node =
    let
        count : Mono.MonoExpr -> Int -> Int
        count expr n =
            case expr of
                Mono.MonoVarGlobal _ specId _ ->
                    if specId == wanted then
                        n + 1

                    else
                        n

                _ ->
                    n
    in
    case nodeBody node of
        Just body ->
            MonoTraverse.foldExpr count 0 body

        Nothing ->
            0


{-| Returns the counts with `n` sites of a body of `size` nodes counted as left in
place for want of budget.
-}
skip : Int -> Int -> CafHoist.Stats -> CafHoist.Stats
skip n size stats =
    { stats
        | sites = stats.sites - n
        , origNodes = stats.origNodes - n * size
        , skippedBudget = stats.skippedBudget + n
    }


{-| Returns the node with `f` applied to its expression, if it has one.
-}
mapNodeBody : (Mono.MonoExpr -> Mono.MonoExpr) -> Mono.MonoNode -> Mono.MonoNode
mapNodeBody f node =
    case node of
        Mono.MonoDefine expr ty ->
            Mono.MonoDefine (f expr) ty

        Mono.MonoTailFunc params body ty ->
            Mono.MonoTailFunc params (f body) ty

        Mono.MonoPortIncoming expr ty ->
            Mono.MonoPortIncoming (f expr) ty

        Mono.MonoPortOutgoing expr ty ->
            Mono.MonoPortOutgoing (f expr) ty

        _ ->
            node


{-| Returns the module that a hoist belongs to. `specId` is its SpecId.

One with a content key is only shared within its module. Any other one may be shared by several modules, and belongs to
that of its owner (`ownersOf`), which has given it its name too. The first node it was found in would do for one
program, but which one is first depends on the order of the SpecIds. That node's module stands only when the registry has no
symbols, since then nothing but the SpecIds tells the owners apart.

-}
homeOfHoist : Mono.SpecializationRegistry -> Owners -> Mono.SpecId -> Hoist -> ModuleName.Canonical
homeOfHoist registry owners specId hoist =
    case ( hoist.content, Dict.get specId owners.ownerOf ) of
        ( Nothing, Just ( _, owner ) ) ->
            homeOf registry owner

        _ ->
            hoist.home


{-| Returns the registry's symbols with those of the hoisted specs added. The
hoisted specs are those from `firstHoist` on, and
`minted` the hoisted bodies with their types in SpecId order.

A hoisted body that has a content key, as every one minted in data-only mode has,
is named by its module and content (`contentOf`): `<Module>_hoist_$_<H>`, where `H`
is the `StableHash` of the key.

Any other body is named by its owner (`ownersOf`). Its symbol is
`<owner's symbol>_hoist_<k>`, where `k` counts, from 0, the hoisted specs the
owner owns, in the order `MonoTraverse.foldExpr` first meets them in the owner's
body; when the owner has no stable symbol, it has none either. Those named by
content are counted too, so the numbers can have gaps.

-}
hoistSymbols : Int -> Owners -> List Hoist -> Mono.SpecializationRegistry -> Array.Array String
hoistSymbols firstHoist owners minted registry =
    let
        withContent : Hoist -> ( Int, Array.Array String ) -> ( Int, Array.Array String )
        withContent h ( specId, symbols ) =
            ( specId + 1
            , case h.content of
                Just ( symbol, _ ) ->
                    StableNames.setSymbol specId symbol symbols

                Nothing ->
                    symbols
            )
    in
    Tuple.second (List.foldl withContent ( firstHoist, hoistSymbolsByOwner owners registry ) minted)


{-| Who refers to the hoisted specs. `refsInOrder` has each spec that refers to some with
those it refers to, in the order they are met. `ownerOf` has the symbol and the SpecId of the _owner_ of each hoisted
spec: the one, among those referring to it, with the least symbol.
-}
type alias Owners =
    { refsInOrder : List ( Int, List Int )
    , ownerOf : Dict Int ( String, Int )
    }


{-| Returns the owners of the hoisted specs, which are those from `firstHoist` up to but not including `endHoist`,
whether or not they have a content key. `nodes` are the graph's nodes after hoisting, without the hoisted ones: a
hoisted body never refers to another hoisted spec, since nothing is replaced inside a candidate. Crashes when no spec in
`nodes` refers to one of the hoists.
-}
ownersOf : Int -> Int -> Array.Array (Maybe Mono.MonoNode) -> Mono.SpecializationRegistry -> Owners
ownersOf firstHoist endHoist nodes registry =
    let
        -- Each spec with the hoisted specs it refers to, in first-reference order.
        refsInOrder : List ( Int, List Int )
        refsInOrder =
            Array.foldl
                (\maybeNode ( i, acc ) ->
                    case maybeNode |> Maybe.andThen nodeBody of
                        Just body ->
                            let
                                hoists =
                                    MonoTraverse.foldExpr
                                        (\e hs ->
                                            case e of
                                                Mono.MonoVarGlobal _ h _ ->
                                                    if h >= firstHoist && not (List.member h hs) then
                                                        h :: hs

                                                    else
                                                        hs

                                                _ ->
                                                    hs
                                        )
                                        []
                                        body
                            in
                            if List.isEmpty hoists then
                                ( i + 1, acc )

                            else
                                ( i + 1, ( i, List.reverse hoists ) :: acc )

                        Nothing ->
                            ( i + 1, acc )
                )
                ( 0, [] )
                nodes
                |> Tuple.second
                |> List.reverse

        ownerOf : Dict Int ( String, Int )
        ownerOf =
            List.foldl
                (\( i, hs ) acc ->
                    let
                        sym =
                            StableNames.symbolOf registry i
                    in
                    List.foldl
                        (\h a ->
                            case Dict.get h a of
                                Just ( best, _ ) ->
                                    if sym < best then
                                        Dict.insert h ( sym, i ) a

                                    else
                                        a

                                Nothing ->
                                    Dict.insert h ( sym, i ) a
                        )
                        acc
                        hs
                )
                Dict.empty
                refsInOrder

        orphans =
            List.filter (\h -> not (Dict.member h ownerOf)) (List.range firstHoist (endHoist - 1))
    in
    case orphans of
        h :: _ ->
            crash ("CafHoist: orphan hoist " ++ String.fromInt h ++ ": no spec refers to it (NAME_001)")

        [] ->
            { refsInOrder = refsInOrder, ownerOf = ownerOf }


{-| Returns the registry's symbols with the hoists of each owner numbered and
named, as `hoistSymbols` describes.
-}
hoistSymbolsByOwner : Owners -> Mono.SpecializationRegistry -> Array.Array String
hoistSymbolsByOwner { refsInOrder, ownerOf } registry =
    List.foldl
        (\( i, hs ) symbols ->
            hs
                |> List.filter (\h -> Maybe.map Tuple.second (Dict.get h ownerOf) == Just i)
                |> List.indexedMap Tuple.pair
                |> List.foldl
                    (\( k, h ) acc ->
                        StableNames.setSymbol h (StableNames.derivedSymbol registry i (\sym -> sym ++ "_hoist_" ++ String.fromInt k)) acc
                    )
                    symbols
        )
        registry.symbols
        refsInOrder


{-| Returns the expression of a define, a tail function or a port, and `Nothing`
for any other node.
-}
nodeBody : Mono.MonoNode -> Maybe Mono.MonoExpr
nodeBody node =
    case node of
        Mono.MonoDefine e _ ->
            Just e

        Mono.MonoTailFunc _ e _ ->
            Just e

        Mono.MonoPortIncoming e _ ->
            Just e

        Mono.MonoPortOutgoing e _ ->
            Just e

        _ ->
            Nothing


{-| Returns the symbol of each constructor node, `MonoCtor` and `MonoEnum`. A
call of one builds data and computes nothing else. `loaded` is what is loaded of the graph.
-}
constructorSymbols : Reads.Loaded -> Mono.MonoGraph -> Reads.SpecTable String
constructorSymbols loaded graph =
    Reads.fromAll loaded "constructor" (constructorArray graph)


constructorArray : Mono.MonoGraph -> Array.Array (Maybe String)
constructorArray (Mono.MonoGraph g) =
    Array.indexedMap
        (\specId maybeNode ->
            case maybeNode of
                Just (Mono.MonoCtor _ _ _) ->
                    Just (StableNames.symbolOf g.registry specId)

                Just (Mono.MonoEnum _ _ _ _) ->
                    Just (StableNames.symbolOf g.registry specId)

                _ ->
                    Nothing
        )
        g.nodes


{-| Returns the symbol of each spec that the registry has a global for.
-}
allSymbols : Mono.SpecializationRegistry -> Reads.SpecTable String
allSymbols registry =
    Reads.fromRegistry registry
        "symbol"
        (Array.indexedMap (\specId -> Maybe.map (\_ -> StableNames.symbolOf registry specId)) registry.reverseMapping)


{-| Returns the specs of a registry that are globals of the `elm/bytes`
package.
-}
bytesPackageSpecs : Mono.SpecializationRegistry -> Reads.SpecSet
bytesPackageSpecs ({ reverseMapping } as registry) =
    Array.foldl
        (\entry ( i, acc ) ->
            case entry of
                Just ( Mono.Global (ModuleName.Canonical pkg _) _, _ ) ->
                    if pkg == ( "elm", "bytes" ) then
                        ( i + 1, BitSet.insert i acc )

                    else
                        ( i + 1, acc )

                _ ->
                    ( i + 1, acc )
        )
        ( 0, BitSet.emptyWithSize (Array.length reverseMapping) )
        reverseMapping
        |> Tuple.second
        |> Reads.setFromRegistry registry "of elm/bytes"
