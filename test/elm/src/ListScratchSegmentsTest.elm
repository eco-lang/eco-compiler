module ListScratchSegmentsTest exposing (main)

{-| A list the scratch-stack templates build that is too long for one chunk chain (`chunkChainFits`, a quarter of
the nursery) is built as several chains, linked from the tail end (plans/native-perf-gaps-from-jvm-study.md
P4.1). Twelve million Ints need at least two chains under the default nursery ceiling. The length, the sum, both
ends and stretches around every place a chain boundary may fall are checked, so the elements are in order across
the boundaries.

-}

-- CHECK: range: (12000000,72000006000000)
-- CHECK: ends: ([1,2,3],[11999999,12000000])
-- CHECK: around: [[2999999,3000000,3000001],[5999999,6000000,6000001],[8999999,9000000,9000001]]
-- CHECK: foldr: 12000000


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    n =
                        12000000

                    range =
                        List.range 1 n

                    around k =
                        List.take 3 (List.drop (k - 2) range)

                    _ =
                        Debug.log "range" ( List.length range, List.sum range )

                    _ =
                        Debug.log "ends" ( List.take 3 range, List.drop (n - 2) range )

                    _ =
                        Debug.log "around" (List.map around [ 3000000, 6000000, 9000000 ])

                    _ =
                        Debug.log "foldr" (List.foldr (\x m -> max x m) 0 range)
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
