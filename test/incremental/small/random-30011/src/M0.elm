module M0 exposing (..)



unused : Int
unused =
    0


f1 : (Int -> Int) -> Int -> Int
f1 f n =
    f ((String.length (String.repeat (modBy 5 5) "b")) - (List.sum (List.map (\w1 -> n) (List.range 0 (modBy 4 3))))) + ((List.sum (List.map (\w1 -> w1) (List.range 0 (modBy 4 4)))) + (String.length (String.repeat (modBy 5 5) "b")))


f6 : Int -> Int -> ( Int, Int )
f6 =
    \x y -> ( y, x )


f7 : Int -> Int
f7 =
    max 3


f14 : Int -> Int
f14 n =
    f1 f7 ((\( a1, b1 ) -> a1 * 2 - b1) (f6 7 n))
