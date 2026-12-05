module SortTemplatesTest exposing (main)

{-| `List.sortWith` as a template (plans/eco-span-06-eta-expand.md D3): a stable merge sort calling the
comparator directly. Stability (records with equal keys keep their order), lengths at the insertion-run and
segment boundaries (0, 1, 2, 16, 17, 509-511, 1021, 5000), `compare` as the comparator, a reversing
comparator, a comparator capturing an Int (ties broken by input order), and an allocating comparator over
5,000 elements (minor collections during the sort). Long results are checked through a checksum of the
order. Recorded from Elm on node.

-}

-- CHECK: stable: [1,3,5,0,2,4]
-- CHECK: small: [[],[3],[1,2],[1,2,3]]
-- CHECK: sizes: [(0,0),(1,1),(2,33),(16,813968),(17,232950),(509,883705),(510,395284),(511,254279),(1021,140944),(5000,858949)]
-- CHECK: reversed: (5000,455145)
-- CHECK: byMod: (1000,732934)
-- CHECK: strings: (5000,["1000","1001","1002","1003","1004"])


checksum : List Int -> Int
checksum xs =
    List.foldl (\x acc -> modBy 1000003 (acc * 31 + x + 1)) 0 xs


{-| `0 .. n - 1` shuffled: `i * 7919` mod `n`, a permutation for every `n` coprime to 7919. -}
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
