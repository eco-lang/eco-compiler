module M3 exposing (..)

import Dict
import M0
import M1
import M2
import T0


unused : Int
unused =
    0


f2 : Int -> Int
f2 n =
    if n <= 1 then
        List.sum (List.map (\w2 -> M0.f0 [ "k", String.fromInt 7 ]) (List.range 0 (modBy 4 (4 - 1))))

    else
        f2 (n - 3)
            + (case
                M2.f6 (List.sum (M2.f9 [ 3, 7 ]))
                    (case M0.f11 n 6 of
                        ( a1, b1 ) ->
                            a1 * 2 - b1
                    )
               of
                ( a2, b2 ) ->
                    a2 * 2 - b2
              )


f7 : List Int -> List Int
f7 xs =
    List.map (\x -> M0.f0 [ "k", String.fromInt (f2 2) ]) (List.reverse xs)


f10 : Int -> Int -> ( Int, Int )
f10 n m =
    if n <= 3 then
        ( List.sum (List.map (\w2 -> n * m) (List.range 0 (modBy 4 (m + n)))), M0.f0 [ n, 2 ] )

    else if modBy 3 m == 1 then
        M0.f11
            (List.sum
                (M2.f9
                    [ case M2.f6 6 3 of
                        ( a1, b1 ) ->
                            a1 * 2 - b1
                    , M1.f13 (\z1 -> m) m
                    ]
                )
            )
            (List.sum (List.map (\w1 -> m) (List.range 0 (modBy 4 m))))

    else
        f10 (n - 1)
            (case M2.f6 n 9 of
                ( a1, b1 ) ->
                    a1 * 2 - b1
            )


f15 : a -> List a -> List a
f15 a xs =
    List.reverse (a :: xs)
