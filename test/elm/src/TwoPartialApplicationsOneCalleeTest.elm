module TwoPartialApplicationsOneCalleeTest exposing (main)

{-| `ap2` gets a partial application of the top-level function `three` in one call and one of the local lambda `g` in another. The
calls return -7.

## eco

The two partial applications share a lambda set, that of the parameter of `ap2`. The type of `g 3` was read from it before `g 3`
had written its member (`translateLocalMultiCall` in compiler/src/Compiler/Monomorphize/Solver/Translate.elm), so it
named `three` alone, and the optimized program called `three` for `g 3` and printed -10 (LSS\_045).

-}

-- CHECK: a: -7

import Html


three : Int -> Int -> Int -> Int
three a b c =
    a * b - c


ap2 : (Int -> Int -> Int) -> Int -> Int
ap2 k y =
    k y 3 - k 2 y


t : Int -> Int
t v =
    let
        g =
            \_ _ _ -> 1
    in
    ap2 (three 2) (List.sum (List.map (\_ -> ap2 (g 3) 2) [ v ]))


main : Html.Html msg
main =
    let
        _ =
            Debug.log "a" (t 1)
    in
    Html.text ""
