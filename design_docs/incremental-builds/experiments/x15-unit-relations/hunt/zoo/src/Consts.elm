module Consts exposing (..)


primes : List Int
primes =
    [ 2, 3, 5, 7, 11 ]


table : List ( Int, String )
table =
    [ ( 1, "one" ), ( 2, "two" ), ( 3, "three" ) ]


limit : Int
limit =
    12


greeting : String
greeting =
    "hello" ++ " " ++ "world"


matrix : { rows : List (List Int), name : String }
matrix =
    { rows = [ [ 1, 0 ], [ 0, 1 ] ], name = "id" }


total : Int
total =
    List.sum primes
