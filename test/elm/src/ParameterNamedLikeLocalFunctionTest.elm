module ParameterNamedLikeLocalFunctionTest exposing (main)

{-| `applyAll` is inlined where the local function `f` is in scope, and its lambda has a parameter `f` of its own, which takes one argument
where the local function takes two. The compiler called the parameter as if it were the local function, so the list held the addresses of
closures instead of the numbers 8 and -6.
-}

-- CHECK: t: [25,8,16,7,8,-6,156,306]

import Html


applyAll : (List Int -> List Int) -> List (Int -> Int) -> List Int
applyAll g functions =
    g (List.map (\f -> f 1) functions)


t : Int -> List Int -> List Int
t v items =
    let
        f a b =
            a * v + b
    in
    if v > 9 then
        t (v - 5) items ++ [ f v v ]

    else
        f 3 4 :: List.map2 f items items ++ applyAll (\list -> v :: list) [ \p -> p + v, \p -> p - v ]


main : Html.Html msg
main =
    let
        _ =
            Debug.log "t" (t 17 [ 1, 2 ])
    in
    Html.text ""
