module PolymorphicLocalBoxedIntChoiceTest exposing (main)

{-| Generic local functions used at function types must not make the program box an Int. This
program does: it is marked as an expected failure, because the native runtime aborts with "a boxed
Int was created".

The shape under test is in `v20`, which uses local functions that ignore an argument, such as `q3`
and `q19`, beside `Maybe.withDefault` at a function type. The brackets around
`Maybe.withDefault pg (Just pg)` are part of it. They make the call of the result a call of its own,
and without them the program does not fail. Do not run elm-format on this file: it removes them.

The names carry no meaning, and some of the helpers are not used. `PolymorphicLocalBoxedIntTest` is
another program with the same failure. The fault is thought to lie in how generic local functions
are specialized, not in lambda sets, because the program also fails with lambda sets off.

-}

-- XFAIL-NATIVE: a generic local function is given a boxed Int, aborts (REP_BOX_002)
-- SKIP-JVM: the same front-end fault
-- CHECK: v20a: 19

import Html exposing (text)


{-| Three functions of different types held in one constructor.
-}
type W
    = W (Int -> Int) ((Int -> Int) -> Int) (Int -> Int)


{-| Adds 1.
-}
inc x =
    x + 1


{-| Subtracts 1.
-}
dec x =
    x - 1


{-| Doubles, modulo 1000.
-}
dbl x =
    modBy 1000 (x * 2)


{-| Triples, modulo 1000. A condition picks the function, so it is not known by name.
-}
thr =
    if String.length "abc" > 2 then
        \x -> modBy 1000 (x * 3)

    else
        inc


{-| Adds ten times `b` to `a`, modulo 100000.
-}
add a b =
    modBy 100000 (a + b * 10)


{-| Subtracts `b` from `a`.
-}
sub a b =
    a - b


{-| Applies `f` to 3.
-}
at3 f =
    f 3


{-| Applies `f` to 10.
-}
at10 f =
    f 10


{-| Applies `f` to `n`.
-}
app2 n f =
    f n


{-| Applies `g` to `inc`.
-}
h1 g =
    g inc


{-| Applies `g` to `dec` and to `dbl` and adds the results.
-}
h2 g =
    g dec + g dbl


{-| Applies `g` and then `f`.
-}
comp f g x =
    f (g x)


{-| Applies `f` twice.
-}
twice f x =
    f (f x)


{-| Applies `f` to the sum of `a` and `b`.
-}
gf1 f a b =
    f (a + b)


{-| Applies `k` to `x`.
-}
on x k =
    k x


{-| Applies `k` to `x`, naming the result first.
-}
onU x k =
    let
        r =
            k x
    in
    r


{-| Computes `2 * pf (k + k) + 5` when `pf` is `inc` and `pg` is `at3`, as `main` calls it.
-}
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
