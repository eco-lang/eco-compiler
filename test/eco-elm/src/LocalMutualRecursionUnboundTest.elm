module LocalMutualRecursionUnboundTest exposing (main)

{-| A known fault: this program, which has a local loop that captures a parameter beside a
mutually recursive local group, does not compile.

The loop is `go1` in `v20`, which uses the parameter `pg`, and the group is `ev15` and `od16`. The
compiler stops because `pg` is unbound in the function it makes from the loop. A test that is
meant to run cannot expect a failed compile, so this one is a compile-error test, and its CHECK
line expects the compiler's message.

The program is correct Elm. Once it compiles, make this a run test that expects `v20a: 4`. The
names carry no meaning, and some helpers are not used.

-}

-- COMPILE-ERROR: a known fault: the compiler stops on an unbound variable in the lifted loop
-- CHECK: lookupVar: unbound variable pg

import Html exposing (text)


{-| Three function values, the second of which takes a function.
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


{-| Doubles its argument, modulo 1000.
-}
dbl x =
    modBy 1000 (x * 2)


{-| Triples its argument, modulo 1000. The condition holds, so `inc` is not chosen.
-}
thr =
    if String.length "abc" > 2 then
        \x -> modBy 1000 (x * 3)

    else
        inc


{-| Returns `a + b * 10`, modulo 100000.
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


{-| Adds the results of applying `g` to `dec` and to `dbl`.
-}
h2 g =
    g dec + g dbl


{-| Applies `g` and then `f` to `x`.
-}
comp f g x =
    f (g x)


{-| Applies `f` to `x` two times.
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


{-| Applies `k` to `x`, through a local name.
-}
onU x k =
    let
        r =
            k x
    in
    r


{-| Returns `pg inc` for the arguments used here: `go1` returns a function that ignores its
argument, the one the mutually recursive pair gives.
-}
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
