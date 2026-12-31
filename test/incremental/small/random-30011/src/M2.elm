module M2 exposing (..)

import M1
import T0


unused : Int
unused =
    0


f0 : Int -> Int -> ( Int, Int )
f0 n m =
    if n <= 1 then
        ( String.length (String.repeat (modBy 5 (List.length (M1.f5 "q" [ "r", String.fromInt n ]))) "b"), M1.f11 (\z1 -> n) 5 )

    else if modBy 3 m == 1 then
        ( List.sum (M1.f12 [ (String.length (String.repeat (modBy 5 3) "a")), (List.sum (M1.f12 [ 7, m ])) ]), List.sum (List.map (\w1 -> 4) (List.range 0 (modBy 4 m))) )

    else
        ( M1.f11 (\z2 -> (List.sum (M1.f12 [ 4, 9 ]))) ((\( a1, b1 ) -> a1 * 2 - b1) (M1.f2 6 m)), m + n )


f4 : Int -> Int -> T0.Box
f4 =
    \x y -> T0.Box y [ x ]


f8 : Int -> Int -> ( Int, Int )
f8 =
    \x y -> ( y, x )


f10 : Int
f10 =
    266
