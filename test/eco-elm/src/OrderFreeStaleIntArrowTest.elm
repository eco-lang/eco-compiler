module OrderFreeStaleIntArrowTest exposing (main)

{-| The output must be the same whatever order the solver takes its work items in (MONO\_039); the
order-shuffle gate compiles this program under every seed.

Two callers of `f` each fix a different argument of `pair`'s arrow at `Int` and leave the other
open, so neither alone grounds the member `pair`, but a join of the two does. Before the fix the
lambda set in `f`'s stored type, and so its symbol, followed the work order.

-}

-- CHECK: w: (2,4)
-- CHECK: b: ((3,5),(4,5))
-- CHECK: a: ((3,3),(2,5))

import Html exposing (text)


pair a b =
    ( a + 1, b + 2 )


f k x y n =
    if n <= 0 then
        k x y

    else
        f k x y (n - 1)


z1 q =
    f pair (String.length "ab") q 3


z2 q =
    f pair q (String.length "abc") 3


deep1 s =
    deep2 (String.length s)


deep2 i =
    ( z1 i, z2 i )


main =
    let
        w =
            Debug.log "w" (f pair 1 2 3)

        a =
            Debug.log "a" ( z1 1, z2 1 )

        b =
            Debug.log "b" (deep1 "xyz")
    in
    text (Debug.toString ( w, a, b ))
