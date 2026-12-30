module OrderFreeStaleIntNonTailCycleTest exposing (main)

{-| The compiler's solver specializes functions one work item at a time, and the code generated must
not depend on the order in which it takes them. The program guards one shape where it could. The
`CHECK` lines check only the values printed; `test/scripts/check-order-shuffle.sh` compiles the
program under several orders and requires the same MLIR from each.

The shape is two functions, `f` and `g`, that call each other outside tail position and pass `pair`
around the cycle. Only `f` calls `g`, so an `Int` in the type of one could be kept alive by the
other alone. `z1` fixes the first argument of `pair` at `Int` and leaves the other open, and `z2`
does the reverse.

-}

-- CHECK: w: (5,10)
-- CHECK: b: ((9,14),(13,14))
-- CHECK: a: ((9,6),(5,14))

import Html exposing (text)


{-| Pairs its arguments, adding 1 to the first and 2 to the second.
-}
pair a b =
    ( a + 1, b + 2 )


{-| Returns the first part of a pair. Nothing in the program calls it.
-}
first ( a, _ ) =
    a


{-| Counts `n` down through `g`, starting from `k x y` and adding `x` and `y` at each step.
-}
f k x y n =
    if n <= 0 then
        k x y

    else
        let
            ( a, b ) =
                g k x y (n - 1)
        in
        ( a + x, b + y )


{-| Does as `f`, counting down through `f`.
-}
g k x y n =
    if n <= 0 then
        k x y

    else
        let
            ( a, b ) =
                f k x y (n - 1)
        in
        ( a + x, b + y )


{-| Calls `f` with an `Int` as `x` and leaves the number type of `y` to the caller.
-}
z1 q =
    f pair (String.length "ab") q 3


{-| Calls `f` with an `Int` as `y` and leaves the number type of `x` to the caller.
-}
z2 q =
    f pair q (String.length "abc") 3


{-| Calls `deep2` with the length of `s`.
-}
deep1 s =
    deep2 (String.length s)


{-| Calls `z1` and `z2` with an `Int`.
-}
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
