module LastDemandDiscardedTest exposing (main)

{-| The compiler must not crash when the last specialization it was asked for turns out not to be
needed.

A _specialization_ is the copy of a definition for one type, and each gets a number when it is
first asked for. The compiler can translate a definition more than once and throw the earlier
result away, and what only that result asked for is never translated. A constant that is hoisted
out of a function later is numbered after all of these, and its number must be its place in the
compiler's array of translated definitions. So the array needs an entry, left empty, for each
number that was given out and never translated.

The program is meant to have such a request as its last one, but the test does not check that it
does. The CHECK lines give the three results, which also need the program to compile.

-}

-- CHECK: loop: 34
-- CHECK: tuple: 15
-- CHECK: mutual: 10

import Html exposing (text)


{-| Three function values, the second of which takes a function.
-}
type Wrapped
    = Wrapped (Int -> Int) ((Int -> Int) -> Int) (Int -> Int)


{-| Adds 1.
-}
inc x =
    x + 1


{-| Subtracts 1.
-}
dec x =
    x - 1


{-| Doubles its argument, modulo 1000.
-}
dbl x =
    modBy 1000 (x * 2)


{-| Triples its argument, modulo 1000. The condition holds, so `inc` is not chosen.
-}
chosen =
    if String.length "abc" > 2 then
        \x -> modBy 1000 (x * 3)

    else
        inc


{-| Applies `f` to `n`.
-}
app2 n f =
    f n


{-| Applies `g` to `inc`.
-}
applyInc g =
    g inc


{-| Adds the results of applying `g` to `dec` and to `dbl`.
-}
applyBoth g =
    g dec + g dbl


{-| Returns `3 * k + 1`. The last `k + 1` comes from `applyInc`, which a local loop returns after
ignoring `pf`.
-}
viaLoop k pf =
    k
        + k
        + (let
            go n x =
                if n <= 0 then
                    applyInc

                else
                    go (n - 1) pf
           in
           go 2 pf
          )
            (\z -> k + 1)


{-| Returns `pg pf + k - 1`, after storing `pf`, `pg` and a function picked from a tuple in a
`Wrapped`.
-}
viaTuple k pf pg =
    case
        Wrapped pf
            pg
            (let
                q x =
                    x
             in
             (\( a, b ) -> a) ( q pf, q chosen )
            )
    of
        Wrapped c1 c2 c3 ->
            pg pf + k - 1


{-| Returns `pf k`. The function that gives `k` ignores its argument, a tuple built with two
mutually recursive local functions.
-}
viaMutual k pf pg =
    pf
        (let
            q x =
                pg
        in
        (\z -> k)
            ( q
                (let
                    ev n x =
                        if n <= 0 then
                            applyInc

                        else
                            od (n - 1) pf

                    od n x =
                        if n <= 0 then
                            applyBoth

                        else
                            ev (n - 1) x
                in
                ev 1 pf pg
                )
            , q pf
            )
        )


main =
    let
        _ =
            Debug.log "loop" (viaLoop 11 dec)

        _ =
            Debug.log "tuple" (viaTuple 11 dec (app2 6))

        _ =
            Debug.log "mutual" (viaMutual 11 dec (app2 6))
    in
    text "done"
