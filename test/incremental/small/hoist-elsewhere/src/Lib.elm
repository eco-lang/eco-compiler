module Lib exposing (has)


has : Int -> Bool
has n =
    List.member n [ 3, 1, 4, 15, 9 ]
