module ConstUse exposing (results)

import Consts


lookup : Int -> List ( Int, a ) -> Maybe a
lookup k xs =
    case xs of
        [] ->
            Nothing

        ( j, v ) :: rest ->
            if j == k then
                Just v

            else
                lookup k rest


results : Int -> List String
results n =
    [ Maybe.withDefault "many" (lookup n Consts.table)
    , String.fromInt (Consts.limit * n + Consts.total)
    , Consts.greeting
    , String.fromInt (List.sum (List.map List.sum Consts.matrix.rows))
    ]
