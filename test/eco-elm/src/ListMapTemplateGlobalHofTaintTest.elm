module ListMapTemplateGlobalHofTaintTest exposing (main)

{-| `List.map` in eco's native code calls its callback on the first element first, even when the
callback has a visible effect that it reaches through a top-level higher-order function.

The callback calls `applyTwice 1 sorter`, which applies `sorter` once, and `sorter` sorts with
`loggingCompare`, which logs its first argument. The inner lists are `[ 1, 1 ]` and `[ 2, 2 ]`, so
the number logged names the list being sorted whichever way round the comparator receives its
arguments. The CHECK lines expect the log for `[ 1, 1 ]` with the log for `[ 2, 2 ]` on the next
line, and the sorted lists.

The order differs from stock Elm, where `List.map` is a `List.foldr` and a list this short is
mapped from its last element.

-}

-- CHECK: cmp: 1
-- CHECK-NEXT: cmp: 2
-- CHECK: sorted: [[1,1],[2,2]]

import Html exposing (text)


{-| Compares two Ints after logging the first.
-}
loggingCompare : Int -> Int -> Order
loggingCompare a b =
    let
        _ =
            Debug.log "cmp" a
    in
    compare a b


{-| Returns `v` unchanged when `k` is over 1000, `h` applied twice to `v` when
`k` is even, and `h` applied once otherwise.
-}
applyTwice : Int -> (List Int -> List Int) -> List Int -> List Int
applyTwice k h v =
    if k > 1000 then
        v

    else if modBy 2 k == 0 then
        h (h v)

    else if k < 0 then
        h v

    else
        h v


main : Html.Html msg
main =
    let
        cmp : Int -> Int -> Order
        cmp =
            loggingCompare

        sorter : List Int -> List Int
        sorter =
            \ys -> List.sortWith cmp ys

        sorted =
            List.map (\x -> applyTwice 1 sorter x) [ [ 1, 1 ], [ 2, 2 ] ]

        _ =
            Debug.log "sorted" sorted
    in
    text "done"
