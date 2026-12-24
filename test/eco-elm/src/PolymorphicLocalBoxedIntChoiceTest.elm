module PolymorphicLocalBoxedIntChoiceTest exposing (main)

{-| A second program that boxes an Int and stops, with a local function used at two function types.

As in PolymorphicLocalBoxedIntTest it aborts with "a boxed Int was created" (REP\_BOX\_002), and
with lambda sets off too. The parentheses around `Maybe.withDefault pg (Just pg)` matter: without them,
as elm-format writes it, the program is right.
Found by the generated programs of 2026-12-23, older than the parameter-set fix and not caused by
lambda sets being read early; see plans/incremental-front-end-05-skip-global-phase.md,
"Parameter-set fix as landed". The program is a reduced random one, so its names mean nothing.

-}

-- XFAIL-NATIVE: a generic local function is given a boxed Int, aborts (REP_BOX_002)
-- SKIP-JVM: the same front-end fault
-- CHECK: v20a: 19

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
    let
        q1 x2 =
            (let
                q3 x4 =
                    case W inc (app2 4) pf of
                        W c5 c6 c7 ->
                            at3
             in
             q3
                (let
                    l8 =
                        pf
                 in
                 k
                )
            )
                (Maybe.withDefault (\x10 -> x2) (Just (\x11 -> x2)))
                + ((Maybe.withDefault pg (Just pg)) (\x13 -> x13)
                    + (let
                        go14 n15 x16 x17 =
                            if n15 <= 0 then
                                pf

                            else
                                go14 (n15 - 1) x16 x17
                       in
                       go14 2 h2 pf
                      )
                        (pf x2)
                  )
    in
    q1
        ((\x18 ->
            (let
                q19 x20 =
                    pf
             in
             q19 pf
            )
                (k + k)
         )
            (\x21 ->
                (let
                    l22 =
                        pf
                 in
                 at10
                )
                    (let
                        r23 =
                            { f0 = pg, f1 = dbl, f2 = k }
                     in
                     thr
                    )
            )
        )


main =
    let
        _ =
            Debug.log "v20a" (v20 3 inc at3)
    in
    text "done"
