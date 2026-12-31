module LocalMutualRecursionWrongFunctionTest exposing (main)

{-| Two mutually recursive local functions pass a function on, and the result is right.

In `v14`, `ev2` passes `dec` to `od3`, which returns it through its own local function `q9`. The result is 70, the sum of 35
for each of two list elements. The names carry no meaning, and some helpers are not used.

## eco

Native code printed 0. The call `q9 x7` returns a function that `q9` takes from around it, and the type of the call was read
before that was written into it (`translateLocalMultiCall` in compiler/src/Compiler/Monomorphize/Solver/Translate.elm), so
the call of the result was made straight to another function (LSS\_045).

-}

-- SKIP-JVM: the same front-end fault
-- CHECK: v14a: 70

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


{-| Returns 35 for each of the two elements of a list, summed, for the arguments used here: `dec`
applied to `pf (pg (add 5))`, which is 36.
-}
v14 k pf pg =
    List.sum
        (List.map
            (\x1 ->
                (let
                    ev2 n4 x6 =
                        if n4 <= 0 then
                            \x8 -> k

                        else
                            od3 (n4 - 1) dec

                    od3 n5 x7 =
                        if n5 <= 0 then
                            let
                                q9 x10 =
                                    x7
                            in
                            q9 x7

                        else
                            ev2 (n5 - 1) x7
                 in
                 ev2 1 (\x11 -> x1)
                )
                    ((if x1 > 3 then
                        pf

                      else
                        pf
                     )
                        (pg (add 5))
                    )
            )
            [ (\x12 -> pf k) (Maybe.withDefault (\x14 -> k) (Just (onU twice (\x15 -> pg)))), 2 ]
        )


main =
    let
        _ =
            Debug.log "v14a" (v14 3 inc at3)
    in
    text "done"
