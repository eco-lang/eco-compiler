module ListMapTemplateOrderTest exposing (main)

{-| Checks that `List.map` with a callback that calls `Debug.log` logs the elements
from last to first.

elm/core defines `List.map` with `List.foldr`, which, on a list this short,
applies the callback to the last element first. Mapping
`\x -> Debug.log "m" x` over `["a", "b", "c", "d", "e"]` therefore logs `"e"`
through `"a"` in that order, and the mapped list keeps all five elements.

eco now calls a `List.map` callback first element first whatever it does (plans/eco-span-05 D1,
SPAN_014): only folds keep elm/core's order, so the `Debug.log` lines below come in list order, the
reverse of stock Elm's.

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
