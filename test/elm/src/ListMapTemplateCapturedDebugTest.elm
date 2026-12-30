module ListMapTemplateCapturedDebugTest exposing (main)

{-| eco calls the callback of `List.map` on the first element first, whatever the callback does.
A fold keeps elm/core's order, because its result depends on it. The order of a map shows in
`Debug.log` output, and there eco differs from stock Elm, whose `List.map` is a `List.foldr` and, on
a list this short, starts from the last element.

Here the callback `\x -> g x` does not name `Debug`: it logs through a function value it was given.
The `CHECK-NEXT` lines check that mapping `[10, 20, 30]` logs 10, 20 and 30 in that order, and the
sum that the mapped values are unchanged.

-}

-- CHECK: g: 10
-- CHECK-NEXT: g: 20
-- CHECK-NEXT: g: 30
-- CHECK: sum: 60

import Html exposing (text)


{-| Maps `\x -> g x` over `xs`. It never names `Debug` itself; any logging
comes from the `g` it is given.
-}
mapWith : (Int -> Int) -> List Int -> List Int
mapWith g xs =
    List.map (\x -> g x) xs


main : Html.Html msg
main =
    let
        logger : Int -> Int
        logger =
            Debug.log "g"

        mapped =
            mapWith logger [ 10, 20, 30 ]

        _ =
            Debug.log "sum" (List.sum mapped)
    in
    text "done"
