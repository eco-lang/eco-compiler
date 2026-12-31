module T0m exposing (..)


type T0
    = Q (List Int)


mk0 : Int -> T0
mk0 n =
    Q [ n, 2 ]
