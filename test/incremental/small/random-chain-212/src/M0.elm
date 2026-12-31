module M0 exposing (..)

import Dict
import T0


unused : Int
unused =
    0


f1 : Int -> Int -> T0.Box
f1 n m =
    if n > 100 then
        f1 (n - 7) m

    else if m > 5 then
        T0.Box (List.sum (List.map (\w2 -> m) (List.range 0 (modBy 4 (4 * n))))) [ m ]

    else
        T0.Box n [ n, m ]


f8 : Int -> Int -> ( Int, Int )
f8 n m =
    if n <= 3 then
        List.foldl (\i91 acc -> acc) ( n, m ) (List.range 0 (modBy 3 m))

    else if modBy 3 m == 1 then
        ( String.length (String.repeat (modBy 5 (m * n)) "c")
        , case f1 m 8 of
            T0.Box p1 q1 ->
                p1 + List.length q1
        )

    else
        f8 (n - 1) n


f10 : (Int -> Int) -> Int -> Int
f10 f n =
    if n <= 2 then
        f n

    else
        f10 f (n - 1) + f 7


f11 : ( Int, Int ) -> Int -> Int
f11 p n =
    if n <= 1 then
        Tuple.second p

    else
        case p of
            ( a, b ) ->
                case
                    f8
                        (case f8 2 a of
                            ( a1, b1 ) ->
                                a1 * 2 - b1
                        )
                        (b - b)
                of
                    ( a2, b2 ) ->
                        a2 * 2 - b2


f12 : Int -> Int -> ( Int, Int )
f12 n m =
    if n <= 3 then
        List.foldl (\i60 acc -> acc) ( n, m ) (List.range 0 (modBy 3 m))

    else if modBy 3 m == 1 then
        f8 (String.length (String.repeat (modBy 5 (List.sum (List.map (\w1 -> 2) (List.range 0 (modBy 4 6))))) "a")) (String.length (String.repeat (modBy 5 n) "a"))

    else
        f8 (f11 ( f11 ( m, m ) n, f10 (\z1 -> m) n ) (String.length (String.repeat (modBy 5 m) "c"))) (f10 (\z1 -> z1) m)
