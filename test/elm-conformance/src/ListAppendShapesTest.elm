module ListAppendShapesTest exposing (main)

{-| `++` on lists, which compiled native code does with a loop of its own instead of a kernel call.

eco holds a list as cons cells, as chunks of many elements, or as a mix. The loop has to walk any of
these on its left side, and copies a left side of four or more elements into chunks of up to 510. An
error at the end of a chunk would lose or repeat elements. The rows are:

  - `small`, `medium` and `large`: a list of 0 to 9, 509 to 511 or 1021 elements, cut in half and
    joined again, checked by its length, a weighted checksum and `==`;
  - `shapes`: a left side of cons cells, of chunks (which `List.reverse` builds), of what
    `List.drop` leaves of a chunk, of a mix, and empty, against a right side of cells, of chunks and
    empty, each checked by `==`;
  - `kinds`: Float, Char and String elements;
  - `nested` and `folded`: `++` inside `++` and inside a fold, checked by length and sum.

The expected values are recorded from Elm on node.

-}

-- CHECK: small: [(0,0,True),(1,1,True),(2,5,True),(3,14,True)]
-- CHECK: medium: [(4,30,True),(5,55,True),(6,91,True),(7,140,True),(8,204,True),(9,285,True)]
-- CHECK: large: [(509,44087035,True),(510,44347135,True),(511,44608256,True),(1021,355298811,True)]
-- CHECK: shapes: [True,True,True,True,True,True]
-- CHECK: kinds: ([1.5,2.5,3.5],['a','b','c','d'],["x","y","z","w"])
-- CHECK: nested: (30,465)
-- CHECK: folded: (100,5050)


{-| Returns the sum of each element times its position from 1, so that a change of order shows.
-}
checksum : List Int -> Int
checksum xs =
    List.foldl (\x ( i, acc ) -> ( i + 1, acc + i * x )) ( 1, 0 ) xs |> Tuple.second


{-| Joins the two halves of the numbers 1 to `n`, and returns the result's length, its checksum and
whether it equals the whole list.
-}
case_ : Int -> ( Int, Int, Bool )
case_ n =
    let
        k =
            n // 2

        left =
            List.range 1 k

        right =
            List.range (k + 1) n

        r =
            left ++ right
    in
    ( List.length r, checksum r, r == List.range 1 n )


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    cells =
                        List.range 1 600

                    chunk =
                        List.reverse (List.reverse cells)

                    dropped =
                        List.drop 5 chunk

                    rightCells =
                        List.range 601 700

                    rightChunk =
                        List.reverse (List.reverse rightCells)

                    expect a b =
                        List.range a b

                    _ =
                        Debug.log "small" (List.map case_ [ 0, 1, 2, 3 ])

                    _ =
                        Debug.log "medium" (List.map case_ [ 4, 5, 6, 7, 8, 9 ])

                    _ =
                        Debug.log "large" (List.map case_ [ 509, 510, 511, 1021 ])

                    _ =
                        Debug.log "shapes"
                            [ cells ++ rightCells == expect 1 700
                            , chunk ++ rightCells == expect 1 700
                            , dropped ++ rightChunk == expect 6 700
                            , (List.take 3 cells ++ dropped) ++ rightChunk == (expect 1 3 ++ expect 6 700)
                            , [] ++ chunk == cells
                            , chunk ++ [] == cells
                            ]

                    _ =
                        Debug.log "kinds" ( [ 1.5 ] ++ [ 2.5, 3.5 ], [ 'a', 'b' ] ++ [ 'c', 'd' ], [ "x" ] ++ [ "y", "z" ] ++ [ "w" ] )

                    _ =
                        Debug.log "nested"
                            (let
                                r =
                                    List.range 1 10 ++ (List.range 11 20 ++ List.range 21 30)
                             in
                             ( List.length r, List.sum r )
                            )

                    _ =
                        Debug.log "folded"
                            (let
                                r =
                                    List.foldl (\i acc -> acc ++ [ i ]) [] (List.range 1 100)
                             in
                             ( List.length r, List.sum r )
                            )
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
