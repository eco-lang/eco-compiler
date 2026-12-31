module M0 exposing (..)

import T0


unused : Int
unused =
    0


f0 : Int -> Int -> ( Int, Int )
f0 n m =
    if n <= 2 then
        ( 7, List.sum (List.map (\w1 -> 1) (List.range 0 (modBy 4 n))) )

    else if modBy 3 m == 1 then
        List.foldl (\_ acc -> acc) ( n, m ) (List.range 0 (modBy 3 m))

    else
        f0 (n - 1) (m + 1)


f1 : Int -> Int -> T0.Box
f1 n m =
    if n > 100 then
        f1 (n - 7) m

    else if m > 5 then
        T0.Box n [ m ]

    else
        T0.Box (String.length (String.repeat (modBy 5 m) "b")) [ n, n - 6 ]


f3 : List Int -> List Int
f3 xs =
    List.map (\x -> (\( a2, b2 ) -> a2 * 2 - b2) (f0 8 (String.length (String.repeat (modBy 5 3) "b")))) (List.reverse xs)


f4 : (Int -> Int) -> Int -> Int
f4 f n =
    if n <= 2 then
        f n

    else
        f4 f (n - 1) - f (List.sum (f3 [ n, (List.sum (List.map (\w1 -> w1) (List.range 0 (modBy 4 n)))) ]))


f5 : List Int -> List Int
f5 xs =
    List.map (\x -> ((\(T0.Box p1 q1) -> p1 + List.length q1) (f1 1 8)) + (x - 6)) (List.reverse xs)


f6 : Int -> Int -> ( Int, Int )
f6 n m =
    if n <= 0 then
        ( List.sum (f5 [ (String.length (String.repeat (modBy 5 n) "c")), (String.length (String.repeat (modBy 5 1) "c")) ]), List.sum (f5 [ n, n ]) )

    else if modBy 3 m == 1 then
        List.foldl (\_ acc -> acc) ( n, m ) (List.range 0 (modBy 3 m))

    else
        f6 (n - 1) (f4 (\z1 -> z1) m)


f8 : Int -> Int
f8 n =
    (\( a2, b2 ) -> a2 * 2 - b2) (f0 (9 * 8) (List.sum (f5 [ n, 7 ])))


f9 : ( Int, Int ) -> Int -> Int
f9 p n =
    if n <= 0 then
        Tuple.second p

    else
        case p of
            ( a, b ) ->
                f9 p (n - 1) + (List.sum (List.map (\w2 -> (List.sum (f5 [ n, n ]))) (List.range 0 (modBy 4 (List.sum (List.map (\w1 -> b) (List.range 0 (modBy 4 n))))))))
