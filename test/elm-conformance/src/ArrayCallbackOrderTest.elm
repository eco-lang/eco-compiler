module ArrayCallbackOrderTest exposing (main)

{-| The order in which `Array.map`, `indexedMap`, `initialize`, `foldl` and `foldr` call their
function, seen through `Debug.log`.

Each runs over an array of 3 elements, which is only a tail, and one of 40, which is a full leaf of
32 and a tail of 8, so both the tree and the tail are walked. On the 40-element arrays every seventh
element is logged, which still shows the order. `initialize` and `indexedMap` do the tail first. The
`results` row prints the results, so that a function applied to the wrong element shows there even
if the order is right. `toList` and `toIndexedList` take no function, and only their results are
checked.

The expected values are recorded from Elm on node.

-}

-- CHECK: map-small: 10
-- CHECK-NEXT: map-small: 20
-- CHECK-NEXT: map-small: 30
-- CHECK: map-big: 0
-- CHECK-NEXT: map-big: 21
-- CHECK-NEXT: map-big: 42
-- CHECK-NEXT: map-big: 63
-- CHECK-NEXT: map-big: 84
-- CHECK-NEXT: map-big: 105
-- CHECK: init-small: 0
-- CHECK-NEXT: init-small: 1
-- CHECK-NEXT: init-small: 2
-- CHECK: init-big: 175
-- CHECK-NEXT: init-big: 0
-- CHECK-NEXT: init-big: 35
-- CHECK-NEXT: init-big: 70
-- CHECK-NEXT: init-big: 105
-- CHECK-NEXT: init-big: 140
-- CHECK: imap-small: 10
-- CHECK-NEXT: imap-small: 120
-- CHECK-NEXT: imap-small: 230
-- CHECK: imap-big: 35105
-- CHECK-NEXT: imap-big: 0
-- CHECK-NEXT: imap-big: 7021
-- CHECK-NEXT: imap-big: 14042
-- CHECK-NEXT: imap-big: 21063
-- CHECK-NEXT: imap-big: 28084
-- CHECK: foldr-small: 30
-- CHECK-NEXT: foldr-small: 80
-- CHECK-NEXT: foldr-small: 170
-- CHECK: foldr-big: 555
-- CHECK-NEXT: foldr-big: 1206
-- CHECK-NEXT: foldr-big: 1710
-- CHECK-NEXT: foldr-big: 2067
-- CHECK-NEXT: foldr-big: 2277
-- CHECK-NEXT: foldr-big: 2340
-- CHECK: foldl-small: 10
-- CHECK-NEXT: foldl-small: 40
-- CHECK-NEXT: foldl-small: 110
-- CHECK: foldl-big: 0
-- CHECK-NEXT: foldl-big: 84
-- CHECK-NEXT: foldl-big: 315
-- CHECK-NEXT: foldl-big: 693
-- CHECK-NEXT: foldl-big: 1218
-- CHECK-NEXT: foldl-big: 1890
-- CHECK: results: (([10,20,30],2340,[10,120,230]),(782340,[0,1,2],3900),((110,2340),(170,2340)))
-- CHECK: toList: [11,21,31]
-- CHECK: toIndexedList: [(0,0),(1,3),(2,6)]

import Array exposing (Array)


{-| Three elements, all in the tail.
-}
small : Array Int
small =
    Array.fromList [ 10, 20, 30 ]


{-| Forty elements, the multiples of 3 from 0: one full leaf and a tail of 8.
-}
big : Array Int
big =
    Array.initialize 40 (\i -> i * 3)


{-| Returns `x`, logging it under `tag` when `key` is a multiple of 7.
-}
logEvery : String -> Int -> Int -> Int
logEvery tag key x =
    if modBy 7 key == 0 then
        Debug.log tag x

    else
        x


main : Program () () ()
main =
    let
        mapSmall =
            Array.map (Debug.log "map-small") small

        mapBig =
            Array.map (\x -> logEvery "map-big" x x) big

        imapSmall =
            Array.indexedMap (\i x -> Debug.log "imap-small" (i * 100 + x)) small

        imapBig =
            Array.indexedMap (\i x -> logEvery "imap-big" i (i * 1000 + x)) big

        initSmall =
            Array.initialize 3 (Debug.log "init-small")

        initBig =
            Array.initialize 40 (\i -> logEvery "init-big" i (i * 5))

        foldlSmall =
            Array.foldl (\x acc -> Debug.log "foldl-small" (acc * 2 + x)) 0 small

        foldlBig =
            Array.foldl (\x acc -> logEvery "foldl-big" x (acc + x)) 0 big

        foldrSmall =
            Array.foldr (\x acc -> Debug.log "foldr-small" (acc * 2 + x)) 0 small

        foldrBig =
            Array.foldr (\x acc -> logEvery "foldr-big" x (acc + x)) 0 big

        _ =
            Debug.log "results"
                ( ( Array.toList mapSmall, List.sum (Array.toList mapBig), Array.toList imapSmall )
                , ( List.sum (Array.toList imapBig), Array.toList initSmall, List.sum (Array.toList initBig) )
                , ( ( foldlSmall, foldlBig ), ( foldrSmall, foldrBig ) )
                )

        _ =
            Debug.log "toList" (Array.toList (Array.map (\x -> x + 1) small))

        _ =
            Debug.log "toIndexedList" (List.take 3 (Array.toIndexedList big))
    in
    Platform.worker { init = \_ -> ( (), Cmd.none ), update = \_ m -> ( m, Cmd.none ), subscriptions = \_ -> Sub.none }
