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


f5 : Int -> Int -> ( Int, Int )
f5 n m =
    if n <= 3 then
        ( case M2.f6 (9 + n) (n * m) of
            ( a2, b2 ) ->
                a2 * 2 - b2
        , case M2.f6 n 7 of
            ( a1, b1 ) ->
                a1 * 2 - b1
        )

    else if modBy 3 m == 1 then
        M3.f10 (M3.f2 (String.length (String.repeat (modBy 5 1) "b"))) (M1.f13 (\z1 -> n) n)

    else
        f5 (n - 1) (n + m)


f8 : Int -> Int -> ( Int, Int )
f8 n m =
    if n <= 3 then
        ( case M2.f6 (M0.f0 [ "k", String.fromInt n ]) (M1.f13 M3.f2 m) of
            ( a2, b2 ) ->
                a2 * 2 - b2
        , m - n
        )

    else if modBy 3 m == 1 then
        List.foldl (\i29 acc -> acc) ( n, m ) (List.range 0 (modBy 3 m))

    else
        f8 (n - 1)
            (case M4.f3 n n of
                ( a1, b1 ) ->
                    a1 * 2 - b1
            )


f12 : List Int -> List Int
f12 xs =
    List.map (\x -> M1.f4 (\z2 -> M0.f0 [ 'c' ]) (x * 9)) (List.reverse xs)


f14 : (Int -> Int) -> Int -> Int
f14 f n =
    f (List.sum (M3.f15 (3 + n) [ 3, 4 ])) + (M0.f0 [ "k", String.fromInt n ] - M2.f1 (\z1 -> n) 6)
