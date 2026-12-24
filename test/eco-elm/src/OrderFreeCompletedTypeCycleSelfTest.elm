module OrderFreeCompletedTypeCycleSelfTest exposing (main)

{-| The compiler's solver specializes functions one work item at a time, and the code generated must
not depend on the order in which it takes them. The program guards one shape where it could. The
`CHECK` lines check only the values printed; `test/scripts/check-order-shuffle.sh` compiles the
program under several orders and requires the same MLIR from each.

The shape is two top-level function values, `f` and `g`, that partially apply each other, where `g`
also partially applies itself. Neither has parameters of its own: each picks a lambda by a
condition. Each passes on the function it was given, and the partial applications stand beside `dec`
in lists, so what is called is one of two functions.

The fault it is meant to catch is the one `OrderFreeCompletedTypeTest` describes.

-}

-- CHECK: b: 268704
-- CHECK: a: 10

import Html exposing (text)


{-| Adds 1.
-}
inc x =
    x + 1


{-| Subtracts 1.
-}
dec x =
    x - 1


{-| Applies `k` twice to an `x` of 40 or less, and for one above 40 goes on through `g k` and a
function chosen by `x > 60`.
-}
f : (Int -> Int) -> Int -> Int
f =
    if String.length "abc" > 2 then
        \k x ->
            if x > 40 then
                List.sum
                    (List.map (\h -> h (x - 9))
                        (List.map
                            (\flg ->
                                if flg then
                                    g k

                                else
                                    dec
                            )
                            [ True, x > 60 ]
                        )
                    )

            else
                k (k x)

    else
        \k x -> k (x + 1)


{-| Does as `f` with a limit of 30, going on through `f k` and, in a second sum, through `g k`.
-}
g : (Int -> Int) -> Int -> Int
g =
    if String.length "abcd" > 2 then
        \k x ->
            if x > 30 then
                List.sum
                    (List.map (\h -> h (x - 9))
                        (List.map
                            (\flg ->
                                if flg then
                                    f k

                                else
                                    dec
                            )
                            [ True, x > 60 ]
                        )
                    )
                    + List.sum
                        (List.map (\h -> h (x - 19))
                            (List.map
                                (\flg ->
                                    if flg then
                                        g k

                                    else
                                        dec
                                )
                                [ True, x > 60 ]
                            )
                        )

            else
                k (k x)

    else
        \k x -> k (x + 2)


{-| Sums the results of applying the functions of a list, `f inc` and one chosen by `n > 2`, to `n`.
-}
p1 n =
    List.sum
        (List.map (\h -> h n)
            (List.map
                (\flg ->
                    if flg then
                        f inc

                    else
                        dec
                )
                [ True, n > 2 ]
            )
        )


{-| Sums the results of applying the functions of a list, `f inc` and one chosen by `n > 3`, to
twice `n`.
-}
p2 n =
    List.sum
        (List.map (\h -> h (n * 2))
            (List.map
                (\flg ->
                    if flg then
                        f inc

                    else
                        dec
                )
                [ True, n > 3 ]
            )
        )


main =
    let
        a =
            Debug.log "a" (p1 (String.length "abc"))

        b =
            Debug.log "b" (p2 (String.length "abcdef" * 10))
    in
    text (Debug.toString ( a, b ))
