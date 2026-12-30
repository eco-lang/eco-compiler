module OrderFreeStaleIntMutualRecursionTest exposing (main)

{-| The compiler's solver specializes functions one work item at a time, and the code generated must
not depend on the order in which it takes them. The program guards one shape where it could. The
`CHECK` lines check only the values printed; `test/scripts/check-order-shuffle.sh` compiles the
program under several orders and requires the same MLIR from each.

The shape is two functions, `f` and `g`, that tail-call each other and pass `inc` around the cycle.
One caller leaves the number type of `inc` open and another fixes it at `Int`. `zb` takes `inc` out
of a constructor before passing it on, and `main` also uses `g` at `Float`.

-}

-- CHECK: w: ((2,4),(2.5,2))
-- CHECK: b: ((4,4),(4,6))
-- CHECK: a: ((2,4),(3,6))

import Html exposing (text)


{-| A function held in a constructor.
-}
type Box a
    = Box (a -> a)


{-| Adds 1.
-}
inc v =
    v + 1


{-| Counts `n` down through `g`; if it reaches 0 here, pairs `k x` with `y`.
-}
f k x y n =
    if n <= 0 then
        ( k x, y )

    else
        g k x y (n - 1)


{-| Counts `n` down through `f`; if it reaches 0 here, pairs `k x` with twice `y`.
-}
g k x y n =
    if n <= 0 then
        ( k x, y + y )

    else
        f k x y (n - 1)


{-| Returns the function in a `Box`. Nothing in the program calls it.
-}
unbox (Box h) =
    h


{-| Calls `f` with `inc`, leaving the number type of `q` to the caller.
-}
z q =
    f inc q (String.length "ab") 3


{-| Calls `g` with `inc` taken out of a `Box`, leaving the number type of `q` to the caller.
-}
zb q =
    let
        (Box h) =
            Box inc
    in
    g h q (String.length "abc") 4


{-| Calls `deep2` with the length of `s`.
-}
deep1 s =
    deep2 (String.length s)


{-| Calls `z` and `zb` with an `Int`.
-}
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
