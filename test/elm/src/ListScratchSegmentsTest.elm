module ListScratchSegmentsTest exposing (main)

{-| A very long list keeps all its elements, in order.


## eco

Native code collects the elements a loop builds on the list scratch stack, and makes a chain of
chunks from them at the end. One chain may take at most a quarter of the nursery (`chunkChainFits`),
so a longer list is built as several chains, linked from the tail end. A fault there would lose,
repeat or misplace elements where two chains meet.

Twelve million Ints need more than one chain under the default limit on the nursery's size. With the
nursery at that limit the chains hold three million elements each, and the `around` line reads the
elements on both sides of each place where two of them meet. A smaller nursery gives more chains,
and then only some of those places are read. The other lines check the length, the sum, both ends,
and the largest element as found by `List.foldr`.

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
