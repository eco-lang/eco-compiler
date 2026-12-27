module Pick exposing (pick)

{-| Has a `ResultOnly` as its result, taken out of a record. The function's logical types describe it.
-}

import Types exposing (ResultOnly)


pick : Int -> { it : ResultOnly, size : Int } -> ResultOnly
pick n from =
    if n <= 0 then
        from.it

    else
        pick (n - 1) from
