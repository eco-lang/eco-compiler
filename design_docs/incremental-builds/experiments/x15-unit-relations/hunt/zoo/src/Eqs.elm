module Eqs exposing (results)


type Key
    = Key Int String
    | None


type alias Pt =
    { x : Int, y : Float }


same : a -> a -> String
same a b =
    if a == b then
        "="

    else
        "/"


results : Int -> List String
results n =
    [ same (Key n "a") (Key 3 "a")
    , same { x = n, y = 1.5 } { x = 3, y = 1.5 }
    , same [ Just n, Nothing ] [ Just 3, Nothing ]
    , same ( n, 'c', "s" ) ( 4, 'c', "s" )
    , same (Pt 1 2) (Pt 1 2)
    , String.fromInt (List.length (List.sort [ ( n, "b" ), ( n, "a" ) ]))
    ]
