module PolymorphicLocalBoxedIntTest exposing (main)

{-| Generic local functions beside a record of functions must not make the program box an Int. The
native runtime aborts with "a boxed Int was created" where one is.

The shape under test is in `v19`, whose record `r4` is built with two generic local functions, `go8`
and `q14`. The names carry no meaning, and some of the helpers are not used.
`PolymorphicLocalBoxedIntChoiceTest` is another program that failed in the same way. The copy of `go8`
for the type it is used at was made without the types of `v19` around it, so the type of `pg` was
unknown in it.

-}

-- CHECK: v19a: 7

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


{-| Returns 7 whatever its arguments are; the function built around `r4` is passed but never called.
-}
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
