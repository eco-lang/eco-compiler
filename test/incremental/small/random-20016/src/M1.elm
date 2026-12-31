module M1 exposing (..)



unused : Int
unused =
    0


f2 : Int
f2 =
    String.length (String.repeat (modBy 5 (List.sum (List.map (\w1 -> 2) (List.range 0 (modBy 4 4))))) "a")
