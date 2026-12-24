module OrderFreeStaleIntNonTailCycleTest exposing (main)

{-| The output must be the same whatever order the solver takes its work items in (MONO\_039); the
order-shuffle gate compiles this program under every seed.

As OrderFreeStaleIntArrowTest with non-tail mutual recursion: `f` and `g` demand each other at their
own stored types, so a stale `Int` in one justifies the one in the other, and nothing outside the
cycle demands `g`.

-}

-- CHECK: w: (5,10)
-- CHECK: b: ((9,14),(13,14))
-- CHECK: a: ((9,6),(5,14))

import Html exposing (text)


pair a b =
    ( a + 1, b + 2 )


first ( a, _ ) =
    a


f k x y n =
    if n <= 0 then
        k x y

    else
        let
            ( a, b ) =
                g k x y (n - 1)
        in
        ( a + x, b + y )


g k x y n =
    if n <= 0 then
        k x y

    else
        let
            ( a, b ) =
                f k x y (n - 1)
        in
        ( a + x, b + y )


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
