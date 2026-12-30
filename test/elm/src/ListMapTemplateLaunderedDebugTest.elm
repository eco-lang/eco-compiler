module ListMapTemplateLaunderedDebugTest exposing (main)

{-| eco calls the callback of `List.map` on the first element first, whatever the callback does.
A fold keeps elm/core's order, because its result depends on it. The order of a map shows in
`Debug.log` output, and there eco differs from stock Elm, whose `List.map` is a `List.foldr` and, on
a list this short, starts from the last element.

Here the callback `\x -> List.sortWith g x` never calls the logging function `g` itself: it passes
`g` to `List.sortWith`. The inner lists are `[1, 1]` and `[2, 2]`, so the number logged names the
list being sorted, whichever way round `List.sortWith` passes the arguments. The log for `[1, 1]`
must be immediately followed by the log for `[2, 2]`, and the sorted lists are unchanged.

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


{-| Sorts each inner list of `xs` with the comparator `g`, using `List.map`
over `List.sortWith`.
-}
sortEach : (Int -> Int -> Order) -> List (List Int) -> List (List Int)
sortEach g xs =
    List.map (\x -> List.sortWith g x) xs


main : Html.Html msg
main =
    let
        sorted =
            sortEach loggingCompare [ [ 1, 1 ], [ 2, 2 ] ]

        _ =
            Debug.log "sorted" sorted
    in
    text "done"
