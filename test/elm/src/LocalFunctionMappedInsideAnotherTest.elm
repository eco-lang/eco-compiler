module LocalFunctionMappedInsideAnotherTest exposing (main)

{-| `u5` maps the local function `u3` over a list and does not use the result, and both are used at two types. The call
returns 4.

## eco

The lambda set of the function given to the inner `List.map` has to name the copy of `u3` that is passed. In the second copy
of `u5` it named that copy of `u5` itself, because the key under which a member is remembered
(`qualifiedRawKey` in compiler/src/Compiler/Monomorphize/Solver/Engine.elm) was the same number for the two, and the
optimized program called `u5` with the captures of `u3`: a segmentation fault (LSS\_038).

-}

-- CHECK: r: 4

import Html


fst_ : b -> c -> b
fst_ b _ =
    b


t : List a -> Int
t ls =
    let
        u2 =
            List.map (\q -> 1) [ 1, 2 ]

        u3 u4 =
            u4
    in
    let
        u5 u7 =
            let
                u8 =
                    List.map u3 ls
            in
            u7
    in
    List.length (u5 ls) + List.sum (List.map (\u7 -> fst_ (u5 1) u3) [ 1, 2 ])


main : Html.Html msg
main =
    let
        _ =
            Debug.log "r" (t [ 1, 2 ])
    in
    Html.text ""
