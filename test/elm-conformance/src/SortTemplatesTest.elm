module SortTemplatesTest exposing (main)

{-| eco compiles `List.sortWith` to a merge sort in the calling code, which sorts runs of 16
elements by insertion before it merges them and builds the result in segments of up to 510 elements.
An error at one of those boundaries could lose, repeat or misplace an element. This program checks:

  - `stable`: records with equal keys keep their order.
  - `small`: lists of 0 to 3 elements, with `compare` itself as the comparator.
  - `sizes`: lengths at and around the boundaries, and 5,000.
  - `reversed`: a comparator with its arguments swapped.
  - `byMod`: a comparator that captures an Int, with many equal keys, which must keep input order.
  - `strings`: a comparator that allocates, over 5,000 elements, meant to have collections run
    during the sort. The length and the first five elements are checked.

The order of a long result is checked through its `checksum`. The expected output is what Elm gives
on node.

-}

-- CHECK: stable: [1,3,5,0,2,4]
-- CHECK: small: [[],[3],[1,2],[1,2,3]]
-- CHECK: sizes: [(0,0),(1,1),(2,33),(16,813968),(17,232950),(509,883705),(510,395284),(511,254279),(1021,140944),(5000,858949)]
-- CHECK: reversed: (5000,455145)
-- CHECK: byMod: (1000,732934)
-- CHECK: strings: (5000,["1000","1001","1002","1003","1004"])


{-| Returns a number that depends on the elements of `xs` and their order.
-}
checksum : List Int -> Int
checksum xs =
    List.foldl (\x acc -> modBy 1000003 (acc * 31 + x + 1)) 0 xs


{-| Returns `0` to `n - 1` in the order `i * 7919` mod `n`. This is a permutation for every `n`
coprime to 7919.
-}
shuffled : Int -> List Int
shuffled n =
    List.map (\i -> modBy n (i * 7919)) (List.range 0 (n - 1))


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    records =
                        List.indexedMap (\i k -> { k = k, i = i }) [ 2, 1, 2, 1, 2, 1 ]

                    _ =
                        Debug.log "stable" (List.map .i (List.sortWith (\a b -> compare a.k b.k) records))

                    _ =
                        Debug.log "small" (List.map (List.sortWith compare) [ [], [ 3 ], [ 2, 1 ], [ 3, 1, 2 ] ])

                    _ =
                        Debug.log "sizes"
                            (List.map
                                (\n ->
                                    let
                                        s =
                                            List.sortWith compare (shuffled n)
                                    in
                                    ( List.length s, checksum s )
                                )
                                [ 0, 1, 2, 16, 17, 509, 510, 511, 1021, 5000 ]
                            )

                    _ =
                        Debug.log "reversed"
                            (let
                                s =
                                    List.sortWith (\a b -> compare b a) (shuffled 5000)
                             in
                             ( List.length s, checksum s )
                            )

                    m =
                        String.length "seven!!"

                    _ =
                        Debug.log "byMod"
                            (let
                                s =
                                    List.sortWith (\a b -> compare (modBy m a) (modBy m b)) (List.range 0 999)
                             in
                             ( List.length s, checksum s )
                            )

                    _ =
                        Debug.log "strings"
                            (let
                                s =
                                    List.sortWith (\a b -> compare (String.fromInt a ++ "x") (String.fromInt b ++ "x")) (List.range 1 5000)
                             in
                             ( List.length s, List.map String.fromInt (List.take 5 s) )
                            )
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
