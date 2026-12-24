module Fixture exposing (deep, spin)

{-| Functions with which the tests of `Crashes` bring trouble to their worker: a stack overflow and
a loop that never ends.
-}


{-| Returns `n`, for an `n` of 0 or more, by recursion that is not a tail call, so that a large
enough `n` overflows the stack.
-}
deep : Int -> Int
deep n =
    if n == 0 then
        0

    else
        1 + deep (n - 1)


{-| Loops for ever when `n` is 0 or more. The call is a tail call, so the loop runs in constant
stack. The counter wraps with `modBy`, so that there is no end of the loop for a compiler to
compute.
-}
spin : Int -> Int
spin n =
    if n < 0 then
        n

    else
        spin (modBy 7 (n + 1))
