module OrderFreeStaleIntMutualRecursionTest exposing (main)

{-| The output must be the same whatever order the solver takes its work items in (MONO\_039); the
order-shuffle gate compiles this program under every seed.

`f` and `g` recurse through each other and get `inc` at an open number from one caller and at `Int`
from another, on a value that flows around the cycle, once through a constructor too.

-}

-- CHECK: w: ((2,4),(2.5,2))
-- CHECK: b: ((4,4),(4,6))
-- CHECK: a: ((2,4),(3,6))

import Html exposing (text)


type Box a
    = Box (a -> a)


inc v =
    v + 1


f k x y n =
    if n <= 0 then
        ( k x, y )

    else
        g k x y (n - 1)


g k x y n =
    if n <= 0 then
        ( k x, y + y )

    else
        f k x y (n - 1)


unbox (Box h) =
    h


z q =
    f inc q (String.length "ab") 3


zb q =
    let
        (Box h) =
            Box inc
    in
    g h q (String.length "abc") 4


deep1 s =
    deep2 (String.length s)


deep2 i =
    ( z i, zb i )


main =
    let
        w =
            Debug.log "w" ( f inc 1 2 3, g inc 1.5 2 3 )

        a =
            Debug.log "a" ( z 1, zb 2 )

        b =
            Debug.log "b" (deep1 "xyz")
    in
    text (Debug.toString ( w, a, b ))
