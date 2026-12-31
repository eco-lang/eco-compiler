module M5 exposing (..)

import M1


unused : Int
unused =
    0


f1 : a -> List a -> List a
f1 a xs =
    List.reverse (a :: xs)


f6 : ( Int, Int ) -> Int -> Int
f6 p n =
    if n <= 3 then
        Tuple.first p

    else
        case p of
            ( a, b ) ->
                (String.length (String.repeat (modBy 5 (M1.f2 ( b, a ) n)) "b"))


f7 : ( Int, Int ) -> Int -> Int
f7 p n =
    if n <= 2 then
        List.length [ p, p ]

    else
        case p of
            ( a, b ) ->
                ((M1.f2 ( n, n ) n) - (M1.f2 ( b, a ) a))
