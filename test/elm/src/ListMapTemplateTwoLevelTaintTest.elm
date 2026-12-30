module ListMapTemplateTwoLevelTaintTest exposing (main)

{-| eco calls the callback of `List.map` on the first element first, whatever the callback does.
A fold keeps elm/core's order, because its result depends on it. The order of a map shows in
`Debug.log` output, and there eco differs from stock Elm, whose `List.map` is a `List.foldr` and, on
a list this short, starts from the last element.

Here the callback `\x -> hof sorter x` passes a logging sorter to a top-level function that applies
it, so the log is two calls away. The inner lists are `[1, 1]` and `[2, 2]`, so the number logged
names the list being sorted, whichever way round `List.sortWith` passes the arguments. The log for
`[1, 1]` must be immediately followed by the log for `[2, 2]`, and the sorted lists are unchanged.

-}

-- CHECK: cmp: 1
-- CHECK-NEXT: cmp: 2
-- CHECK: sorted: [[1,1],[2,2]]

import Html exposing (text)


{-| Compares two integers with `compare`, logging the first.
-}
loggingCompare : Int -> Int -> Order
loggingCompare a b =
    let
        _ =
            Debug.log "cmp" a
    in
    compare a b


{-| Applies `h` to `v`.
-}
hof : (List Int -> List Int) -> List Int -> List Int
hof h v =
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
            List.map (\x -> hof sorter x) [ [ 1, 1 ], [ 2, 2 ] ]

        _ =
            Debug.log "sorted" sorted
    in
    text "done"
