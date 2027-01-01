module Data.Graph.CyclesTest exposing (suite)

{-| Tests of the finder of cycles (`Data.Graph.Cycles`).

  - "the same nodes as the strongly connected components": on graphs made from a seed, with edges to themselves and to what is no node, the nodes found
    are those of the components of more than one node and those with an edge to themselves, as `Data.Graph.stronglyConnCompInt` gives them.
  - "a long path and a long ring": 20,000 nodes in a row have no cycle, and the same closed are all in one; the walk does not run out of stack.

-}

import Array exposing (Array)
import Data.Graph.Cycles as Cycles
import Data.BitSet as BitSet exposing (BitSet)
import Data.Graph as Graph
import Expect
import Test exposing (Test, describe, test)


suite : Test
suite =
    describe "Data.Graph.Cycles"
        [ test "the same nodes as the strongly connected components" <|
            \_ ->
                List.filterMap
                    (\seed ->
                        let
                            graph : Array (List Int)
                            graph =
                                graphFrom seed
                        in
                        if membersOf (Array.length graph) (Cycles.cycles graph) == membersOf (Array.length graph) (reference graph) then
                            Nothing

                        else
                            Just ( seed, Array.toList graph )
                    )
                    (List.range 1 1500)
                    |> List.head
                    |> Expect.equal Nothing
        , test "a long path and a long ring" <|
            \_ ->
                let
                    size : Int
                    size =
                        20000

                    path : Array (List Int)
                    path =
                        Array.initialize size (\i -> [ i + 1 ])

                    ring : Array (List Int)
                    ring =
                        Array.initialize size (\i -> [ modBy size (i + 1) ])
                in
                ( BitSet.count (Cycles.cycles path), BitSet.count (Cycles.cycles ring) )
                    |> Expect.equal ( 0, size )
        ]


membersOf : Int -> BitSet -> List Int
membersOf size set =
    List.filter (\i -> BitSet.member i set) (List.range 0 (size - 1))


{-| The nodes in a cycle, from the components, as the components give them.
-}
reference : Array (List Int) -> BitSet
reference graph =
    let
        size : Int
        size =
            Array.length graph

        fwd : Array (List Int)
        fwd =
            Array.map (List.filter (\target -> target >= 0 && target < size)) graph

        ( _, trans, selfLoops ) =
            Array.foldl
                (\to ( id, acc, selves ) ->
                    ( id + 1
                    , List.foldl (\target t -> Array.set target (id :: Maybe.withDefault [] (Array.get target t)) t) acc to
                    , if List.member id to then
                        BitSet.insert id selves

                      else
                        selves
                    )
                )
                ( 0, Array.repeat size [], BitSet.emptyWithSize size )
                fwd
    in
    List.foldl
        (\scc acc ->
            case scc of
                Graph.AcyclicSCC _ ->
                    acc

                Graph.CyclicSCC first others ->
                    List.foldl BitSet.insert acc (first :: others)
        )
        (BitSet.emptyWithSize size)
        (Graph.stronglyConnCompInt { fwd = fwd, trans = trans, selfLoops = selfLoops, size = size })


step : Int -> Int
step seed =
    modBy 2147483647 (seed * 48271)


below : Int -> Int -> ( Int, Int )
below n seed =
    ( modBy (max 1 n) (seed // 7), step seed )


{-| A graph of up to 24 nodes, each with up to 3 edges (or up to 1, in every other graph, so that long cycles and paths come up), of which some lead to
what is no node.
-}
graphFrom : Int -> Array (List Int)
graphFrom seed =
    let
        s0 : Int
        s0 =
            step (step (modBy 2147483646 (seed * 7919) + 1))

        ( size, s1 ) =
            below 25 s0

        most : Int
        most =
            if modBy 2 seed == 0 then
                3

            else
                1

        node : Int -> ( List (List Int), Int ) -> ( List (List Int), Int )
        node _ ( acc, s ) =
            let
                ( count, sa ) =
                    below (most + 1) s

                ( targets, sb ) =
                    List.foldl
                        (\_ ( found, sc ) ->
                            let
                                ( target, sd ) =
                                    below (size + 2) sc
                            in
                            ( (target - 1) :: found, sd )
                        )
                        ( [], sa )
                        (List.range 1 count)
            in
            ( targets :: acc, sb )
    in
    List.foldl node ( [], s1 ) (List.range 1 size) |> Tuple.first |> Array.fromList
