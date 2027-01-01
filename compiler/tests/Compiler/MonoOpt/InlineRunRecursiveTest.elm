module Compiler.MonoOpt.InlineRunRecursiveTest exposing (suite)

{-| Tests of `Compiler.MonoOpt.InlineRun.recursiveSpecs`, which finds the specializations on a cycle of calls with one walk
(`Data.Graph.Cycles`).

  - "the set that the components give": on graphs made from a seed, in which some numbers are no node, some have no list of edges, and edges lead
    to themselves, to what is no node and outside the graph, the result is the set that the strongly connected components give
    (`Data.Graph.stronglyConnCompInt`), and it is the same value: a set that grew with its members.
  - "no node, no cycle": a ring in which one number is no node has no recursive specialization, and with every number a node all are.

-}

import Array exposing (Array)
import Compiler.MonoOpt.InlineRun as InlineRun
import Data.BitSet as BitSet exposing (BitSet)
import Data.Graph as Graph
import Dict exposing (Dict)
import Expect
import Test exposing (Test, describe, test)


suite : Test
suite =
    describe "Compiler.MonoOpt.InlineRun.recursiveSpecs"
        [ test "the set that the components give" <|
            \_ ->
                List.filterMap
                    (\seed ->
                        let
                            ( nodes, edges ) =
                                graphFrom seed
                        in
                        if InlineRun.recursiveSpecs nodes edges == reference nodes edges then
                            Nothing

                        else
                            Just seed
                    )
                    (List.range 1 3000)
                    |> List.head
                    |> Expect.equal Nothing
        , test "no node, no cycle" <|
            \_ ->
                let
                    size : Int
                    size =
                        5000

                    ring : Array (Maybe (List Int))
                    ring =
                        Array.initialize size (\i -> Just [ modBy size (i + 1) ])

                    all : Array (Maybe ())
                    all =
                        Array.repeat size (Just ())
                in
                ( BitSet.count (InlineRun.recursiveSpecs all ring), BitSet.count (InlineRun.recursiveSpecs (Array.set 77 Nothing all) ring) )
                    |> Expect.equal ( size, 0 )
        ]


{-| The recursive specializations as the function found them before: the live nodes numbered densely, the graph and its transpose made in
dictionaries, and the cyclic components put into a set that grows.
-}
reference : Array (Maybe a) -> Array (Maybe (List Int)) -> BitSet
reference nodes edges =
    let
        specIds : List Int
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

        indexToSpecId : Array Int
        indexToSpecId =
            Array.fromList specIds

        idToIndex : Dict Int Int
        idToIndex =
            Dict.fromList (List.indexedMap (\idx specId -> ( specId, idx )) specIds)

        built : { fwd : Dict Int (List Int), trans : Dict Int (List Int), selfLoops : BitSet }
        built =
            List.foldl
                (\( idx, specId ) acc ->
                    let
                        neighbors : List Int
                        neighbors =
                            Array.get specId edges
                                |> Maybe.andThen identity
                                |> Maybe.withDefault []
                                |> List.filterMap (\target -> Dict.get target idToIndex)
                    in
                    { fwd = Dict.insert idx neighbors acc.fwd
                    , trans = List.foldl (\target t -> Dict.insert target (idx :: Maybe.withDefault [] (Dict.get target t)) t) acc.trans neighbors
                    , selfLoops =
                        if List.member idx neighbors then
                            BitSet.insert idx acc.selfLoops

                        else
                            acc.selfLoops
                    }
                )
                { fwd = Dict.empty, trans = Dict.empty, selfLoops = BitSet.emptyWithSize n }
                (List.indexedMap Tuple.pair specIds)
    in
    List.foldl
        (\scc acc ->
            case scc of
                Graph.AcyclicSCC _ ->
                    acc

                Graph.CyclicSCC first others ->
                    List.foldl
                        (\idx inner ->
                            case Array.get idx indexToSpecId of
                                Just specId ->
                                    BitSet.insertGrowing specId inner

                                Nothing ->
                                    inner
                        )
                        acc
                        (first :: others)
        )
        BitSet.empty
        (Graph.stronglyConnCompInt
            { fwd = Array.initialize n (\i -> Maybe.withDefault [] (Dict.get i built.fwd))
            , trans = Array.initialize n (\i -> Maybe.withDefault [] (Dict.get i built.trans))
            , selfLoops = built.selfLoops
            , size = n
            }
        )


step : Int -> Int
step seed =
    modBy 2147483647 (seed * 48271)


below : Int -> Int -> ( Int, Int )
below n seed =
    ( modBy (max 1 n) (seed // 7), step seed )


{-| A graph of up to 40 numbers. One in six is no node, one in nine has no list of edges, and each other has up to 3 edges (up to 1 in every other
graph, so that long cycles come up), which can lead two past either end of the numbers. The list of edges can be shorter or longer than that of the
nodes.
-}
graphFrom : Int -> ( Array (Maybe ()), Array (Maybe (List Int)) )
graphFrom seed =
    let
        s0 : Int
        s0 =
            step (step (modBy 2147483646 (seed * 7919) + 1))

        ( size, s1 ) =
            below 41 s0

        ( other, s2 ) =
            below 5 s1

        most : Int
        most =
            if modBy 2 seed == 0 then
                3

            else
                1

        node : Int -> ( List (Maybe ()), Int ) -> ( List (Maybe ()), Int )
        node _ ( acc, s ) =
            let
                ( roll, sa ) =
                    below 6 s
            in
            ( (if roll == 0 then
                Nothing

               else
                Just ()
              )
                :: acc
            , sa
            )

        edge : Int -> ( List (Maybe (List Int)), Int ) -> ( List (Maybe (List Int)), Int )
        edge _ ( acc, s ) =
            let
                ( roll, sa ) =
                    below 9 s

                ( count, sb ) =
                    below (most + 1) sa

                ( targets, sc ) =
                    List.foldl
                        (\_ ( found, sd ) ->
                            let
                                ( target, se ) =
                                    below (size + 4) sd
                            in
                            ( (target - 2) :: found, se )
                        )
                        ( [], sb )
                        (List.range 1 count)
            in
            ( (if roll == 0 then
                Nothing

               else
                Just targets
              )
                :: acc
            , sc
            )

        ( nodes, s3 ) =
            List.foldl node ( [], s2 ) (List.range 1 size)
    in
    ( Array.fromList nodes
    , List.foldl edge ( [], s3 ) (List.range 1 (max 0 (size + other - 2))) |> Tuple.first |> Array.fromList
    )
