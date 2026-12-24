module OrderFreeStaleIntPassedOnTest exposing (main)

{-| The output must be the same whatever order the solver takes its work items in (MONO\_039); the
order-shuffle gate compiles this program under every seed.

As OrderFreeStaleIntArrowTest with a function `app` that `f` hands its argument to and `main` calls
too. Before the fix some work orders gave `app` one specialization more, so the code differed, not
only names.

-}

-- CHECK: w: ((4,8),(3,6))
-- CHECK: b: ((7,11),(10,11))
-- CHECK: a: ((7,5),(4,11))

import Html exposing (text)


pair a b =
    ( a + 1, b + 2 )


app k x y m =
    if m <= 0 then
        k x y

    else
        let
            ( a, b ) =
                app k x y (m - 1)
        in
        ( a + x, b + y )


f k x y n =
    if n <= 0 then
        app k x y 2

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
            Debug.log "w" ( f pair 1 2 3, app pair 1 2 1 )

        a =
            Debug.log "a" ( z1 1, z2 1 )

        b =
            Debug.log "b" (deep1 "xyz")
    in
    text (Debug.toString ( w, a, b ))
