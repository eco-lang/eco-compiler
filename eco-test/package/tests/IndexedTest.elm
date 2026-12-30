module IndexedTest exposing (suite)

{-| Tests of `Test.Indexed`: labels, sizes, the empty suite, and that running index `i` alone gives
the same labels and the same fuzz seed as running it inside `toTest` after other tests. eco-test's
worker does the first (`Test.concat [ testAt i ]`), and a runner that does not know indexed suites,
such as elm-test-rs, does the second. If they differed, eco-test's JavaScript workers would fuzz a
test with other inputs than elm-test-rs does under the same seed.

Seeds are compared through a fuzz test that fails on a sparse set of inputs. The input it reports
(`given`, after shrinking to a local minimum) depends on where the fuzzer started, so equal `given`
texts are taken to mean equal seeds. A run under another seed is checked to report other inputs, so
the comparison can tell seeds apart.

Runs under stock Elm: `elm-test-rs --project eco-test/package`.

-}

import Expect exposing (Expectation)
import Fuzz
import Random
import Test exposing (Test, describe, test)
import Test.Indexed as Indexed exposing (IndexedSuite)
import Test.Runner


{-| A suite of five passing tests, for the tests of labels and sizes.
-}
squares : IndexedSuite
squares =
    Indexed.indexed "squares" 5
        (\i -> test "non-negative" (\_ -> Expect.atLeast 0 (i * i)))


{-| Fails for about one input in 40, chosen by a non-linear hash of the input and the index.
-}
sparse : IndexedSuite
sparse =
    Indexed.indexed "sparse" 6
        (\i ->
            Test.fuzz (Fuzz.intRange 0 100000000)
                "hash"
                (\n ->
                    if modBy 40 (modBy 1000003 (n * n * 31 + n * 17 + i * 7919)) == 0 then
                        Expect.fail "sparse"

                    else
                        Expect.pass
                )
        )


{-| Returns whether `m` is `Nothing`.
-}
isNothing : Maybe a -> Bool
isNothing m =
    case m of
        Nothing ->
            True

        Just _ ->
            False


{-| Returns the labels of every runner of `t` under `seed`, innermost first, each with the `given`
texts of its failures. An invalid test has no runners here.
-}
outcomes : Int -> Test -> List ( List String, List (Maybe String) )
outcomes seed t =
    let
        runners =
            case Test.Runner.fromTest 100 (Random.initialSeed seed) t of
                Test.Runner.Plain rs ->
                    rs

                Test.Runner.Only rs ->
                    rs

                Test.Runner.Skipping rs ->
                    rs

                Test.Runner.Invalid _ ->
                    []
    in
    List.map
        (\r ->
            ( r.labels
            , r.run ()
                |> List.filterMap Test.Runner.getFailureReason
                |> List.map .given
            )
        )
        runners


{-| Returns the outcomes of index `i` run by itself, as eco-test's worker runs it, or `[]` when `i`
is outside the suite.
-}
alone : Int -> IndexedSuite -> Int -> List ( List String, List (Maybe String) )
alone seed s i =
    case Indexed.testAt i s of
        Just t ->
            outcomes seed (Test.concat [ t ])

        Nothing ->
            []


{-| Returns the outcomes of index `i` when the whole suite runs after a plain test, found by their
labels.
-}
inRoot : Int -> IndexedSuite -> Int -> List ( List String, List (Maybe String) )
inRoot seed s i =
    outcomes seed (Test.concat [ test "plain before" (\_ -> Expect.pass), Indexed.toTest s ])
        |> List.filter (\( labels, _ ) -> List.reverse labels |> List.head |> (==) (Just (Indexed.label i s)))


{-| The tests of labels, sizes, `testAt` and `toTest`, then those of the seeds.
-}
suite : Test
suite =
    describe "Test.Indexed"
        [ test "label" <|
            \_ -> Expect.equal [ "squares #0", "squares #4" ] [ Indexed.label 0 squares, Indexed.label 4 squares ]
        , test "label of an unnamed suite" <|
            \_ -> Expect.equal "#3" (Indexed.label 3 (Indexed.indexed "" 4 (\_ -> test "t" (\_ -> Expect.pass))))
        , test "name and size" <|
            \_ -> Expect.equal ( "squares", 5 ) ( Indexed.name squares, Indexed.size squares )
        , test "a negative size is 0" <|
            \_ -> Expect.equal 0 (Indexed.size (Indexed.indexed "neg" -3 (\_ -> test "t" (\_ -> Expect.pass))))
        , test "testAt outside the range" <|
            \_ ->
                Expect.equal [ True, True, False ]
                    (List.map (\i -> isNothing (Indexed.testAt i squares)) [ -1, 5, 0 ])
        , test "testAt labels" <|
            \_ -> Expect.equal [ ( [ "non-negative", "squares #2" ], [] ) ] (alone 1 squares 2)
        , test "toTest gives one runner per index, labelled as testAt's" <|
            \_ ->
                outcomes 1 (Indexed.toTest squares)
                    |> List.map Tuple.first
                    |> Expect.equal (List.map (\i -> [ "non-negative", "squares #" ++ String.fromInt i ]) (List.range 0 4))
        , test "toTest of an empty suite is Test.concat [] (one failing runner)" <|
            \_ ->
                case Test.Runner.fromTest 100 (Random.initialSeed 1) (Indexed.toTest (Indexed.indexed "none" 0 (\_ -> test "t" (\_ -> Expect.pass)))) of
                    Test.Runner.Plain [ r ] ->
                        r.run ()
                            |> List.filterMap Test.Runner.getFailureReason
                            |> List.map .description
                            |> Expect.equal [ "This `concat` has no tests in it. Let's give it some!" ]

                    _ ->
                        Expect.fail "expected one plain runner"
        , describe "seeds"
            (List.map
                (\i ->
                    test ("index " ++ String.fromInt i ++ " alone and in the root") <|
                        \_ ->
                            let
                                a =
                                    alone 42 sparse i
                            in
                            Expect.all
                                [ \_ -> Expect.equal (inRoot 42 sparse i) a
                                , \_ -> Expect.equal [ [ "hash", Indexed.label i sparse ] ] (List.map Tuple.first a)
                                , \_ ->
                                    Expect.equal [ 1 ] (List.map (Tuple.second >> List.length) a)
                                        |> Expect.onFail "the fuzz test should fail once (100 runs, about 1 in 40 inputs fail)"
                                ]
                                ()
                )
                (List.range 0 5)
                ++ [ test "another seed reports other inputs" <|
                        \_ ->
                            List.map (alone 42 sparse) (List.range 0 5)
                                |> Expect.notEqual (List.map (alone 43 sparse) (List.range 0 5))
                   ]
            )
        ]
