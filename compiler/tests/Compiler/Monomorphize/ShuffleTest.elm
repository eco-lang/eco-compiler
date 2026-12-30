module Compiler.Monomorphize.ShuffleTest exposing (suite)

{-| Tests of the order-shuffle switch: the setting `test.shuffle`, which renumbers a monomorphized
graph (`Compiler.Monomorphize.Shuffle`), and `test.shuffleSolver`, which makes the solver engine
take its work items in another order.

The switch exists so that a test can tell whether the compiler's output depends on the order in
which work is discovered. If the renumbering missed a reference, or changed more than numbers, a
difference between two seeds would say nothing about that.

The graph tests run each program of `StandardTestSuites` twice under
`TestLogic.TestPipeline.productionConfig`, with seed 0, which changes nothing, and with seed 7. Both
runs go up to and including monomorphization and the representation passes. A program that both runs
reject passes.

What the tests establish:

  - `permutation` gives a bijection of `0 .. n-1`, and the same one when called again, for three
    seeds and six sizes.
  - `permuteList` with seed 0 returns the list 1 to 50 as it is, and with seed 3 a different order
    of the same elements.
  - "the shuffled graph is the graph renumbered": with `shuffle` alone, the two graphs have the same
    `main` symbol and the same node under each spec symbol, once `normalize` has replaced the
    SpecIds of global references and the closure numbers by numbers that do not depend on the seed.
  - "the solver shuffle keeps the spec symbols": with `shuffleSolver` as well, the two graphs have
    the same set of spec symbols. The bodies are not compared, because they may differ in the member
    ids and type variable ids that the solver hands out in the order it meets them.

Among what is not tested: the parts of the graph outside `main` and the nodes, such as `callEdges`
and the spec bit sets; seeds other than 7 on whole programs; and the MLIR generated under a seed.

-}

import Array exposing (Array)
import Compiler.Config as Config
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.IR.Source as Src
import Compiler.Monomorphize.Shuffle as Shuffle
import Dict exposing (Dict)
import Expect exposing (Expectation)
import SourceIR.Suite.StandardTestSuites as StandardTestSuites
import Test exposing (Test)
import TestLogic.TestPipeline as Pipeline


{-| The tests of the two permutation functions, and the two checks run on the standard catalogue.
-}
suite : Test
suite =
    Test.describe "order-shuffle switch (test.shuffle, plans/incremental-front-end-03 B1)"
        [ Test.test "permutation is a bijection, the same for the same seed" <|
            \_ ->
                let
                    check seed n =
                        let
                            p =
                                Array.toList (Shuffle.permutation seed n)
                        in
                        ( List.sort p == List.range 0 (n - 1), p == Array.toList (Shuffle.permutation seed n ) )
                in
                List.concatMap (\seed -> List.map (check seed) [ 0, 1, 2, 7, 100, 1000 ]) [ 1, 2, 12345 ]
                    |> List.all (\( a, b ) -> a && b)
                    |> Expect.equal True
        , Test.test "permuteList: identity for seed 0, a reordering otherwise" <|
            \_ ->
                let
                    xs =
                        List.range 1 50
                in
                ( Shuffle.permuteList 0 xs == xs
                , List.sort (Shuffle.permuteList 3 xs) == xs
                , Shuffle.permuteList 3 xs /= xs
                )
                    |> Expect.equal ( True, True, True )
        , StandardTestSuites.expectSuite expectRenumbered "the shuffled graph is the graph renumbered"
        , StandardTestSuites.expectSuite expectSameSymbols "the solver shuffle keeps the spec symbols"
        ]


{-| Returns `productionConfig` with `test.shuffle` set to `seed` and `test.shuffleSolver` to
`solver`.
-}
shuffledWith : Bool -> Int -> Config.EcoConfig
shuffledWith solver seed =
    let
        d =
            Pipeline.productionConfig

        t =
            d.test
    in
    { d | test = { t | shuffle = seed, shuffleSolver = solver } }


{-| Returns `productionConfig` with `test.shuffle` set to `seed` and the solver not shuffled.
-}
shuffled : Int -> Config.EcoConfig
shuffled =
    shuffledWith False


{-| Passes when the graphs of `srcModule` under seeds 0 and 7 are equal once normalized, or when
both runs fail.
-}
expectRenumbered : Src.Module -> Expectation
expectRenumbered srcModule =
    case ( Pipeline.runToMonoWith (shuffled 0) srcModule, Pipeline.runToMonoWith (shuffled 7) srcModule ) of
        ( Ok a, Ok b ) ->
            let
                na =
                    normalize a.monoGraph

                nb =
                    normalize b.monoGraph
            in
            if na == nb then
                Expect.pass

            else
                Expect.fail ("shuffled graph differs: " ++ firstDifference na nb)

        ( Err _, Err _ ) ->
            -- A program the pipeline rejects is rejected under every seed.
            Expect.pass

        ( Err e, Ok _ ) ->
            Expect.fail ("seed 0 failed: " ++ e)

        ( Ok _, Err e ) ->
            Expect.fail ("seed 7 failed: " ++ e)


{-| Passes when the graphs of `srcModule` under seed 0 and under seed 7 with the solver shuffled
have the same spec symbols, or when both runs fail.
-}
expectSameSymbols : Src.Module -> Expectation
expectSameSymbols srcModule =
    case ( Pipeline.runToMonoWith (shuffled 0) srcModule, Pipeline.runToMonoWith (shuffledWith True 7) srcModule ) of
        ( Ok a, Ok b ) ->
            Expect.equal (Dict.keys (normalize a.monoGraph).specs) (Dict.keys (normalize b.monoGraph).specs)

        ( Err _, Err _ ) ->
            -- A program the pipeline rejects is rejected under every seed.
            Expect.pass

        ( Err e, Ok _ ) ->
            Expect.fail ("seed 0 failed: " ++ e)

        ( Ok _, Err e ) ->
            Expect.fail ("seed 7 failed: " ++ e)


{-| The part of a monomorphized graph that the tests compare, free of SpecIds: the symbol of
`main`'s spec, and each node under its spec's symbol.
-}
type alias Normalized =
    { main : String
    , specs : Dict String Mono.MonoNode
    }


{-| Returns the graph's nodes keyed by spec symbol. Inside them, the SpecId of a global reference is
replaced by the rank of its symbol among those of the graph's nodes, or by -1 when it has no node,
and a closure's number by its order of first appearance in the node.
-}
normalize : Mono.MonoGraph -> Normalized
normalize (Mono.MonoGraph g) =
    let
        symOf : Int -> String
        symOf =
            StableNames.symbolOf g.registry

        ranks : Dict String Int
        ranks =
            Array.toIndexedList g.nodes
                |> List.filterMap
                    (\( i, n ) ->
                        case n of
                            Just _ ->
                                Just (symOf i)

                            Nothing ->
                                Nothing
                    )
                |> List.sort
                |> List.indexedMap (\r s -> ( s, r ))
                |> Dict.fromList

        rank : Int -> Int
        rank sid =
            Dict.get (symOf sid) ranks |> Maybe.withDefault (-1)

        lam : Mono.LambdaId -> Dict Int Int -> ( Mono.LambdaId, Dict Int Int )
        lam (Mono.AnonymousLambda home i) seen =
            case Dict.get i seen of
                Just k ->
                    ( Mono.AnonymousLambda home k, seen )

                Nothing ->
                    ( Mono.AnonymousLambda home (Dict.size seen), Dict.insert i (Dict.size seen) seen )

        rewrite : Dict Int Int -> Mono.MonoExpr -> ( Maybe Mono.MonoExpr, Dict Int Int )
        rewrite seen e =
            case e of
                Mono.MonoVarGlobal r s t ->
                    ( Just (Mono.MonoVarGlobal r (rank s) t), seen )

                Mono.MonoClosure info body t ->
                    let
                        ( l, seen1 ) =
                            lam info.lambdaId seen
                    in
                    ( Just (Mono.MonoClosure { info | lambdaId = l } body t), seen1 )

                _ ->
                    ( Nothing, seen )

        ex : Mono.MonoExpr -> Mono.MonoExpr
        ex e =
            Tuple.first (Traverse.traverseExpr rewrite Dict.empty e)

        node : Mono.MonoNode -> Mono.MonoNode
        node n =
            case n of
                Mono.MonoDefine e t ->
                    Mono.MonoDefine (ex e) t

                Mono.MonoTailFunc ps e t ->
                    Mono.MonoTailFunc ps (ex e) t

                Mono.MonoPortIncoming e t ->
                    Mono.MonoPortIncoming (ex e) t

                Mono.MonoPortOutgoing e t ->
                    Mono.MonoPortOutgoing (ex e) t

                _ ->
                    n

        mainSym =
            case g.main of
                Mono.StaticMain s ->
                    symOf s
    in
    { main = mainSym
    , specs =
        Array.toIndexedList g.nodes
            |> List.filterMap (\( i, n ) -> Maybe.map (\x -> ( symOf i, node x )) n)
            |> Dict.fromList
    }


{-| Describes one difference between two normalized graphs, for the failure message: `main`, then
the set of symbols, then the first symbol whose nodes differ.
-}
firstDifference : Normalized -> Normalized -> String
firstDifference a b =
    if a.main /= b.main then
        "main " ++ a.main ++ " vs " ++ b.main

    else if Dict.keys a.specs /= Dict.keys b.specs then
        "spec symbols differ"

    else
        Dict.toList a.specs
            |> List.filter (\( k, v ) -> Dict.get k b.specs /= Just v)
            |> List.head
            |> Maybe.map (\( k, _ ) -> "spec " ++ k)
            |> Maybe.withDefault "?"
