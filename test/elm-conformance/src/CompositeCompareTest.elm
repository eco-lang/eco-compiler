module CompositeCompareTest exposing (main)

{-| `compare`, `<`, `<=`, `>` and `>=` on tuples and lists of comparables, which compiled native
code compares inline, part by part, where the type is known.

The operands reach the comparison as function arguments, through `List.map2` and the `Dict` and
`Set` functions, so that each is a heap value, the case the inline sequence is for. The `compare`
rows cover:

  - pairs and triples of Int, Float, Char and String, with `""` against non-empty Strings, and
    nested pairs;
  - lists: empty, a proper prefix, equal, and long ones, where `List.reverse` applied twice gives
    the chunked form of a list;
  - lists of pairs, of lists and of Strings.

`ops` and `listOps` check the four operators, on pairs of Ints and on lists of Ints. The last rows
use pairs and lists as `Dict` keys, pairs of Floats in a `Set`, and `List.sortWith compare`.

There is no NaN here: eco's `compare` puts NaN above every number and equal to itself, which
JavaScript does not.

The expected values are recorded from Elm on node.

-}

-- CHECK: pairs: [LT,GT,EQ,LT,GT,EQ]
-- CHECK: floats: [LT,GT,EQ,EQ,LT]
-- CHECK: chars: [LT,EQ,GT,LT]
-- CHECK: strings: [LT,GT,EQ,LT,GT,LT]
-- CHECK: triples: [LT,GT,EQ,GT]
-- CHECK: nested: [LT,GT,EQ,LT]
-- CHECK: lists: [LT,GT,EQ,LT,GT,EQ,LT]
-- CHECK: listPairs: [LT,GT,EQ]
-- CHECK: listLists: [LT,GT,EQ,LT]
-- CHECK: listStrings: [LT,GT,EQ]
-- CHECK: long: [EQ,LT,GT,LT]
-- CHECK: ops: [[True,True,False,False],[False,True,False,True],[False,False,True,True]]
-- CHECK: listOps: [[True,True,False,False],[False,True,False,True],[False,False,True,True]]
-- CHECK: dictPairs: [((0,'a'),3),((0,'b'),1),((1,'a'),2),((2,'c'),1)]
-- CHECK: dictLists: [([],1),([1],2),([1,2],1),([2],1)]
-- CHECK: setFloats: [(-1.5,2),(0,0),(0,1),(2.5,-3)]
-- CHECK: sorted: [(1,"a",'z'),(1,"b",'a'),(2,"",'q'),(2,"a",'a')]

import Dict
import Set


{-| Returns the results of `<`, `<=`, `>` and `>=`, in that order, for each two pairs at the same
place.
-}
ops : List ( Int, Int ) -> List ( Int, Int ) -> List (List Bool)
ops xs ys =
    List.map2 (\x y -> [ x < y, x <= y, x > y, x >= y ]) xs ys


{-| Returns what `ops` does, for lists of Ints instead of pairs.
-}
listOps : List (List Int) -> List (List Int) -> List (List Bool)
listOps xs ys =
    List.map2 (\x y -> [ x < y, x <= y, x > y, x >= y ]) xs ys


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    _ =
                        Debug.log "pairs"
                            (List.map2 compare
                                [ ( 1, 2 ), ( 2, 0 ), ( 3, 3 ), ( 1, 2 ), ( -1, 5 ), ( 0, 0 ) ]
                                [ ( 1, 3 ), ( 1, 9 ), ( 3, 3 ), ( 2, -9 ), ( -1, 4 ), ( 0, 0 ) ]
                            )

                    _ =
                        Debug.log "floats"
                            (List.map2 compare
                                [ ( 1.5, 2 ), ( 2, 0 ), ( 0, -0 ), ( 1 / 0, 1 ), ( -1 / 0, 0 ) ]
                                [ ( 1.5, 2.5 ), ( 1, 9 ), ( -0, 0 ), ( 1 / 0, 1 ), ( -1.0e300, 0 ) ]
                            )

                    _ =
                        Debug.log "chars"
                            (List.map2 compare
                                [ ( 'a', 'b' ), ( 'x', 'y' ), ( 'z', 'a' ), ( 'A', 'é' ) ]
                                [ ( 'a', 'c' ), ( 'x', 'y' ), ( 'y', 'z' ), ( 'A', '😀' ) ]
                            )

                    _ =
                        Debug.log "strings"
                            (List.map2 compare
                                [ ( "", "x" ), ( "b", "" ), ( "same", "same" ), ( "ab", "c" ), ( "é", "" ), ( "", "" ) ]
                                [ ( "a", "" ), ( "a", "zzz" ), ( "same", "same" ), ( "abc", "" ), ( "e", "" ), ( "", "a" ) ]
                            )

                    _ =
                        Debug.log "triples"
                            (List.map2 compare
                                [ ( 1, "a", 'x' ), ( 1, "b", 'a' ), ( 2, "", 'q' ), ( 2, "", 'r' ) ]
                                [ ( 1, "a", 'y' ), ( 1, "a", 'z' ), ( 2, "", 'q' ), ( 2, "", 'q' ) ]
                            )

                    _ =
                        Debug.log "nested"
                            (List.map2 compare
                                [ ( ( 1, 2 ), "x" ), ( ( 1, 3 ), "a" ), ( ( 0, 0 ), "" ), ( ( 5, 5 ), "a" ) ]
                                [ ( ( 1, 3 ), "a" ), ( ( 1, 2 ), "z" ), ( ( 0, 0 ), "" ), ( ( 5, 5 ), "b" ) ]
                            )

                    _ =
                        Debug.log "lists"
                            (List.map2 compare
                                [ [ 1, 2 ], [ 2 ], [ 1, 2, 3 ], [], [ 1, 2, 0 ], [], [ 1, 2 ] ]
                                [ [ 1, 3 ], [ 1, 9 ], [ 1, 2, 3 ], [ -5 ], [ 1, 2 ], [], [ 1, 2, 0 ] ]
                            )

                    _ =
                        Debug.log "listPairs"
                            (List.map2 compare
                                [ [ ( 1, "a" ), ( 2, "b" ) ], [ ( 1, "b" ) ], [ ( 0, "" ) ] ]
                                [ [ ( 1, "a" ), ( 2, "c" ) ], [ ( 1, "a" ), ( 9, "z" ) ], [ ( 0, "" ) ] ]
                            )

                    _ =
                        Debug.log "listLists"
                            (List.map2 compare
                                [ [ [ 1 ], [ 2 ] ], [ [ 1, 2 ] ], [ [], [ 3 ] ], [] ]
                                [ [ [ 1 ], [ 3 ] ], [ [ 1 ] ], [ [], [ 3 ] ], [ [] ] ]
                            )

                    _ =
                        Debug.log "listStrings"
                            (List.map2 compare
                                [ [ "a", "b" ], [ "b" ], [ "", "é" ] ]
                                [ [ "a", "c" ], [ "a", "z" ], [ "", "é" ] ]
                            )

                    long =
                        List.range 1 3000

                    chunked =
                        List.reverse (List.reverse long)

                    _ =
                        Debug.log "long"
                            (List.map2 compare
                                [ long, long, chunked, List.range 1 2999 ]
                                [ chunked, List.range 1 2999 ++ [ 3001 ], List.range 1 2999, chunked ]
                            )

                    _ =
                        Debug.log "ops" (ops [ ( 1, 2 ), ( 1, 2 ), ( 2, 0 ) ] [ ( 1, 3 ), ( 1, 2 ), ( 1, 5 ) ])

                    _ =
                        Debug.log "listOps" (listOps [ [ 1 ], [ 1, 2 ], [ 2 ] ] [ [ 1, 0 ], [ 1, 2 ], [ 1, 9, 9 ] ])

                    _ =
                        Debug.log "dictPairs"
                            (Dict.toList
                                (List.foldl
                                    (\k d -> Dict.update k (\v -> Just (Maybe.withDefault 0 v + 1)) d)
                                    Dict.empty
                                    [ ( 1, 'a' ), ( 0, 'a' ), ( 2, 'c' ), ( 0, 'b' ), ( 0, 'a' ), ( 1, 'a' ), ( 0, 'a' ) ]
                                )
                            )

                    _ =
                        Debug.log "dictLists"
                            (Dict.toList
                                (List.foldl
                                    (\k d -> Dict.update k (\v -> Just (Maybe.withDefault 0 v + 1)) d)
                                    Dict.empty
                                    [ [ 1, 2 ], [ 1 ], [], [ 2 ], [ 1 ] ]
                                )
                            )

                    _ =
                        Debug.log "setFloats"
                            (Set.toList (Set.fromList [ ( 0, 1 ), ( 2.5, -3 ), ( -1.5, 2 ), ( 0, 0 ), ( 0, 1 ), ( 2.5, -3 ) ]))

                    _ =
                        Debug.log "sorted"
                            (List.sortWith compare [ ( 2, "a", 'a' ), ( 1, "b", 'a' ), ( 2, "", 'q' ), ( 1, "a", 'z' ) ])
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
