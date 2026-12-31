module Uopt exposing (..)

import T1m exposing (..)


u : T1 -> Int -> Maybe T1
u a n =
    if n > 7 then
        Nothing

    else if n > 3 then
        u a (n - 1)

    else
        Just a
