module G exposing (P(..), g)


type P
    = P Int (List Int)


g : ( Int, Int ) -> Int -> P
g pr n =
    let
        ( a, b ) =
            pr
    in
    if n > 1000 then
        g ( b, a ) (n - 2)

    else
        P (a * 3) [ a, n ]
