module BagUse exposing (results)

import Bag


results : Int -> List String
results n =
    [ String.join ","
        (List.map (\( k, v ) -> String.fromChar k ++ String.fromInt v)
            (Bag.toList (String.foldl Bag.add Bag.empty "banana"))
        )
    , String.fromInt (List.length (Bag.toList (List.foldl Bag.add Bag.empty [ n, n, 1 ])))
    ]
