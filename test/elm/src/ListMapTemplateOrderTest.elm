module ListMapTemplateOrderTest exposing (main)

{-| eco calls the callback of `List.map` on the first element first, whatever the callback does.
A fold keeps elm/core's order, because its result depends on it. The order of a map shows in
`Debug.log` output, and there eco differs from stock Elm, whose `List.map` is a `List.foldr` and, on
a list this short, starts from the last element.

Here the callback calls `Debug.log` directly. The `CHECK-NEXT` lines check that mapping it over
`["a", "b", "c", "d", "e"]` logs "a" through "e" in that order, and the length that the mapped list
keeps all five elements.

-}

-- CHECK: m: "a"
-- CHECK-NEXT: m: "b"
-- CHECK-NEXT: m: "c"
-- CHECK-NEXT: m: "d"
-- CHECK-NEXT: m: "e"
-- CHECK: len: 5

import Html exposing (text)


{-| Maps `Debug.log "m"` over `xs`, logging each element.
-}
logged : List String -> List String
logged xs =
    List.map (\x -> Debug.log "m" x) xs


main : Html.Html msg
main =
    let
        mapped =
            logged [ "a", "b", "c", "d", "e" ]

        _ =
            Debug.log "len" (List.length mapped)
    in
    text "done"
