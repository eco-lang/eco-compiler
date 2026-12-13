module P8Sort exposing (main)

{-| RA pattern P8: `List.sortWith` comparator (the kernel's merge sort), 1000 Ints. Calls: about
ITER x 8,700 comparisons.
-}

import Html exposing (text)


cmp : Int -> Int -> Order
cmp a b =
    compare (modBy 1009 (a * 37)) (modBy 1009 (b * 37))


loop : List Int -> Int -> Int -> Int
loop xs r acc =
    if r >= ITER then
        acc

    else
        loop xs (r + 1) (modBy 1000000007 (acc + List.foldl (\x s -> s * 7 + x) 0 (List.sortWith cmp xs)))


main =
    let
        _ =
            Debug.log "result" (loop (List.range 1 1000) 0 0)
    in
    text "done"
