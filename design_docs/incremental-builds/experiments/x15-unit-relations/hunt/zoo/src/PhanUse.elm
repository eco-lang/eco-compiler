module PhanUse exposing (results)

import Phan exposing (Feet, Id(..), Metres, Qty(..), User)


road : Qty Metres
road =
    Qty 100


toFeet : Qty Metres -> Qty Feet
toFeet q =
    Qty (Phan.toFloat_ q * 3)


ids : List (Id User)
ids =
    [ Id 3, Id 4 ]


results : Int -> List String
results n =
    [ String.fromFloat (Phan.toFloat_ (toFeet (Phan.add road (Phan.scale (toFloat n) road))))
    , String.fromInt (List.length (List.filter (\i -> i == Id 3) ids))
    ]
