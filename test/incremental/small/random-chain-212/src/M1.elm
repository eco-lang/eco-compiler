module M1 exposing (..)

import Dict
import M0
import T0


unused : Int
unused =
    0


f3 : Int -> Int -> ( Int, Int )
f3 n m =
    if n <= 0 then
        ( M0.f11
            ( n + 3
            , case M0.f8 n n of
                ( a1, b1 ) ->
                    a1 * 2 - b1
            )
            (case M0.f8 m m of
                ( a1, b1 ) ->
                    a1 * 2 - b1
            )
        , String.length (String.repeat (modBy 5 2) "b")
        )

    else if modBy 3 m == 1 then
        ( M0.f11 ( List.sum (List.map (\w1 -> 1) (List.range 0 (modBy 4 7))), m * m ) (m - m)
        , case M0.f8 n 5 of
            ( a1, b1 ) ->
                a1 * 2 - b1
        )

    else
        M0.f8 (M0.f11 ( String.length (String.repeat (modBy 5 m) "b"), M0.f11 ( m, n ) m ) (M0.f10 (\z1 -> m) 4)) (M0.f11 ( m, n ) n)


f5 : Int -> Int
f5 n =
    M0.f11
        ( case M0.f12 n 5 of
            ( a1, b1 ) ->
                a1 * 2 - b1
        , n
        )
        (case M0.f8 5 7 of
            ( a1, b1 ) ->
                a1 * 2 - b1
        )
