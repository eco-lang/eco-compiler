module ListAppendConsTailTest exposing (main)

{-| `xs ++ ys` copies xs and shares ys. When ys starts with cons cells, the copy's length is counted only for a
chunked result (plans/native-perf-gaps-from-jvm-study.md P3.6): a short xs is cons cells and does not walk ys, a
long one is a chunk whose logical length includes all of ys. Each result's length and sum are checked, and
`List.length` of a chunk reads that logical length.

-}

-- CHECK: short: (10003,50005006)
-- CHECK: long: (10010,50005055)
-- CHECK: mixed: (10101,50006717)
-- CHECK: drop: (5010,12552555)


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
