module M5 exposing (..)

import Dict
import M0
import M1
import M2
import M3
import M4
import T0


unused : Int
unused =
    0


f2 : Int -> Int -> ( Int, Int )
f2 n m =
    if n <= 0 then
        M3.f14 (M3.f12 (M3.f0 (\z1 -> 9) n)) (M3.f12 m)

    else if modBy 3 m == 1 then
        List.foldl (\i74 acc -> acc) ( n, m ) (List.range 0 (modBy 3 m))

    else
        ( List.sum (M4.f9 [ M3.f4 (\z1 -> z1) n, m * n ])
        , case M3.f8 4 m of
            ( a1, b1 ) ->
                a1 * 2 - b1
        )


f10 : List comparable -> Int
f10 xs =
    Dict.size (Dict.fromList (List.map (\x -> ( x, 1 )) xs))


f15 : (Int -> Int) -> Int -> Int
f15 f n =
    if n <= 1 then
        f n

    else
        f15 f (n - 1)
            - f
                (case f2 (8 + 7) (M0.f3 (\z1 -> 2) n) of
                    ( a2, b2 ) ->
                        a2 * 2 - b2
                )
