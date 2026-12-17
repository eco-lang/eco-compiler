module Fixture exposing (deep, spin)

{-| Helpers of the supervisor's integration fixtures.
-}


{-| Recursion that is not a tail call: deep enough, it overflows the stack.
-}
deep : Int -> Int
deep n =
    if n == 0 then
        0

    else
        1 + deep (n - 1)


{-| A loop that never ends for a start in [0, 7) (a tail call, so it runs in constant stack). The counter wraps
with `modBy`, so no compiler can compute where the loop ends: it does not.
-}
spin : Int -> Int
spin n =
    if n < 0 then
        n

    else
        spin (modBy 7 (n + 1))
