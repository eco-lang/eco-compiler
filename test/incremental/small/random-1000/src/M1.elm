module M1 exposing (..)

import Dict
import M0
import T0


unused : Int
unused =
    0


f4 : (Int -> Int) -> Int -> Int
f4 f n =
    f n
        + (case M0.f11 (List.sum (List.map (\w1 -> w1) (List.range 0 (modBy 4 4)))) (String.length (String.repeat (modBy 5 4) "b")) of
            ( a2, b2 ) ->
                a2 * 2 - b2
          )


f13 : (Int -> Int) -> Int -> Int
f13 f n =
    f
        (f4
            (\z2 ->
                case M0.f11 7 z2 of
                    ( a1, b1 ) ->
                        a1 * 2 - b1
            )
            (List.sum (List.map (\w1 -> n) (List.range 0 (modBy 4 n))))
        )
        + f4 (\z2 -> String.length (String.repeat (modBy 5 z2) "a")) (f4 (\z1 -> n) n)
