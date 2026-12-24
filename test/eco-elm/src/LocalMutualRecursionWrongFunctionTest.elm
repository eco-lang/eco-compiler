module LocalMutualRecursionWrongFunctionTest exposing (main)

{-| Two mutually recursive local functions that pass a function on: a silent wrong answer.

Prints 0 for 70. Right with lambda sets off (and so in development mode), so a lambda set is taken
for complete that is not; which one is not known.
Found by the generated programs of 2026-12-23, older than the parameter-set fix and not caused by
lambda sets being read early; see plans/incremental-front-end-05-skip-global-phase.md,
"Parameter-set fix as landed". The program is a reduced random one, so its names mean nothing.

-}

-- XFAIL-NATIVE: a lambda set in a local mutual recursion is wrong, prints 0
-- SKIP-JVM: the same front-end fault
-- CHECK: v14a: 70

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
