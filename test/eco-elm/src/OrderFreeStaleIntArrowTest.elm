module OrderFreeStaleIntArrowTest exposing (main)

{-| The compiler's solver specializes functions one work item at a time, and the code generated must
not depend on the order in which it takes them. The program guards one shape where it could. The
`CHECK` lines check only the values printed; `test/scripts/check-order-shuffle.sh` compiles the
program under several orders and requires the same MLIR from each.

The shape is a function argument whose number types are fixed separately. `z1` and `z2` both pass
`pair` to `f`; one fixes the first argument at `Int` and leaves the other open, and the other does
the reverse. Neither alone makes the type of `pair` fully known, but the two put together would. The
lambda set in the type stored for `f`, and so the symbol of `f`, must not depend on which comes
first.

-}

-- CHECK: w: (2,4)
-- CHECK: b: ((3,5),(4,5))
-- CHECK: a: ((3,3),(2,5))

import Html exposing (text)


{-| Pairs its arguments, adding 1 to the first and 2 to the second.
-}
pair a b =
    ( a + 1, b + 2 )


{-| Counts `n` down to 0 and then applies `k` to `x` and `y`.
-}
f k x y n =
    if n <= 0 then
        k x y

    else
        f k x y (n - 1)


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
