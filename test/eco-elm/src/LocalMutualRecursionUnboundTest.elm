module LocalMutualRecursionUnboundTest exposing (main)

{-| A mutually recursive local group beside a local loop that captures a parameter: does not compile.

The compiler stops with "lookupVar: unbound variable pg [in _tail_go$0...]": the loop's lifted
function uses `pg`, which is not among its captures. It compiles, and is right, with lambda sets
off. The harness cannot expect a failed compile of a run test, so this one expects the failure
itself; with the fix, make it a run test (`CHECK: v20a: 4`).
Found by the generated programs of 2026-12-23, older than the parameter-set fix and not caused by
lambda sets being read early; see plans/incremental-front-end-05-skip-global-phase.md,
"Parameter-set fix as landed". The program is a reduced random one, so its names mean nothing.

-}

-- COMPILE-ERROR: a known fault: the compiler stops on an unbound variable in the lifted loop
-- CHECK: lookupVar: unbound variable pg

import Html exposing (text)


type W
    = W (Int -> Int) ((Int -> Int) -> Int) (Int -> Int)


inc x =
    x + 1


dec x =
    x - 1


dbl x =
    modBy 1000 (x * 2)


thr =
    if String.length "abc" > 2 then
        \x -> modBy 1000 (x * 3)

    else
        inc


add a b =
    modBy 100000 (a + b * 10)


sub a b =
    a - b


at3 f =
    f 3


at10 f =
    f 10


app2 n f =
    f n


h1 g =
    g inc


h2 g =
    g dec + g dbl


comp f g x =
    f (g x)


twice f x =
    f (f x)


gf1 f a b =
    f (a + b)


on x k =
    k x


onU x k =
    let
        r =
            k x
    in
    r


v20 k pf pg =
    (let
        go1 n2 x3 =
            if n2 <= 0 then
                \x7 -> h1 pg

            else
                go1 (n2 - 1) ((\( t4, t5, t6 ) -> t5) ( add 5, x3, h1 ))
     in
     go1 1 (\x8 -> pf)
    )
        (if (k + k) > 3 then
            case W (\x12 -> k) (\x13 -> k) (\x14 -> k) of
                W c9 c10 c11 ->
                    let
                        ev15 n17 x19 =
                            if n17 <= 0 then
                                c9

                            else
                                od16 (n17 - 1) x19

                        od16 n18 x20 =
                            if n18 <= 0 then
                                c9

                            else
                                ev15 (n18 - 1) 8
                    in
                    ev15 2 k

         else
            \x21 -> pf x21
        )


main =
    let
        _ =
            Debug.log "v20a" (v20 3 inc at3)
    in
    text "done"
