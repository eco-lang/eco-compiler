module Compiler.MonoOpt.EachNode exposing (map, mapWithKey, mapAccum, messages, mapNoted, foldNoted)

{-| Runs a pass that works on one node on every node of a program.

Such a pass does not see the graph, so that it can also run on a part of the program (`Compiler.IR.Mono.Reads`).
These functions are the whole-program step for the passes that need nothing around them. Each keeps the place of
every node, and changes nothing else in the graph.

`mapNoted` and `foldNoted` are for a pass that asks the tables of `Compiler.IR.Mono.Reads` for other specializations. With a graph that has
a part of the program, a node for which something was not loaded stays as it was, and the graph gets a note of what was missing
(`Reads.missedOf`). The result is then not that of the pass: who runs it loads what is named and runs it again.

@docs map, mapWithKey, mapAccum, messages, mapNoted, foldNoted

-}

import Array exposing (Array)
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Compiler.IR.Mono.Registry as Registry


{-| Returns the graph with each node replaced by what `f` makes of it.
-}
map : (Mono.MonoNode -> Mono.MonoNode) -> Mono.MonoGraph -> Mono.MonoGraph
map f (Mono.MonoGraph g) =
    Mono.MonoGraph { g | nodes = Array.map (Maybe.map f) g.nodes }


{-| Does what `map` does, for a pass that also reads the node's own entry in the registry: the global it is a
specialization of, and at which type. The registry has none for some nodes that the compiler makes.
-}
mapWithKey : (Maybe ( Mono.Global, Mono.MonoType ) -> Mono.MonoNode -> Mono.MonoNode) -> Mono.MonoGraph -> Mono.MonoGraph
mapWithKey f (Mono.MonoGraph g) =
    Mono.MonoGraph
        { g
            | nodes =
                Array.indexedMap
                    (\specId -> Maybe.map (\node -> f (Registry.lookupSpecKey specId g.registry) node))
                    g.nodes
        }


{-| Does what `map` does, and passes `state` on from node to node, in the order of their SpecIds.
-}
mapAccum : (Mono.MonoNode -> state -> ( Mono.MonoNode, state )) -> state -> Mono.MonoGraph -> ( Mono.MonoGraph, state )
mapAccum f state (Mono.MonoGraph g) =
    let
        ( nodes, end ) =
            Array.foldl
                (\maybeNode ( acc, st ) ->
                    case maybeNode of
                        Just node ->
                            let
                                ( node1, st1 ) =
                                    f node st
                            in
                            ( Array.push (Just node1) acc, st1 )

                        Nothing ->
                            ( Array.push Nothing acc, st )
                )
                ( Array.empty, state )
                g.nodes
    in
    ( Mono.MonoGraph { g | nodes = nodes }, end )


{-| Returns the messages that `check` has about each node, in the order of their SpecIds.
-}
messages : (Mono.SpecId -> Mono.MonoNode -> List String) -> Mono.MonoGraph -> List String
messages check (Mono.MonoGraph g) =
    Array.toIndexedList g.nodes
        |> List.concatMap (\( specId, maybeNode ) -> Maybe.map (check specId) maybeNode |> Maybe.withDefault [])


{-| Returns the graph with each node replaced by what `f` makes of it, which may ask for other specializations.
-}
mapNoted : (Mono.SpecId -> Mono.MonoNode -> Reads.Noted Mono.MonoNode) -> Mono.MonoGraph -> Mono.MonoGraph
mapNoted f graph =
    foldNoted (\specId node () -> Reads.map (\made -> ( made, () )) (f specId node)) () graph
        |> Tuple.first


{-| Does what `mapNoted` does, and passes `state` on from node to node, in the order of their SpecIds. The state after a node for which something was
not loaded is the one from before it.
-}
foldNoted : (Mono.SpecId -> Mono.MonoNode -> state -> Reads.Noted ( Mono.MonoNode, state )) -> state -> Mono.MonoGraph -> ( Mono.MonoGraph, state )
foldNoted f state ((Mono.MonoGraph g) as graph) =
    let
        step : Maybe Mono.MonoNode -> Folded state -> Folded state
        step maybeNode acc =
            case maybeNode of
                Just node ->
                    case Reads.settled graph (f (Array.length acc.nodes) node acc.state) of
                        Ok ( made, next ) ->
                            { nodes = Array.push (Just made) acc.nodes, state = next, missing = acc.missing }

                        Err missing ->
                            { nodes = Array.push maybeNode acc.nodes, state = acc.state, missing = missing ++ acc.missing }

                Nothing ->
                    { nodes = Array.push Nothing acc.nodes, state = acc.state, missing = acc.missing }

        end : Folded state
        end =
            Array.foldl step { nodes = Array.empty, state = state, missing = [] } g.nodes
    in
    ( Reads.withMissed end.missing (Mono.MonoGraph { g | nodes = end.nodes }), end.state )


type alias Folded state =
    { nodes : Array (Maybe Mono.MonoNode)
    , state : state
    , missing : List Reads.Asked
    }
