module Uhash exposing (..)

import T1m exposing (..)
import Hash


u : T1 -> Int -> Hash.Hashed T1
u a n =
    if n > 0 then
        u a (n - 1)

    else
        Hash.hashed a
