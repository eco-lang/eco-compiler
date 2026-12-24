module OrderFreeStaleIntDeadDemanderTest exposing (main)

{-| The output must be the same whatever order the solver takes its work items in (MONO\_039); the
order-shuffle gate compiles this program under every seed.

A demand made at `Int` by a specialization that ends up unreachable: `z` at an open number demands
`h` with `inc` one way and at `Int` another way, and the first `h` demands `f` with an `Int`.

-}

-- CHECK: w: (2,2)
-- CHECK: b: (4,2)
-- CHECK: a: (2,2)

import Html exposing (text)


inc v =
    v + 1


f k x y n =
    if n <= 0 then
        ( k x, y )

    else
        f k x y (n - 1)


h k x =
    f k x (String.length "ab") 3


z q =
    h inc q


deep1 s =
    deep2 (String.length s)


deep2 i =
    z i


main =
    let
        w =
            Debug.log "w" (f inc 1 2 3)

        a =
            Debug.log "a" (z 1)

        b =
            Debug.log "b" (deep1 "xyz")
    in
    text (Debug.toString ( w, a, b ))
