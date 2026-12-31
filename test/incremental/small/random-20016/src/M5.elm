module M5 exposing (..)



unused : Int
unused =
    0


f5 : List comparable -> Int
f5 xs =
    List.length (List.sort xs)
