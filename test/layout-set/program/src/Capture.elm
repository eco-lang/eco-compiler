module Capture exposing (delayed)

{-| A closure that captures a `Captured` and puts it into a list. The logical types of the closure's
function describe what it captures.
-}

import Types exposing (Captured)


delayed : Int -> { it : Captured, size : Int } -> List (Int -> List Captured) -> List (Int -> List Captured)
delayed n from acc =
    if n <= 0 then
        acc

    else
        let
            it : Captured
            it =
                from.it
        in
        delayed (n - 1)
            from
            ((\k ->
                if k > n then
                    [ it, it ]

                else
                    []
             )
                :: acc
            )
