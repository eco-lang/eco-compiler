module M2 exposing (..)

import Dict
import M0
import M1
import T0


unused : Int
unused =
    0


f1 : (Int -> Int) -> Int -> Int
f1 f n =
    if n <= 1 then
        f n

    else
        f1 f (n - 1)
            + f
                (case M0.f11 n (List.sum (List.map (\w1 -> n) (List.range 0 (modBy 4 9)))) of
                    ( a2, b2 ) ->
                        a2 * 2 - b2
                )


f6 : Int -> Int -> ( Int, Int )
f6 n m =
    if n <= 0 then
        ( String.length (String.repeat (modBy 5 5) "c") + n, M1.f4 (\z1 -> z1) n )

    else if modBy 3 m == 1 then
        ( M0.f0 [ 'c' ] * M1.f4 (\z1 -> 6) m
        , case M0.f11 5 n of
            ( a1, b1 ) ->
                a1 * 2 - b1
        )

    else
        ( case
            M0.f11 (String.length (String.repeat (modBy 5 9) "a"))
                (case M0.f11 8 9 of
                    ( a1, b1 ) ->
                        a1 * 2 - b1
                )
          of
            ( a2, b2 ) ->
                a2 * 2 - b2
        , case M0.f11 n n of
            ( a1, b1 ) ->
                a1 * 2 - b1
        )


f9 : List Int -> List Int
f9 xs =
    List.map
        (\x ->
            List.sum
                (List.map (\w2 -> List.sum (List.map (\w1 -> 1) (List.range 0 (modBy 4 w2))))
                    (List.range 0
                        (modBy 4
                            (case M0.f11 x x of
                                ( a1, b1 ) ->
                                    a1 * 2 - b1
                            )
                        )
                    )
                )
        )
        (List.reverse xs)
