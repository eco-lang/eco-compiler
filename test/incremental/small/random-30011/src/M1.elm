module M1 exposing (..)

import M0


unused : Int
unused =
    0


f2 : Int -> Int -> ( Int, Int )
f2 =
    Tuple.pair


f5 : a -> List a -> List a
f5 =
    \x -> List.reverse << (::) x


f9 : Int -> Int
f9 =
    M0.f7 >> M0.f7


f11 : (Int -> Int) -> Int -> Int
f11 f n =
    if n <= 1 then
        f n

    else
        f11 f (n - 1) - f ((\( a2, b2 ) -> a2 * 2 - b2) (f2 (M0.f7 8) (M0.f1 (\z1 -> 8) n)))


f12 : List Int -> List Int
f12 =
    List.reverse
