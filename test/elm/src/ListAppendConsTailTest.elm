module ListAppendConsTailTest exposing (main)

{-| `xs ++ ys` copies `xs` and shares `ys`. A copy of fewer than four elements is made of cons
cells, and a longer one of chunks, objects that hold a run of elements and the length of the whole
list from there on. That length has to include all of `ys`, which here starts with cons cells that
must be counted. A wrong count would show in `List.length` of the result.

The length and the sum of each result are checked, for a copy of three elements (`short`), one of
ten (`long`), 33 appends of one or five elements (`mixed`), and `long` with 5,000 elements dropped.
A short copy is also meant not to walk `ys`, which these results cannot show.

-}

-- CHECK: short: (10003,50005006)
-- CHECK: long: (10010,50005055)
-- CHECK: mixed: (10101,50006717)
-- CHECK: drop: (5010,12552555)


{-| Returns the numbers `n` down to 1, built with `::` so that the list is made of cons cells.
-}
consList : Int -> List Int
consList n =
    List.foldl (\x acc -> x :: acc) [] (List.range 1 n)


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    base =
                        consList 10000

                    short =
                        [ 1, 2, 3 ] ++ base

                    long =
                        List.range 1 10 ++ base

                    mixed =
                        List.foldl (\i acc -> if modBy 2 i == 0 then [ i ] ++ acc else [ i, i, i, i, i ] ++ acc) base (List.range 1 33)

                    dropped =
                        List.drop 5000 long

                    _ =
                        Debug.log "short" ( List.length short, List.sum short )

                    _ =
                        Debug.log "long" ( List.length long, List.sum long )

                    _ =
                        Debug.log "mixed" ( List.length mixed, List.sum mixed )

                    _ =
                        Debug.log "drop" ( List.length dropped, List.sum dropped )
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
