module PolymorphicLocalBoxedIntTest exposing (main)

{-| A record of functions beside generic local functions makes the program box an Int and stop.

The runtime aborts with "a boxed Int was created" (REP\_BOX\_002). It does so with lambda sets off
as well, so the fault is in how the generic locals are specialized.
Found by the generated programs of 2026-12-23, older than the parameter-set fix and not caused by
lambda sets being read early; see plans/incremental-front-end-05-skip-global-phase.md,
"Parameter-set fix as landed". The program is a reduced random one, so its names mean nothing.

-}

-- XFAIL-NATIVE: a generic local function is given a boxed Int, aborts (REP_BOX_002)
-- SKIP-JVM: the same front-end fault
-- CHECK: v19a: 7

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


v19 k pf pg =
    (\x1 -> (\x2 -> 7) (\x3 -> 5))
        (let
            r4 =
                { f0 = Maybe.withDefault (\x6 -> x6) (Just (\x7 -> k))
                , f1 =
                    (let
                        go8 n9 x10 x11 =
                            if n9 <= 0 then
                                pg

                            else
                                go8 (n9 - 1) x10 (add 5)
                     in
                     go8 1 h1 pf
                    )
                        (\x12 -> 9)
                , f2 =
                    \x13 ->
                        let
                            q14 x15 =
                                thr
                        in
                        q14 pg
                }
         in
         \x16 -> r4.f1 + k
        )


main =
    let
        _ =
            Debug.log "v19a" (v19 3 inc at3)
    in
    text "done"
