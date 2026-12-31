module M3 exposing (..)

import Dict
import M0
import M1
import M2
import T0


unused : Int
unused =
    0


f0 : (Int -> Int) -> Int -> Int
f0 f n =
    f (String.length (String.repeat (modBy 5 (M1.f7 ( n, n ) 1)) "c")) + List.sum (List.map (\w2 -> M1.f11) (List.range 0 (modBy 4 (M1.f1 2))))


f4 : (Int -> Int) -> Int -> Int
f4 f n =
    if n <= 2 then
        f n

    else
        f4 f (n - 1) + f (M1.f7 ( f0 (\z1 -> z1) n, 8 - n ) (String.length (String.repeat (modBy 5 n) "a")))


f5 : Int -> Int
f5 n =
    if n <= 1 then
        1

    else
        f5 (n - 2) + M0.f3 (\z2 -> M1.f1 n) (f4 M1.f1 n)


f8 : Int -> Int -> ( Int, Int )
f8 n m =
    if n <= 3 then
        List.foldl (\i86 acc -> acc) ( n, m ) (List.range 0 (modBy 3 m))

    else if modBy 3 m == 1 then
        ( f0 f5 (M1.f7 ( m, n ) m), m )

    else
        ( String.length (String.repeat (modBy 5 (List.sum (List.map (\w1 -> m) (List.range 0 (modBy 4 n))))) "b"), M1.f11 )


f12 : Int -> Int
f12 n =
    M1.f7 ( String.length (String.repeat (modBy 5 n) "c"), M1.f7 ( 4, n ) n ) (String.length (String.repeat (modBy 5 6) "b"))


f13 : ( Int, Int ) -> Int -> Int
f13 p n =
    if n <= 2 then
        Tuple.first p

    else
        case p of
            ( a, b ) ->
                f13 p (n - 1)
                    + M1.f7
                        ( case f8 a a of
                            ( a1, b1 ) ->
                                a1 * 2 - b1
                        , case f8 a a of
                            ( a1, b1 ) ->
                                a1 * 2 - b1
                        )
                        (M1.f7 ( b, 5 ) n)


f14 : Int -> Int -> ( Int, Int )
f14 n m =
    if n <= 2 then
        ( M1.f11, 1 * m )

    else if modBy 3 m == 1 then
        List.foldl (\i16 acc -> acc) ( n, m ) (List.range 0 (modBy 3 m))

    else
        f14 (n - 1) (M1.f7 ( n, m ) n)
