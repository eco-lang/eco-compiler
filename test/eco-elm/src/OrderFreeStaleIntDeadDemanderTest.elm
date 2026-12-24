module OrderFreeStaleIntDeadDemanderTest exposing (main)

{-| The compiler's solver specializes functions one work item at a time, and the code generated must
not depend on the order in which it takes them. The program guards one shape where it could. The
`CHECK` lines check only the values printed; `test/scripts/check-order-shuffle.sh` compiles the
program under several orders and requires the same MLIR from each.

The shape is a chain of functions, `z`, `h` and `f`, that pass `inc` along. `z` leaves its number
type open, while `h` always gives `f` one argument that is an `Int`. So some of the types `f` is
asked for come from uses of `z` at an open number, which may not be part of the finished program.

-}

-- CHECK: w: (2,2)
-- CHECK: b: (4,2)
-- CHECK: a: (2,2)

import Html exposing (text)


{-| Adds 1.
-}
inc v =
    v + 1


{-| Counts `n` down to 0 and then pairs `k x` with `y`.
-}
f k x y n =
    if n <= 0 then
        ( k x, y )

    else
        f k x y (n - 1)


{-| Calls `f` with an `Int` as `y`.
-}
h k x =
    f k x (String.length "ab") 3


{-| Calls `h` with `inc`, leaving the number type of `q` to the caller.
-}
z q =
    h inc q


{-| Calls `deep2` with the length of `s`.
-}
deep1 s =
    deep2 (String.length s)


{-| Calls `z` with an `Int`.
-}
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
